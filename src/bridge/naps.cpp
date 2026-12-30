#include "bridge/naps.h"
#include "configuration.h"

#if defined(HAS_ESP32_DYNAMIC_LIGHT_SLEEP) && defined(CONFIG_PM_LIGHT_SLEEP_CALLBACKS) && defined(LORA_DIO1)
#include <atomic>
#include <esp_attr.h>
#include <esp_pm.h>
#include <esp_sleep.h>
#include <host/ble_gap.h>
#include <soc/gpio_struct.h>

namespace Orchid::Naps {
namespace {

constexpr int RADIO_IRQ = LORA_DIO1;
static_assert(RADIO_IRQ < 32);
constexpr int RISING_EDGE = 1, LOW_LEVEL = 4, HIGH_LEVEL = 5;

esp_pm_lock_handle_t awake = nullptr, lit = nullptr;
std::atomic<TaskHandle_t> waiting{nullptr};
bool ready = false, allowed = false;
std::atomic<uint32_t> sleptUs{0}, naps{0};
uint32_t radioInterrupt = 0;
struct Key {
    int pin = -1; // low while pressed
    uint32_t interrupt = 0, type = 0;
    bool armed = false;
} keys[2];
std::atomic<uint8_t> pressed{0}; // a bit for each key
std::atomic<uint16_t> phoneEvery{0};

// The radio's interrupt reacts to an edge, which a sleeping chip does not see: only a level wakes it. Left on a level it
// would fire without end, so it is switched for each nap. Both run with interrupts off: registers only.
#ifdef POWER_TRACE
uint32_t planned[8], ended[16]; // naps by planned length (<5, 10, 15, 20, 25, 50, 100 ms, more) and by what ended them
#endif

esp_err_t IRAM_ATTR enter(int64_t us, void *)
{
#ifdef POWER_TRACE
    ++planned[us < 5000 ? 0 : us < 10000 ? 1 : us < 15000 ? 2 : us < 20000 ? 3 : us < 25000 ? 4 : us < 50000 ? 5 : us < 100000 ? 6 : 7];
#endif
    auto &pin = GPIO.pin[RADIO_IRQ];
    radioInterrupt = pin.int_ena;
    pin.int_ena = 0;
    pin.int_type = HIGH_LEVEL;
    pin.wakeup_enable = 1;
    for (int i = 0; i < 2; ++i) {
        Key &key = keys[i];
        key.armed = key.pin >= 0 && (GPIO.in >> key.pin & 1); // one that is held down must not end every nap
        if (!key.armed) {
            if (key.pin >= 0)
                pressed |= 1 << i;
            continue;
        }
        auto &wire = GPIO.pin[key.pin];
        key.interrupt = wire.int_ena;
        key.type = wire.int_type;
        wire.int_ena = 0;
        wire.int_type = LOW_LEVEL;
        wire.wakeup_enable = 1;
    }
    return ESP_OK;
}

esp_err_t IRAM_ATTR leave(int64_t us, void *)
{
    auto &pin = GPIO.pin[RADIO_IRQ];
    pin.wakeup_enable = 0;
    pin.int_type = RISING_EDGE;
    GPIO.status_w1tc = 1u << RADIO_IRQ;
    pin.int_ena = radioInterrupt;
    if (radioInterrupt && (GPIO.in >> RADIO_IRQ & 1))
        GPIO.status_w1ts = 1u << RADIO_IRQ; // the edge came while asleep: deliver it now
    for (int i = 0; i < 2; ++i) {
        Key &key = keys[i];
        if (!key.armed)
            continue;
        auto &wire = GPIO.pin[key.pin];
        wire.wakeup_enable = 0;
        wire.int_type = key.type;
        GPIO.status_w1tc = 1u << key.pin;
        wire.int_ena = key.interrupt;
        if (!(GPIO.in >> key.pin & 1))
            GPIO.status_w1ts = 1u << key.pin; // for onKey(), which misses an edge while asleep
    }
    if (us > 0) {
        sleptUs += (uint32_t)us;
        ++naps;
#ifdef POWER_TRACE
        ++ended[esp_sleep_get_wakeup_cause() & 15];
#endif
    }
    return ESP_OK;
}

void IRAM_ATTR onKey(void *key)
{
    pressed |= 1 << (int)(intptr_t)key;
    if (TaskHandle_t task = waiting) {
        BaseType_t woken = pdFALSE;
        vTaskNotifyGiveFromISR(task, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

void begin()
{
    static bool tried = false;
    if (tried)
        return;
    tried = true;
    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "screen", &awake) != ESP_OK || esp_pm_lock_acquire(awake) != ESP_OK ||
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "lit", &lit) != ESP_OK)
        return;
    esp_pm_sleep_cbs_register_config_t callbacks = {};
    callbacks.enter_cb = enter;
    callbacks.exit_cb = leave;
    if (esp_pm_light_sleep_register_cbs(&callbacks) != ESP_OK || esp_sleep_enable_gpio_wakeup() != ESP_OK)
        return;
    esp_pm_config_t config = {};
    config.max_freq_mhz = config.min_freq_mhz = 80; // what the official code runs at; the buses stay at full speed
    config.light_sleep_enable = true;
    const esp_err_t result = esp_pm_configure(&config);
    ready = result == ESP_OK;
    if (!ready)
        LOG_ERROR("Naps not available: %d", result);
}

} // namespace

#ifdef POWER_TRACE
const uint32_t *plannedNaps() { return planned; }
const uint32_t *endedNaps() { return ended; }
#endif

bool available() { return ready; }

uint8_t takePressed() { return pressed.exchange(0); }

void wakeOn(int key1, int key2)
{
    if (ready) // set once, before the first nap
        return;
    keys[0].pin = key1 < 32 ? key1 : -1;
    keys[1].pin = key2 < 32 ? key2 : -1;
}

void allow(bool on)
{
    begin();
    if (!ready || on == allowed)
        return;
    allowed = on;
    if (!on)
        esp_pm_lock_acquire(awake);
    // Only for naps: the longer sleep without a phone arms the same pins its own way.
    for (int i = 0; i < 2; ++i) {
        if (keys[i].pin < 0)
            continue;
        if (on)
            attachInterruptArg(keys[i].pin, onKey, (void *)(intptr_t)i, FALLING);
        else
            detachInterrupt(keys[i].pin);
    }
    if (on)
        esp_pm_lock_release(awake);
}

void hold(bool on)
{
    static bool held = false;
    if (!ready || on == held)
        return;
    held = on;
    if (on)
        esp_pm_lock_acquire(lit);
    else
        esp_pm_lock_release(lit);
}

void wait(uint32_t ms)
{
    waiting = xTaskGetCurrentTaskHandle();
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms));
}

