// The Cardputer ADV under our interface: display, keyboard, SD card, sound, battery and LoRa cap.
#include "configuration.h"

#include "NodeDB.h"
#include "SPILock.h"
#include "bridge/core.h"
#include "sleep.h"
#include "input/TCA8418KeyboardBase.h"
#include <Preferences.h>
#include <SD.h>
#include <Wire.h>
#include <driver/i2s_std.h>
#include <esp_heap_caps.h>
#include <driver/usb_serial_jtag.h>
#include <esp_sleep.h>
#include <esp_timer.h>
#include <soc/usb_serial_jtag_struct.h>
// After the official headers: M5GFX defines short names that clash with them.
#include "lcd/logo.h"
#include "lcd/ui.h"
#include <lgfx/v1/panel/Panel_ST7789.hpp>

#ifdef LCD_TEST_PORT
#include "test_port.h"
#endif
#ifdef POWER_TRACE
#include "trace_port.h"
#endif

using namespace Orchid;
using namespace Orchid::Lcd;

SET_LOOP_TASK_STACK_SIZE(10 * 1024); // of the usual 8 KB, 1.5 KB were left with a phone connected

namespace
{
constexpr uint8_t SD_CS = 12;
#ifdef LCD_TEST_PORT
constexpr char CARD_FOLDER[] = "/sd/OrchidRadio-test";
#else
constexpr char CARD_FOLDER[] = "/sd/OrchidRadio";
#endif
constexpr char CARD[] = "/sd", FLASH_FOLDER[] = "/littlefs/chats";

class Display : public lgfx::LGFX_Device
{
    lgfx::Panel_ST7789 panel;
    lgfx::Bus_SPI bus;
    lgfx::Light_PWM light;

  public:
    Display()
    {
        auto b = bus.config();
        b.spi_host = SPI3_HOST; // the radio and SD card are on SPI2
        b.freq_write = 40000000;
        b.spi_3wire = true;
        b.use_lock = true;
        b.dma_channel = SPI_DMA_CH_AUTO;
        b.pin_sclk = ST7789_SCK;
        b.pin_mosi = ST7789_SDA;
        b.pin_miso = -1;
        b.pin_dc = ST7789_RS;
        bus.config(b);
        panel.setBus(&bus);
        auto p = panel.config();
        p.pin_cs = ST7789_NSS;
        p.pin_rst = ST7789_RESET;
        p.panel_width = TFT_HEIGHT;
        p.panel_height = TFT_WIDTH;
        p.offset_x = 52;
        p.offset_y = 40;
        p.readable = false;
        p.invert = true;
        p.bus_shared = false;
        panel.config(p);
        auto l = light.config();
        l.pin_bl = VTFT_LEDA;
        l.freq = 256;
        l.pwm_channel = 7;
        light.config(l);
        panel.setLight(&light);
        setPanel(&panel);
    }
};

/// The official driver talks to the chip; this turns its key numbers into presses, with real Shift and Fn.
class Keyboard : public TCA8418KeyboardBase
{
    // Columns of four keys, from the left edge. 0 = handled by number.
    static constexpr char PLAIN[] = "\0\0\0\0" "1q\0\0" "2wa\0" "3esz" "4rdx" "5tfc" "6ygv" "7uhb" "8ijn" "9okm" "0pl," "-[;." "=]'/" "\0\\\0 ";
    static constexpr char SHIFT[] = "~\0\0\0" "!Q\0\0" "@WA\0" "#ESZ" "$RDX" "%TFC" "^YGV" "&UHB" "*IJN" "(OKM" ")PL<" "_{:>" "+}\"?" "\0|\0 ";
    enum : int { ESC_KEY = 0, TAB_KEY = 1, FN_KEY = 2, SHIFT_KEY = 6, COMMA = 43, SEMICOLON = 46, DOT = 47, SLASH = 51, DEL_KEY = 52, ENTER_KEY = 54 };

