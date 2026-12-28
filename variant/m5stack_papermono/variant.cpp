#include "configuration.h"

#ifdef M5STACK_PAPERMONO

#include "BluetoothStatus.h"
#include "NodeDB.h"
#include "PowerFSM.h"
#include "concurrency/OSThread.h"
#include "gps/RTC.h"
#include "main.h"
#include "power/PowerBank.h"
#include "sleep.h"
#include <M5IOE1.h>
#include <M5PM1.h>
#include <M5Unified.h>
#include <atomic>

namespace
{
constexpr uint8_t PM1_ADDR = 0x6E;
constexpr uint8_t IOE1_ADDR = 0x4F;
constexpr uint32_t I2C_HZ = 100000;
constexpr uint16_t USB_PRESENT_MV = 4400;

M5PM1 pm1;
M5IOE1 ioe1;
bool pm1Ready = false;
bool ioe1Ready = false;

void ioeOutput(uint8_t pin, bool level)
{
    ioe1.pinMode(pin, OUTPUT);
    ioe1.setDriveMode(pin, M5IOE1_DRIVE_PUSHPULL);
    ioe1.digitalWrite(pin, level ? HIGH : LOW);
}

void setRadioPower(bool on)
{
    if (ioe1Ready)
        ioe1.digitalWrite(M5IOE1_PIN_10, LOW); // hold in reset while the rail moves
    if (pm1Ready)
        pm1.gpioSet(M5PM1_GPIO_NUM_2, M5PM1_GPIO_MODE_OUTPUT, on ? 1 : 0, M5PM1_GPIO_PULL_NONE, M5PM1_GPIO_DRIVE_PUSHPULL);
    if (on) {
        delay(10);
        if (ioe1Ready)
            ioe1.digitalWrite(M5IOE1_PIN_10, HIGH);
        delay(20);
    }
}

/// Full power-off through the power chip. The power button turns the device on again.
void powerOff()
{
    setRadioPower(false);
    if (pm1Ready)
        pm1.shutdown();
    delay(500);
}

/// Battery source for the official power code. It asks for each field separately, so readings are cached briefly.
class PaperMonoBattery : public PowerBank
{
    PowerBankStatus cached;
    uint32_t readAt = 0;
    bool valid = false;

  public:
    bool getStatus(PowerBankStatus &out) override
    {
        if (!readAt || millis() - readAt >= 1000) {
            readAt = millis();
            const int32_t mv = M5.Power.getBatteryVoltage();
            uint16_t vin = 0;
            valid = mv > 0;
            cached.batteryMv = valid ? mv : 0;
            cached.inputPresent = pm1.readVin(&vin) == M5PM1_OK && vin >= USB_PRESENT_MV;
            cached.charging = cached.inputPresent;
        }
        out = cached;
        return valid;
    }
};

/// The hardware clock holds UTC.
void loadClock()
{
    if (!M5.Rtc.isEnabled())
        return;
    struct tm t = M5.Rtc.getDateTime().get_tm();
    if (t.tm_year + 1900 < 2023)
        return;
    perhapsSetRTC(RTCQualityDevice, t);
}

void storeClock()
{
    if (!M5.Rtc.isEnabled())
        return;
    const time_t now = getValidTime(RTCQualityFromNet);
    if (now == 0)
        return;
    struct tm t;
    gmtime_r(&now, &t);
    m5::rtc_date_t date(t);
    m5::rtc_time_t time(t);
    M5.Rtc.setDateTime(&date, &time);
}

// Bluetooth status changes arrive on the BLE stack's small task. It only stores the PIN here;
// the main loop draws it.
constexpr int32_t NO_PIN = -1;
std::atomic<int32_t> pairingPin{NO_PIN};

class PairingObserver
{
    CallbackObserver<PairingObserver, const meshtastic::Status *> observer{this, &PairingObserver::onStatus};

    int onStatus(const meshtastic::Status *)
    {
        const bool pairing = bluetoothStatus->getConnectionState() == meshtastic::BluetoothStatus::ConnectionState::PAIRING;
        pairingPin = pairing ? atoi(bluetoothStatus->getPasskey().c_str()) : NO_PIN;
        return 0;
    }

  public:
    void begin() { observer.observe(&bluetoothStatus->onNewStatus); }
} pairingObserver;

/// Minimal on-device support until the Orchid Radio UI is connected: the wake key, clock and a status screen.
class PaperMonoThread : public concurrency::OSThread
{
    int32_t shownPin = NO_PIN;
    bool drawn = false;
    bool keyDown = false;
    uint32_t clockStoredAt = 0;