void notify()
{
    if (TaskHandle_t task = waiting)
        xTaskNotifyGive(task);
}

void updatePhone(bool on, bool dark, uint32_t now)
{
    // At most (1 + 1) x 500 ms until a message gets through. The phone may refuse or choose something else.
    static const ble_gap_upd_params SLOW = {320, 400, 1, 600, 0, 0};
    static const ble_gap_upd_params NORMAL = {24, 40, 2, 600, 0, 0}; // requestLowerPowerConnection() in NimbleBluetooth.cpp
    static uint32_t connectedAt = 0, askedAt = 0;
    static uint16_t known = BLE_HS_CONN_HANDLE_NONE;
    static bool slow = false;

    ble_gap_conn_desc phone;
    uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
    for (uint16_t i = 0; on && i < 4 && handle == BLE_HS_CONN_HANDLE_NONE; ++i)
        if (ble_gap_conn_find(i, &phone) == 0)
            handle = i;
    if (handle != known) {
        known = handle;
        connectedAt = now;
        askedAt = 0;
        slow = false;
    }
    phoneEvery = handle == BLE_HS_CONN_HANDLE_NONE ? 0 : phone.conn_itvl * 5 / 4 * (phone.conn_latency + 1);
    if (handle == BLE_HS_CONN_HANDLE_NONE)
        return;
    if (!dark) {
        if (slow && ble_gap_update_params(handle, &NORMAL) == 0)
            slow = false;
        return;
    }
    // After connecting, the app loads everything: leave it the fast connection until then.
    if (now - connectedAt < 30000 || phone.conn_itvl >= SLOW.itvl_min / 2 || (askedAt && now - askedAt < 30000))
        return;
    askedAt = now ? now : 1;
    if (ble_gap_update_params(handle, &SLOW) == 0)
        slow = true;
}

uint16_t phoneEveryMs() { return phoneEvery; }

uint32_t takeSlept(uint32_t &count)
{
    count += naps.exchange(0);
    static uint32_t rest = 0; // microseconds
    const uint32_t us = sleptUs.exchange(0) + rest;
    rest = us % 1000;
    return us / 1000;
}

} // namespace Orchid::Naps

#else

namespace Orchid::Naps {
bool available() { return false; }
void wakeOn(int, int) {}
uint8_t takePressed() { return 0; }
void allow(bool) {}
void hold(bool) {}
void wait(uint32_t) {}
void notify() {}
void updatePhone(bool, bool, uint32_t) {}
uint16_t phoneEveryMs() { return 0; }
uint32_t takeSlept(uint32_t &) { return 0; }
} // namespace Orchid::Naps

#endif