    bool shift = false, fn = false;
    bool shiftOnce = false, fnOnce = false; // tapped alone: applies to the next key
    int held = -1;
    uint32_t repeatAt = 0;

    Key make(int k)
    {
        const bool withShift = shift || shiftOnce, withFn = fn || fnOnce;
        shiftOnce = fnOnce = false;
        Key key;
        key.fn = withFn;
        switch (k) {
        case ESC_KEY: // the key says "esc": the characters printed on it need Fn or Shift
            if (withFn || withShift) {
                key = {KeyCode::Char, withShift ? '~' : '`', false};
                return key;
            }
            key.code = KeyCode::Esc;
            return key;
        case TAB_KEY:
            key.code = KeyCode::Tab;
            return key;
        case DEL_KEY:
            key.code = withFn ? KeyCode::Delete : KeyCode::Backspace;
            return key;
        case ENTER_KEY:
            key.code = KeyCode::Enter;
            return key;
        }
        if (withFn) {
            key.code = k == COMMA ? KeyCode::Left : k == SLASH ? KeyCode::Right : k == SEMICOLON ? KeyCode::Up : k == DOT ? KeyCode::Down : KeyCode::None;
            if (key.code != KeyCode::None)
                return key;
        }
        key.ch = (withShift ? SHIFT : PLAIN)[k];
        key.code = key.ch ? KeyCode::Char : KeyCode::None;
        return key;
    }

  public:
    Keyboard() : TCA8418KeyboardBase(7, 8) {}

    void start()
    {
        ::pinMode(KB_INT, INPUT_PULLUP);
        begin(TCA8418_KB_ADDR, &Wire);
        reset();
        enableInterrupts();
    }

    bool next(Key &out)
    {
        const uint32_t now = millis();
        if (::digitalRead(KB_INT) == LOW) {
            while (const uint8_t event = readRegister(TCA8418_REG_KEY_EVENT_A)) {
                const bool down = event & 0x80;
                const int row = ((event & 0x7F) - 1) / 10, column = ((event & 0x7F) - 1) % 10, k = row * 8 + column;
                if (row >= 7 || column >= 8)
                    continue;
                if (k == SHIFT_KEY || k == FN_KEY) {
                    bool &state = k == SHIFT_KEY ? shift : fn, &once = k == SHIFT_KEY ? shiftOnce : fnOnce;
                    if (down)
                        once = !once;
                    state = down;
                    continue;
                }
                if (!down) {
                    if (k == held)
                        held = -1;
                    continue;
                }
                out = make(k);
                // Keys that make sense to hold.
                const bool repeats = out.code == KeyCode::Backspace || (out.code >= KeyCode::Up && out.code <= KeyCode::Right) ||
                                     k == SEMICOLON || k == DOT;
                held = repeats ? k : -1;
                heldKey = out;
                repeatAt = now + 450;
                if (out.code != KeyCode::None)
                    return true; // the line stays low, so the rest is read next time
            }
            clearInt();
        }
        if (held >= 0 && (int32_t)(now - repeatAt) >= 0) {
            repeatAt = now + 90;
            out = heldKey;
            return true;
        }
        return false;
    }

  private:
    Key heldKey;
};

/// Short tones through the ES8311. The I2S driver only exists while something plays.
class Speaker
{
    static void write(uint8_t reg, uint8_t value)
    {
        Wire.beginTransmission(0x18);
        Wire.write(reg);
        Wire.write(value);
        Wire.endTransmission();
    }

  public:
    static void off()
    {
        write(0x32, 0x00); // silence, then power the output stage down
        write(0x0E, 0xFF); // the microphone side too: another firmware may have left it on
        write(0x14, 0x00);
        write(0x12, 0x02);
        write(0x0D, 0xFC);
        write(0x00, 0x00);
    }

