#include <Arduino.h>
#include <algorithm>
#include <esp_log.h>
#include <esp_timer.h>
#include "connectivity_service.h"
#include "alarm_service.h"
#include "bridge/core.h"
#include "bsp_papermono.h"
#include "clock_mode.h"
#include "epd_driver.h"
#include "touch_manager.h"
#include "mesh_service.h"
#include "mic_recorder.h"
#include "ota_service.h"
#include "storage_manager.h"
#include "ui_engine.h"

static constexpr const char* TAG = "Orchid-Main";

// Boot counter in the RTC domain: it survives software resets but not a power
// cycle. If it grows on every wake attempt, the board is resetting instead of
// resuming from light sleep (the "red LED blinks, nothing happens" symptom).
RTC_DATA_ATTR static uint32_t s_bootCount = 0;
static bool s_boardReady = false;

static const char* resetReasonName(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_POWERON:   return "power-on";
        case ESP_RST_EXT:       return "external";
        case ESP_RST_SW:        return "software";
        case ESP_RST_PANIC:     return "panic";
        case ESP_RST_INT_WDT:   return "int-wdt";
        case ESP_RST_TASK_WDT:  return "task-wdt";
        case ESP_RST_WDT:       return "wdt";
        case ESP_RST_DEEPSLEEP: return "deep-sleep";
        case ESP_RST_BROWNOUT:  return "brownout";
        case ESP_RST_SDIO:      return "sdio";
        default:                return "unknown";
    }
}

// Clock peek (CLOCK / CLOCK+RX): BtnA/BtnB light the frontlight for a few seconds instead of
// leaving the mode. 25% unless the user set a different non-zero brightness.
static constexpr uint8_t CLOCK_PEEK_BRIGHTNESS = 25;
static constexpr uint32_t CLOCK_PEEK_MS = 3500;
static constexpr uint32_t CLOCK_PEEK_SLICE_MS = 250; // sleep cap so the light goes off on time

static uint32_t s_btnDownUpdateAt = 0;
static bool s_btnDownDefaultGesture = false;
static uint32_t s_lastActivity = 0; // touch, key or anything else that holds off automatic Standby

using namespace Orchid;

static void setupUi() {
    if (Serial) {
        Serial.println("\n\n=================================================");
        Serial.printf("  Orchid Radio v%s (Meshtastic Standalone)         \n", ORCHID_VERSION);
        Serial.println("  Hardware: M5Stack Paper Mono (ESP32-S3 + SX1262)");
        Serial.println("=================================================");
    }
    ESP_LOGI(TAG, "Booting Orchid Radio...");
    ++s_bootCount;
    ESP_LOGI(TAG, "Reset reason: %s (%d), boot #%u",
             resetReasonName(esp_reset_reason()), (int)esp_reset_reason(),
             (unsigned)s_bootCount);

    // 1. The board itself was brought up by earlyInitVariant()
    const bool boardReady = s_boardReady;

    // 2. Initialize Storage Subsystem (NVS + MicroSD SDMMC)
    const bool storageReady = StorageManager::getInstance().init();
    if (!storageReady) {
        ESP_LOGW(TAG, "StorageManager partial init");
    }

    // Ensure buttons have internal pull-ups enabled
    pinMode(GPIO_NUM_2, INPUT_PULLUP);
    pinMode(GPIO_NUM_3, INPUT_PULLUP);

    // 3. Initialize E-Paper Driver (SSD1677)
    const bool displayReady = EPDDriver::getInstance().init();
    if (!displayReady) {
        ESP_LOGE(TAG, "EPD Driver Initialization failed!");
    }

    // 4. Initialize Touch Manager (FT6336G)
    const bool touchReady = TouchManager::getInstance().init();
    if (!touchReady) {
        ESP_LOGE(TAG, "Touch Manager Initialization failed!");
    }

    // 5. Initialize LoRa Meshtastic Service (SX1262)
    const bool meshReady = MeshService::getInstance().init();
    if (!meshReady) {
        ESP_LOGE(TAG, "Mesh Service Initialization failed!");
    }

    ConnectivityService::getInstance().init();

    // 6. Initialize UI Engine and Views
    const bool uiReady = UIEngine::getInstance().init();
    if (!uiReady) {
        ESP_LOGE(TAG, "UI Engine Initialization failed!");
    }

    // 7. Alarms (after storage and UI: a boot caused by the RTC alarm rings immediately through the
    // UI popup). The RTC wake source was latched by the BSP init before anything cleared it.
    AlarmService::getInstance().init();

    // Ensure BSP frontlight matches loaded configuration
    BSP::getInstance().setFrontlight(MeshService::getInstance().getFrontlight());

    // Initial render
    UIEngine::getInstance().render();
    OtaService::getInstance().completeBootSetup(
        boardReady && storageReady && displayReady && touchReady && meshReady && uiReady);

    ESP_LOGI(TAG, "Orchid Radio System Ready! Node ID: %s (%s)",
             MeshService::getInstance().getLocalIdStr(),
             MeshService::getInstance().getLocalLongName());
}