    void draw(int32_t pin)
    {
        auto &d = M5.Display;
        d.setEpdMode(m5gfx::epd_mode_t::epd_quality);
        d.fillScreen(TFT_WHITE);
        d.setTextColor(TFT_BLACK, TFT_WHITE);
        d.setTextDatum(m5gfx::textdatum_t::middle_center);
        const int x = d.width() / 2;
        d.setFont(&fonts::FreeSansBold18pt7b);
        d.drawString("Meshtastic", x, 120);
        d.setFont(&fonts::FreeSans12pt7b);
        d.drawString(owner.long_name, x, 180);
        d.drawString(getDeviceName(), x, 215);
        if (pin != NO_PIN) {
            char text[8];
            snprintf(text, sizeof(text), "%03ld %03ld", (long)(pin / 1000), (long)(pin % 1000));
            d.drawString("Bluetooth PIN", x, 360);
            d.setFont(&fonts::FreeSansBold24pt7b);
            d.setTextSize(2);
            d.drawString(text, x, 440);
            d.setTextSize(1);
        }
        d.display();
    }

  public:
    PaperMonoThread() : concurrency::OSThread("PaperMono") {}

  protected:
    int32_t runOnce() override
    {
        const bool down = digitalRead(BUTTON_PIN) == LOW;
        if (down && !keyDown)
            powerFSM.trigger(EVENT_PRESS);
        keyDown = down;

        const int32_t pin = pairingPin;
        if (!drawn || pin != shownPin) {
            draw(pin);
            shownPin = pin;
            drawn = true;
        }

        const uint32_t now = millis();
        const uint32_t interval = clockStoredAt ? 60 * 60 * 1000UL : 60 * 1000UL;
        if (now - clockStoredAt >= interval && getRTCQuality() >= RTCQualityFromNet) {
            storeClock();
            clockStoredAt = now;
        }
        return 100;
    }
};
} // namespace

// Runs before consoleInit(): a LOG_* call here crashes the device.
void earlyInitVariant()
{
    auto cfg = M5.config();
    cfg.clear_display = false;
    cfg.internal_mic = false;
    cfg.internal_spk = false;
    cfg.internal_imu = false;
    M5.begin(cfg);
    M5.Display.setBrightness(0);
    M5.Display.setRotation(0);
    M5.Display.setAutoDisplay(false);

    for (int i = 0; i < 3 && !pm1Ready; ++i) {
        pm1Ready = pm1.begin(&M5.In_I2C, PM1_ADDR, I2C_HZ) == M5PM1_OK;
        if (!pm1Ready)
            delay(100);
    }
    if (pm1Ready) {
        pm1.setI2cSleepTime(0);
        pm1.ldoSetPowerHold(true); // keeps the board on when running from battery
        pm1.setSingleResetDisable(true);
        pm1.setLedEnLevel(false);
    }

    for (int i = 0; i < 3 && !ioe1Ready; ++i) {
        ioe1Ready = ioe1.begin(&M5.In_I2C, IOE1_ADDR, I2C_HZ, -1, M5IOE1_INT_MODE_DISABLED) == M5IOE1_OK;
        if (!ioe1Ready)
            delay(100);
    }
    if (ioe1Ready) {
        ioeOutput(M5IOE1_PIN_11, false); // charger off the I2C bus, it can lock it up
        ioeOutput(M5IOE1_PIN_3, true);   // e-paper rail
        ioeOutput(M5IOE1_PIN_5, false);  // e-paper reset pulse
        delay(10);
        ioe1.digitalWrite(M5IOE1_PIN_5, HIGH);
        ioeOutput(M5IOE1_PIN_2, true);   // antenna switch to LoRa
        ioeOutput(M5IOE1_PIN_10, false); // radio in reset
    }
    setRadioPower(true);
    pinMode(BUTTON_PIN, INPUT_PULLUP);
}

void lateInitVariant()
{
    if (!pm1Ready)
        LOG_ERROR("PaperMono: power chip not responding, battery and radio power unavailable");
    if (!ioe1Ready)
        LOG_ERROR("PaperMono: IO expander not responding, radio reset unavailable");
    variantPowerOff = powerOff;
    loadClock();
    pairingObserver.begin();
    static PaperMonoThread thread;
}

/// Defaults for a fresh device only. Users can change all of them from the app.
void variantDefaultConfig()
{
    config.bluetooth.mode = meshtastic_Config_BluetoothConfig_PairingMode_RANDOM_PIN;
    config.power.is_power_saving = true;
    config.display.screen_on_secs = 60;
}

PowerBank *powerBankSetup()
{
    static PaperMonoBattery battery;
    return pm1Ready ? &battery : nullptr;
}

#endif