    /// Frequency in Hz and length in ms per note, ended by a zero frequency.
    static void play(const uint16_t (*notes)[2], uint8_t volume)
    {
        constexpr uint32_t RATE = 16000;
        i2s_chan_handle_t channel = nullptr;
        i2s_chan_config_t config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
        config.dma_desc_num = 3;
        config.dma_frame_num = 160;
        config.auto_clear = true;
        if (i2s_new_channel(&config, &channel, nullptr) != ESP_OK)
            return;
        i2s_std_config_t std = {};
        std.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE);
        std.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
        std.gpio_cfg.mclk = I2S_GPIO_UNUSED; // the codec makes its own clock from BCLK
        std.gpio_cfg.bclk = (gpio_num_t)DAC_I2S_BCK;
        std.gpio_cfg.ws = (gpio_num_t)DAC_I2S_WS;
        std.gpio_cfg.dout = (gpio_num_t)DAC_I2S_DOUT;
        std.gpio_cfg.din = I2S_GPIO_UNUSED;
        if (i2s_channel_init_std_mode(channel, &std) == ESP_OK && i2s_channel_enable(channel) == ESP_OK) {
            write(0x00, 0x80); // the same sequence as the official Cardputer support
            write(0x01, 0xB5);
            write(0x02, 0x18);
            write(0x0D, 0x01);
            write(0x12, 0x00);
            write(0x13, 0x10);
            write(0x32, 0xBF);
            write(0x37, 0x08);
            delay(15);
            int16_t block[64][2];
            const int amplitude = 12000 * volume * volume / 10000; // ears are not linear
            for (; notes[0][0]; ++notes) {
                const uint32_t total = RATE * notes[0][1] / 1000;
                uint32_t phase = 0;
                const uint32_t step = (uint32_t)(((uint64_t)notes[0][0] << 32) / RATE);
                for (uint32_t done = 0; done < total;) {
                    size_t n = 0;
                    for (; n < 64 && done < total; ++n, ++done, phase += step) {
                        const uint32_t edge = std::min(done, total - done);
                        const int level = edge < 80 ? amplitude * (int)edge / 80 : amplitude; // no clicks
                        block[n][0] = block[n][1] = (int16_t)(sinf(phase * (float)(2 * M_PI / 4294967296.0)) * level);
                    }
                    size_t written;
                    i2s_channel_write(channel, block, n * sizeof(block[0]), &written, 200);
                }
            }
            delay(35); // let the last block out
            i2s_channel_disable(channel);
        }
        off();
        i2s_del_channel(channel);
    }
};

/// The motion sensor (BMI270) is not used. It rests after power-on, but keeps running when another firmware had started it.
void restMotionSensor()
{
    constexpr uint8_t SENSOR = 0x69, CONF = 0x7C, CTRL = 0x7D;
    Wire.beginTransmission(SENSOR);
    Wire.write(CONF);
    if (Wire.endTransmission(false) || Wire.requestFrom(SENSOR, (uint8_t)2) != 2)
        return;
    const uint8_t conf = Wire.read(), ctrl = Wire.read();
    LOG_INFO("Motion sensor was %s (%02x %02x)", ctrl ? "running" : "resting", conf, ctrl);
    for (const auto &step : {std::pair<uint8_t, uint8_t>{CTRL, 0}, {CONF, 1}}) { // everything off, then its power saving
        Wire.beginTransmission(SENSOR);
        Wire.write(step.first);
        Wire.write(step.second);
        Wire.endTransmission();
        delay(1);
    }
}

struct CardLock : ChatStore::FileLock {
    void lock() override { spiLock->lock(); }
    void unlock() override { spiLock->unlock(); }
};

bool cardReady = false;

class Cardputer : public Platform
{
    Display display;
    Keyboard keyboard;
    bool buttonDown = false;
    uint32_t buttonAt = 0;
    uint32_t batteryAt = 0;
    uint16_t batteryMv = 0;
    bool usb = false;
    bool asleep = false;
    CardLock cardLock;