// ---- Low-battery protection ----
// The warning is drawn by the status bar (BSP::LOW_BATTERY_WARN_MV); this is the cutoff. Three
// consecutive samples below BSP::LOW_BATTERY_CUTOFF_MV while on battery: a TX pulse (or a cold cell)
// can sag the rail for a moment, so a single dip must not shut the device down. On VIN the voltage
// is the charger's, so charging always wins over the cutoff.
static void checkLowBattery() {
    static uint32_t s_lastCheck = 0;
    static uint8_t s_lowSamples = 0;
    const uint32_t now = millis();
    if (now - s_lastCheck < 10000) return;
    s_lastCheck = now;
    // Timer-based: a "millis() < 60000" test re-armed itself for a minute every time millis() wrapped.
    // 20 s is enough for the boot/USB transients to settle (charging state is checked right below).
    if (esp_timer_get_time() < 20000000LL) return;

    BatteryState bs = BSP::getInstance().getBatteryState();
    if (bs.isCharging) {
        s_lowSamples = 0;
        return;
    }
    if (bs.voltageMv > 0 && bs.voltageMv <= BSP::LOW_BATTERY_CUTOFF_MV) {
        if (++s_lowSamples >= 3) {
            s_lowSamples = 0;
            ESP_LOGW(TAG, "Battery at %d mV (<= %d mV): low-battery shutdown",
                     bs.voltageMv, BSP::LOW_BATTERY_CUTOFF_MV);
            MeshService::getInstance().saveConfig();
            BSP::getInstance().lowBatteryShutdown();
        }
    } else {
        s_lowSamples = 0;
    }
}

// ---- Low-power modes: Standby (radio listening), Clock (radio off), Standby+Clock ----
// Keeps the buttons serviced, updates the clock face when the minute changes and sleeps the CPU in
// timer slices. Returns to the normal loop when the mode is left.
static void handleLowPowerMode() {
    BSP& bsp = BSP::getInstance();
    MeshService& mesh = MeshService::getInstance();
    const BSP::PowerMode mode = bsp.getPowerMode();
    auto& connectivity = ConnectivityService::getInstance();
    if (connectivity.wifiEnabled()) connectivity.suspend();
    const bool canSleep = !connectivity.wifiEnabled();
    const bool clockOn = (mode != BSP::PowerMode::Standby);

    // The official code receives and relays on its own task; this picks up what it has for us.
    mesh.update();
    static uint32_t s_shownUnread = 0;
    if (mode == BSP::PowerMode::Standby && !AlarmService::getInstance().isRinging() &&
        mesh.getUnreadCount() != s_shownUnread) {
        s_shownUnread = mesh.getUnreadCount();
        bsp.redrawLowPowerScreen();
    }

    // Wake conditions. The button level is sampled at every wake and, in the clock modes, the light
    // sleep also wakes on the button GPIO so a short tap is not lost (see lowPowerLightSleep). The
    // touch panel is NOT a wake source: the digitizer stays powered (hibernating it is a known trap)
    // but a tap must not pull the device back to the full UI from a nightstand.
    M5.update();
    const bool peekPressed = M5.BtnA.wasClicked() || M5.BtnA.wasHold() ||
                             M5.BtnB.wasClicked() || M5.BtnB.wasHold();
    // Live press state: the clock-mode light sleep wakes on the button GPIO, so the CPU is back the
    // moment the button closes and this is what makes a short tap work (wasClicked() would only fire
    // on release, which may land in the next long sleep slice).
    const bool buttonDown = M5.BtnA.isPressed() || M5.BtnB.isPressed();
    bool powerWake = M5.BtnPWR.wasClicked() || M5.BtnPWR.wasHold();
    bool wake = peekPressed || powerWake;
    if (!wake && bsp.checkPowerButton()) {
        wake = true;
        powerWake = true;
    }

    // Ignore anything that happens in the first moment after entering the mode: the press that
    // opened the menu, the PM1 latch and I2C transients would otherwise bounce us straight back.
    const bool dwellOver = (millis() - bsp.getLowPowerStartMillis()) > 1500;

    // ---- Clock peek light ----
    // In the clock modes BtnA/BtnB are a "peek" control, not an exit: they light the frontlight for a
    // few seconds (25%, or the user's brightness when it is not 0) and leave the clock on screen.
    // Only the power button leaves the mode. In STANDBY the buttons keep exiting as before.
    static uint32_t s_clockLightUntil = 0;
    const bool clockMode = (mode == BSP::PowerMode::Clock || mode == BSP::PowerMode::StandbyClock);

    // ---- Alarm ----
    // Checked at every wake: a due alarm brings the clock face with the alarm name on the panel,
    // turns the frontlight on when the alarm asks for it and loops the ringtone. Any button or a tap
    // STOPS the alarm and KEEPS the mode: leaving needs a second press.
    AlarmService& alarms = AlarmService::getInstance();
    alarms.pollLowPower();
    static bool s_alarmScreen = false;

    // Per-session state reset. These statics outlive the mode (the wake path returns to the normal
    // loop without a hook), so e.g. a phantom-wake count left at 7 would abort the next session on
    // its first hiccup, and a stale alarm banner flag would skip the banner redraw after a valve exit.
    static uint32_t s_sessionStart = 0;
    const uint32_t sessionStart = bsp.getLowPowerStartMillis();
    if (sessionStart != s_sessionStart) {
        s_sessionStart = sessionStart;
        s_alarmScreen = false;
        s_clockLightUntil = 0;
    }

    if (alarms.isRinging()) {
        if (!s_alarmScreen) {
            s_alarmScreen = true;
            if (alarms.ringBacklight()) {
                const uint8_t userFl = mesh.getFrontlight();
                bsp.setFrontlight(userFl > 0 ? userFl : AlarmService::DEFAULT_BACKLIGHT_PERCENT);
            }
            // The clock modes already show the face: this redraw adds the name banner. STANDBY shows
            // the logo instead, so the alarm brings the clock up on its own.
            ClockMode::getInstance().drawFace(mesh.getClockLandscape(), mesh.getClockFlip180(),
                                              alarms.ringingName());
        }

        // The touch panel is not a wake source, but while the alarm rings a tap must stop it.
        bool stop = wake || buttonDown;
        TouchManager::getInstance().update();
        if (TouchManager::getInstance().hasEvent()) {
            TouchManager::getInstance().popEvent();
            stop = true;
        }
        if (stop && dwellOver) {
            alarms.dismiss();
            if (s_alarmScreen) {
                s_alarmScreen = false;
                bsp.setFrontlight(0);
                bsp.redrawLowPowerScreen();
            }
            // Drain the click that stopped the alarm so it does not leave the mode too.
            M5.update();
            M5.BtnA.wasClicked();
            M5.BtnB.wasClicked();
            M5.BtnPWR.wasClicked();
            M5.BtnPWR.wasHold();
            bool dummyFlag = false;
            bsp.getPM1().btnGetFlag(&dummyFlag);
        }

        // Keep the minute change alive while the alarm clock face is on the panel. Drive the buzzer
        // tone deadline (alarmTone is a one-shot like beep) and keep the battery protection running.
        ClockMode::getInstance().maybeRefresh(mesh.getClockLandscape(), mesh.getClockFlip180());
        bsp.update();
        checkLowBattery();
        if (bsp.hasPendingActivity() || !canSleep) {
            // A note is playing: stay awake, so the light sleep cannot gate/chop the LEDC output and
            // the note keeps its full duration and volume.
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            // Sleep exactly up to the next note. Short slices: a tap has to stop the alarm too.
            uint32_t slice = alarms.msToNextTone();
            if (slice == 0 || slice > 100) slice = 100;
            Core::idle(slice);
        }
        return;
    }
    if (s_alarmScreen) {
        // Defensive: the alarm ended somewhere else (dismiss from the UI, alarm disabled...).
        s_alarmScreen = false;
        bsp.setFrontlight(0);
        bsp.redrawLowPowerScreen();
    }

    // Apply the clock peek: light up and remember the deadline (the light is turned off down here,
    // after the slice is chosen so the sleep cannot overshoot it). This runs after the ringing
    // branch, so while an alarm rings the same press dismisses instead of lighting.
    if (clockMode && !powerWake && (peekPressed || buttonDown)) {
        wake = false;
        const uint8_t userFl = mesh.getFrontlight();
        bsp.setFrontlight(userFl > 0 ? userFl : CLOCK_PEEK_BRIGHTNESS);
        s_clockLightUntil = millis() + CLOCK_PEEK_MS;
        if (s_clockLightUntil == 0) s_clockLightUntil = 1; // wrap-to-0 would leave the light on forever
        ESP_LOGI(TAG, "Clock peek: frontlight on for %u ms (%u%%)",
                 (unsigned)CLOCK_PEEK_MS,
                 (unsigned)(userFl > 0 ? userFl : CLOCK_PEEK_BRIGHTNESS));
    }
    const bool clockLightOn = (int32_t)(millis() - s_clockLightUntil) < 0;
    if (!clockLightOn && s_clockLightUntil != 0) {
        s_clockLightUntil = 0;
        bsp.setFrontlight(0);
    }

    if (wake && dwellOver) {
        ESP_LOGI(TAG, "Low-power wake -> Exiting %s mode",
                 (mode == BSP::PowerMode::Standby) ? "Standby" :
                 (mode == BSP::PowerMode::Clock) ? "Clock" : "Standby+Clock");
        // Wait for the button release to avoid re-triggering actions
        uint32_t wStart = millis();
        while (millis() - wStart < 1500) {
            M5.update();
            if (!M5.BtnA.isPressed() && !M5.BtnB.isPressed() && !M5.BtnPWR.isPressed()) break;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        M5.update(); // refresh M5Unified state before returning to the normal loop
        M5.BtnPWR.wasClicked();
        M5.BtnPWR.wasHold();
        M5.BtnA.wasClicked();
        M5.BtnB.wasClicked();

        bsp.exitLowPower(mesh.getFrontlight());
        s_lastActivity = millis();
        s_btnDownUpdateAt = M5.BtnB.getUpdateMsec();
        s_btnDownDefaultGesture = false;
        MicRecorder::getInstance().handleButton(M5.BtnB.isPressed(), false);
        // The peek-light deadline must not survive the exit: re-entering within CLOCK_PEEK_MS would
        // otherwise "expire" a light nobody turned on and force the user's frontlight to 0.
        s_clockLightUntil = 0;
        mesh.resumeRadio();
        UIEngine::getInstance().requestFullRefresh();
        return;
    }

    // Clock face: no-op unless the RTC minute changed (with a full quality clean every 10 partials).
    if (clockOn) {
        ClockMode::getInstance().maybeRefresh(mesh.getClockLandscape(), mesh.getClockFlip180());
    }

    // Battery protection runs here too: the clock alone draws next to nothing, but the listening
    // modes keep receiving and can still drain a nearly empty cell.
    checkLowBattery();

    // Process BSP timers (buzzer off, LED activity off) even in low power
    bsp.update();

    // Let a beep finish before anything sleeps.
    if (bsp.hasPendingActivity() || !canSleep) {
        vTaskDelay(pdMS_TO_TICKS(10));
        return;
    }

    uint32_t requestMs = clockOn ? ClockMode::getInstance().msToNextMinute(BSP::CLOCK_SLEEP_MS)
                                 : BSP::STANDBY_SLEEP_MS;
    // Alarms are checked at every wake, so STANDBY has to be up at the start of each minute too.
    requestMs = std::min(requestMs, ClockMode::getInstance().msToNextMinute(BSP::CLOCK_SLEEP_MS));
    if (clockLightOn) requestMs = std::min(requestMs, CLOCK_PEEK_SLICE_MS);
    if (!bsp.releasePowerIrq()) requestMs = std::min<uint32_t>(requestMs, 500);
    if (bsp.hasPowerButtonPress()) return;
    Core::idle(requestMs);
}

// ---- Automatic Standby ----
// A device left alone goes to Standby, so that it can be put in a pocket without thinking about it.
// Not on a charger (the phone stays connected and there is no battery to save), nor while anything
// is going on that Standby would interrupt.
static bool autoStandbyDue() {
    auto& mesh = MeshService::getInstance();
    const auto& touch = TouchManager::getInstance();
    const auto& ota = OtaService::getInstance();
    const uint32_t now = millis();
    const bool active = touch.isPressed() || touch.hasEvent() || M5.BtnA.isPressed() || M5.BtnB.isPressed() ||
                        AlarmService::getInstance().isRinging() || MicRecorder::getInstance().busy() ||
                        Core::pairingPin() != Core::NO_PIN || mesh.restarting() || UIEngine::getInstance().isVerifyingKey() ||
                        ConnectivityService::getInstance().busy() || ota.bootVerificationPending() ||
                        OtaService::getInstance().installing() || BSP::getInstance().getBatteryState().isCharging;
    if (active || !mesh.getAutoStandbyMin()) {
        s_lastActivity = now;
        return false;
    }
    if (now - s_lastActivity < mesh.getAutoStandbyMin() * 60000UL) return false;
    s_lastActivity = now; // if the mode cannot start now (microSD busy), wait a full period again
    return true;
}

static void loopUi() {
    // Shutdown from the app or for a flat battery
    if (Core::powerOffRequested()) {
        BSP::getInstance().powerOff("Power Off");
        vTaskDelay(pdMS_TO_TICKS(500)); // SD busy: try again
        return;
    }

    // 0. Low-power modes: Standby (radio listening), Clock (radio off), Standby+Clock
    if (BSP::getInstance().isLowPower()) {
        handleLowPowerMode();
        return;
    }

    ConnectivityService::getInstance().update();
    StorageManager::getInstance().updateSdCard();
    auto& ota = OtaService::getInstance();
    ota.update();

    // 0. Update Board Support Package (Buzzer, LEDs, GPS)
    BSP::getInstance().update();

    // 1. Poll Touch digitizer (reads physical coordinates via getTouchPointRaw)
    TouchManager::getInstance().update();

    // 2. Poll LoRa Radio and Mesh packets
    MeshService::getInstance().update();

    // 2b. Battery protection (warn on the status bar first, shut down at the cutoff)
    checkLowBattery();

    // 2c. Alarms: match the RTC and drive the ringtone. UIEngine turns isRinging() into the popup.
    AlarmService::getInstance().update();

    // BtnA pages up or opens the quick menu. BtnB pages down or refreshes the
    // panel, except while the MIC view is visible.
    auto& ui = UIEngine::getInstance();
    const bool micVisible = ui.isMicViewVisible();
    const bool alarmRinging = AlarmService::getInstance().isRinging();
    auto& btnDown = M5.BtnB;
    const uint32_t downUpdateAt = btnDown.getUpdateMsec();
    const bool downUpdated = downUpdateAt != s_btnDownUpdateAt;
    if (downUpdated) {
        s_btnDownUpdateAt = downUpdateAt;
        // A gesture belongs to the screen where it started, even if a touch
        // changes apps while the physical button is still down.
        if (btnDown.wasPressed()) s_btnDownDefaultGesture = !micVisible && !alarmRinging;
    }
    const bool downClicked = downUpdated && btnDown.wasClicked();
    const bool downHeld = downUpdated && btnDown.wasHold();
    const bool alarmStop = alarmRinging &&
                           (M5.BtnA.wasClicked() || M5.BtnA.wasHold() || downClicked || downHeld);
    MicRecorder::getInstance().handleButton(btnDown.isPressed(),
        micVisible && !alarmRinging && !ota.installing());
    if (alarmStop) {
        AlarmService::getInstance().dismiss();
    }

    if (!alarmStop && M5.BtnA.wasHold()) {
        ESP_LOGI(TAG, "BtnA held -> Opening Quick Menu");
        ui.openQuickMenu();
    } else if (!alarmStop && M5.BtnA.wasClicked()) {
        bool moved = ui.scrollCurrentView(-1);
        if (moved) ESP_LOGI(TAG, "BtnA clicked -> page up");
        else ESP_LOGD(TAG, "BtnA clicked -> page up ignored (overlay open or first page)");
    }

    if (!alarmStop && !micVisible && s_btnDownDefaultGesture) {
        if (downHeld) {
            ESP_LOGI(TAG, "BtnB held -> Manual Full Clear Anti-Ghosting");
            EPDDriver::getInstance().fullClear();
            ui.requestFullRefresh();
        } else if (downClicked) {
            ui.scrollCurrentView(+1);
        }
    }
    if (downClicked || downHeld) s_btnDownDefaultGesture = false;

    // 4. Physical Power Button Handling (PM1 PMIC). The configured action is one of the four
    // low-power modes: 0 = power off, 1 = standby, 2 = clock, 3 = standby+clock. While the alarm
    // rings the first click only stops it.
    if (BSP::getInstance().checkPowerButton()) {
        if (AlarmService::getInstance().isRinging()) {
            AlarmService::getInstance().dismiss();
        } else if (!ota.installing() && !ota.bootVerificationPending()) {
            MeshService::getInstance().saveConfig();
            const uint8_t action = MeshService::getInstance().getPowerBtnAction();
            if (action == 0) {
                ESP_LOGI(TAG, "Physical power button clicked -> Powering Off");
                BSP::getInstance().powerOff("Power Off");
            } else {
                ESP_LOGI(TAG, "Physical power button clicked -> Entering low-power mode %u", (unsigned)action);
                BSP::getInstance().enterLowPower((BSP::PowerMode)action);
                return;
            }
        }
    }

    if (autoStandbyDue()) {
        auto& mesh = MeshService::getInstance();
        mesh.saveConfig();
        // Same look as the power button's mode, but always one that keeps receiving.
        const bool clock = mesh.getPowerBtnAction() >= 2;
        ESP_LOGI(TAG, "Idle for %u min -> Standby", (unsigned)mesh.getAutoStandbyMin());
        BSP::getInstance().enterLowPower(clock ? BSP::PowerMode::StandbyClock : BSP::PowerMode::Standby);
        return;
    }

    // 5. Update UI logic
    ui.update();

    // 6. Render active frame if dirty
    ui.render();
    ota.checkBootHealth();

    // Small yield for FreeRTOS tasks & watchdog
    vTaskDelay(pdMS_TO_TICKS(15));

    // Periodic heartbeat to serial (only if terminal is active)
    static uint32_t s_lastHeartbeat = 0;
    if (Serial && (millis() - s_lastHeartbeat >= 10000)) {
        s_lastHeartbeat = millis();
        Serial.printf("[HEARTBEAT] Uptime: %lu s | Heap: %u B | PSRAM: %u B | Nodes: %u\n", 
            millis() / 1000, 
            (unsigned)ESP.getFreeHeap(), 
            (unsigned)ESP.getFreePsram(),
            (unsigned)MeshService::getInstance().getNodes().size());
    }
}

// ---------------------------------------------------------------- hooks called by the official firmware

static void uiTask(void*) {
    setupUi();
    for (;;) loopUi();
}

// Before anything official touches the hardware. No LOG_* here: the official console is not up yet.
void earlyInitVariant() {
    OtaService::getInstance().beginBootVerification();
    s_boardReady = BSP::getInstance().init(StorageManager::getQuickFrontlight());
    BSP::getInstance().setLoRaPower(true);
}

// Just before the official code mounts its settings partition.
void preFSBegin() { StorageManager::rescueOldJournal(); }

// The radio is up. From here the screens run on their own task, so that a slow e-paper refresh cannot
// hold up the mesh or Bluetooth. Same core and priority as the official loop: they share it fairly.
void lateInitVariant() {
    Core::begin();
    if (xTaskCreatePinnedToCore(uiTask, "ui", 16384, nullptr, 1, nullptr, 1) != pdPASS)
        ESP_LOGE(TAG, "No memory for the UI task");
}