    static uint8_t percent(uint16_t mv)
    {
        static const uint16_t STEPS[] = {3300, 3500, 3610, 3680, 3730, 3780, 3830, 3900, 3980, 4070, 4180};
        if (mv <= STEPS[0])
            return 0;
        for (int i = 1; i <= 10; ++i)
            if (mv < STEPS[i])
                return (i - 1) * 10 + 10 * (mv - STEPS[i - 1]) / (STEPS[i] - STEPS[i - 1]);
        return 100;
    }

    /// Cardputer has a real power switch. This is for a shutdown from the app or an empty battery.
    void powerOff()
    {
        display.setBrightness(0);
        display.sleep();
        esp_sleep_enable_ext0_wakeup((gpio_num_t)BUTTON_PIN, 0);
        esp_deep_sleep_start();
    }

  public:
    void start()
    {
        display.init();
        display.setRotation(1);
        display.fillScreen(0);
        keyboard.start();
        ::pinMode(BUTTON_PIN, INPUT_PULLUP);
        Speaker::off();
        restMotionSensor();
    }

    void showLogo(uint8_t percent)
    {
        drawLogo(display);
        display.setBrightness(percent * 255 / 100);
    }

    uint32_t millis() override { return ::millis(); }

    bool nextKey(Key &key) override
    {
#ifdef LCD_TEST_PORT
        if (!testKeys.empty()) {
            key = testKeys.front();
            testKeys.pop_front();
            return true;
        }
#endif
#ifdef POWER_TRACE
        if (tracePress) {
            tracePress = false;
            key = {KeyCode::Button, 0, false};
            return true;
        }
#endif
        const bool tapped = Core::takeTap(), down = ::digitalRead(BUTTON_PIN) == LOW;
        if (tapped && !down && !buttonDown && ::millis() - buttonAt > 300) {
            buttonAt = ::millis();
            key = {KeyCode::Button, 0, false};
            return true;
        }
        if (down != buttonDown && ::millis() - buttonAt > 40) {
            buttonDown = down;
            buttonAt = ::millis();
            if (down) {
                key = {KeyCode::Button, 0, false};
                return true;
            }
        }
        return keyboard.next(key);
    }

    void wait(uint32_t ms, bool dark) override
    {
        if (Core::powerOffRequested())
            powerOff();
        if (dark) {
            if (buttonDown) // idle() does not notice that it is let go, and nextKey() has to, or it misses the next press
                ms = std::min<uint32_t>(ms, 50);
#ifdef LCD_TEST_PORT
            if (!testWakeAt)
                ms = std::min<uint32_t>(ms, 100); // keep answering test commands
#endif
#ifdef POWER_TRACE
            if (usbConsoleHostAttached())
                ms = std::min<uint32_t>(ms, 100); // keep answering commands
#endif
            Core::idle(ms);
            return;
        }
        for (const uint32_t start = ::millis(); ::millis() - start < ms;) {
            vTaskDelay(pdMS_TO_TICKS(10));
            if (::digitalRead(KB_INT) == LOW || (::digitalRead(BUTTON_PIN) == LOW) != buttonDown)
                break;
        }
    }

    // Sleep cuts USB, and a computer that was plugged in meanwhile has given up on us: look unplugged for a moment, so that
    // it tries again. The pull-up on D+ is what a computer sees; switching off the pad alone does not drop it.
    static void reconnectUsb()
    {
        for (int i = 0; i < 10; ++i) { // it says no now and then while USB is fine
            if (usbConsoleHostAttached())
                return;
            vTaskDelay(pdMS_TO_TICKS(3));
        }
        static esp_timer_handle_t attach = nullptr;
        if (!attach) {
            esp_timer_create_args_t args = {};
            args.callback = [](void *) {
                USB_SERIAL_JTAG.conf0.dp_pulldown = 0;
                USB_SERIAL_JTAG.conf0.dp_pullup = 1;
                USB_SERIAL_JTAG.conf0.pad_pull_override = 0;
                USB_SERIAL_JTAG.conf0.usb_pad_enable = 1;
            };
            args.name = "usb";
            if (esp_timer_create(&args, &attach) != ESP_OK)
                return;
        }
        if (esp_timer_is_active(attach))
            return;
        USB_SERIAL_JTAG.conf0.dp_pullup = 0;
        USB_SERIAL_JTAG.conf0.dp_pulldown = 1;
        USB_SERIAL_JTAG.conf0.pad_pull_override = 1;
        if (esp_timer_start_once(attach, 300 * 1000) != ESP_OK) {
            USB_SERIAL_JTAG.conf0.dp_pulldown = 0;
            USB_SERIAL_JTAG.conf0.dp_pullup = 1;
            USB_SERIAL_JTAG.conf0.pad_pull_override = 0;
        }
    }

    void backlight(uint8_t percent) override
    {
        if (!percent) {
            display.setBrightness(0);
            display.sleep();
            asleep = true;
            return;
        }
        if (asleep) {
            display.wakeup();
            asleep = false;
            reconnectUsb();
        }
        display.setBrightness(percent * 255 / 100);
    }

    void show(M5Canvas &canvas) override
    {
        if (asleep) { // the picture has to be there before the light is
            display.wakeup();
            asleep = false;
            reconnectUsb();
        }
        canvas.pushSprite(&display, 0, 0);
    }

    void play(Sound sound, uint8_t volume) override
    {
        static const uint16_t MESSAGE[][2] = {{1319, 90}, {1760, 140}, {0, 0}};
        static const uint16_t DIRECT[][2] = {{1319, 90}, {1760, 90}, {2349, 180}, {0, 0}};
        static const uint16_t PROBLEM[][2] = {{440, 200}, {0, 0}};
        Speaker::play(sound == Sound::Direct ? DIRECT : sound == Sound::Message ? MESSAGE : PROBLEM, volume);
    }

    uint8_t battery(bool &onUsb) override
    {
        if (!batteryAt || ::millis() - batteryAt > 5000) {
            batteryAt = ::millis() | 1;
            uint32_t sum = 0;
            for (int i = 0; i < 8; ++i)
                sum += analogReadMilliVolts(BATTERY_PIN);
            const uint16_t mv = sum / 4; // eight readings, through a divider by two
            batteryMv = batteryMv ? (batteryMv * 3 + mv) / 4 : mv;
            usb = usbConsoleHostAttached(); // Serial.isPlugged() says no now and then
            Core::reportBattery(batteryMv, usb);
        }
        onUsb = usb;
        return percent(batteryMv);
    }

    // Our own settings live beside the bridge's, away from the official configuration files.
    void savePrefs(const Prefs &prefs) override
    {
        Preferences nvs;
        if (nvs.begin("bridge", false))
            nvs.putBytes("lcd", &prefs, sizeof(prefs));
        nvs.end();
    }

    static Prefs loadPrefs()
    {
        Prefs prefs;
        Preferences nvs;
        if (nvs.begin("bridge", true)) {
            const size_t size = nvs.getBytesLength("lcd"); // shorter when written by an older version
            if (size && size <= sizeof(prefs))
                nvs.getBytes("lcd", &prefs, size);
        }
        nvs.end();
        prefs.size = sizeof(prefs);
        for (auto &text : prefs.quick)
            text[sizeof(text) - 1] = '\0';
        return prefs;
    }

    const char *card() override { return cardReady ? CARD : nullptr; }
    ChatStore::FileLock *fileLock() override { return &cardLock; }

    uint32_t newId() override { return esp_random() | 1; }
    uint32_t random() override { return esp_random(); } // the radio is on, so this is true randomness
    uint32_t freeMemory() override { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
};

void report(const char *stage)
{
    constexpr auto CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    LOG_INFO("Memory %s: free=%u largest=%u lowest=%u stack=%u", stage, (unsigned)heap_caps_get_free_size(CAPS),
             (unsigned)heap_caps_get_largest_free_block(CAPS), (unsigned)heap_caps_get_minimum_free_size(CAPS),
             (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

bool openChats(ChatStore &chats)
{
    static CardLock lock;
    bool card;
    {
        concurrency::LockGuard guard(spiLock);
        card = cardReady = SD.begin(SD_CS, SPI, 16000000, CARD, 2); // the radio started this bus
    }
#ifdef LCD_TEST_PORT
    if (card)
        reportCard();
#endif
    if (card && chats.open(CARD_FOLDER, 2000, &lock))
        return true;
    LOG_WARN("No usable SD card: keeping short conversations in flash");
    chats.open(FLASH_FOLDER, 40, &lock);
    return false;
}

constexpr uint32_t LOGO_MS = 1000; // loading takes most of this anyway

void uiTask(void *)
{
    static Cardputer device;
    static ChatStore chats;
    device.start();
    const Prefs prefs = Cardputer::loadPrefs();
    device.showLogo(prefs.brightness);
    const uint32_t logoAt = millis();
    static M5Canvas canvas;
    canvas.setColorDepth(lgfx::palette_4bit);
    if (!canvas.createSprite(WIDTH, HEIGHT)) {
        LOG_ERROR("No memory for the canvas");
        vTaskDelete(nullptr);
    }
    const bool card = openChats(chats);
    if (const uint32_t shown = millis() - logoAt; shown < LOGO_MS)
        delay(LOGO_MS - shown);
    static Ui ui(device, canvas, chats, prefs);
    ui.setup();
    if (!card)
        ui.toast("No SD card: only recent messages are kept", 6000);
    report("screens ready");
    for (uint32_t reported = millis();;) {
        ui.step();
#ifdef LCD_TEST_PORT
        testStep(ui, canvas, device);
#endif
#ifdef POWER_TRACE
        traceStep(ui);
#endif
        if (millis() - reported > 60000) {
            reported = millis();
            report("running");
        }
    }
}

/// The antenna switch of the LoRa cap hangs on an I/O expander. Same steps as the official support.
void startLoraCap()
{
    constexpr uint8_t EXPANDER = 0x43;
    for (TwoWire *bus : {&Wire1, &Wire}) {
        bus->beginTransmission(EXPANDER);
        if (bus->endTransmission())
            continue;
        for (const auto &step : {std::pair<uint8_t, uint8_t>{0x03, 1}, {0x07, 0}, {0x05, 1}}) { // P0: output, driven, high
            bus->beginTransmission(EXPANDER);
            bus->write(step.first);
            bus->write(step.second);
            if (bus->endTransmission())
                LOG_ERROR("Antenna switch setup failed");
        }
        return;
    }
    LOG_ERROR("LoRa cap not found");
}
} // namespace

// Before anything official touches the hardware. No LOG_* here: the console is not up yet.
void earlyInitVariant()
{
    ::pinMode(SD_CS, OUTPUT); // the card must not answer while the radio is being set up
    ::digitalWrite(SD_CS, HIGH);
}

// The radio is up. From here the screens run on their own task.
void lateInitVariant()
{
    startLoraCap();
    Core::begin();
#ifdef LCD_TEST_PORT
    testBegin();
#endif
    if (xTaskCreatePinnedToCore(uiTask, "ui", 7168, nullptr, 1, nullptr, 1) != pdPASS)
        LOG_ERROR("No memory for the UI task");
}

// Defaults for a fresh device only. Users can change all of them from the app.
void variantDefaultConfig()
{
    config.bluetooth.mode = meshtastic_Config_BluetoothConfig_PairingMode_RANDOM_PIN;
    config.power.is_power_saving = false; // the UI decides when to sleep, through Core::idle()
    config.position.gps_update_interval = 15 * 60;
#ifdef LCD_TEST_PORT // a test build stays silent on the air, and a test program can pair with it
    config.lora.region = meshtastic_Config_LoRaConfig_RegionCode_UNSET;
    config.lora.tx_enabled = false;
    config.bluetooth.mode = meshtastic_Config_BluetoothConfig_PairingMode_NO_PIN;
#endif
}
