#pragma once
// Only in [env:cardputer-test]: lets tools/lcd_sim/device.py press keys, fetch the screen and read
// memory over USB. Lines in: "key <code> [char] [fn]", "shot", "mem", "wake", "card", "nodes <count>",
// "transmit <0|1>" (off at start), "msg <node hex> <channel or -1> <text>", "sound <0-100>", "sleep <seconds>".
#include "RadioLibInterface.h"
#include "SerialConsole.h"
#include <deque>
#include <dirent.h>
#include <esp_crc.h>
#include <string>
#include <sys/stat.h>

namespace Orchid::Core
{
extern std::atomic<bool> sleepWithUsb;
extern std::atomic<uint32_t> sleeps, sleptMs;
} // namespace Orchid::Core

/// Another node number than the real one: other nodes keep the real one's key and would see a forgery.
extern "C" esp_err_t __real_esp_efuse_mac_get_default(uint8_t *mac);
extern "C" esp_err_t __wrap_esp_efuse_mac_get_default(uint8_t *mac)
{
    const esp_err_t result = __real_esp_efuse_mac_get_default(mac);
    mac[4] ^= 0x5A;
    return result;
}

namespace
{
std::deque<Orchid::Lcd::Key> testKeys;
std::atomic<uint32_t> testNodes{0};
std::atomic<bool> testTransmit{false};
uint32_t testWakeAt = 0, testRxBefore = 0;

/// What is on the card, leaving out our own folder: to show that nothing else changed.
struct CardSummary {
    uint32_t files = 0, folders = 0, crc = 0;
    uint64_t bytes = 0;
    bool complete = true;
    uint32_t start = millis();

    void add(const std::string &path, int depth)
    {
        DIR *dir = opendir(path.c_str());
        if (!dir) {
            complete = false;
            return;
        }
        while (const dirent *entry = readdir(dir)) {
            if (millis() - start > 40000 || depth > 8) {
                complete = false;
                break;
            }
            const std::string child = path + "/" + entry->d_name;
            if (child.rfind("/sd/OrchidRadio", 0) == 0)
                continue;
            struct stat st = {};
            stat(child.c_str(), &st);
            const uint32_t facts[] = {(uint32_t)st.st_size, (uint32_t)st.st_mtime, entry->d_type};
            // Added, so that the order does not matter.
            crc += esp_crc32_le(esp_crc32_le(0, (const uint8_t *)child.data(), child.size()), (const uint8_t *)facts, sizeof(facts));
            if (entry->d_type == DT_DIR) {
                ++folders;
                add(child, depth + 1);
            } else {
                ++files;
                bytes += st.st_size;
            }
        }
        closedir(dir);
    }
};

void reportCard()
{
    concurrency::LockGuard guard(spiLock);
    CardSummary s;
    s.add("/sd", 0);
    struct stat st;
    Serial.printf("\r\n@@CARD files=%u folders=%u mb=%u crc=%08x complete=%d ours=%d ms=%u\r\n", (unsigned)s.files, (unsigned)s.folders,
                  (unsigned)(s.bytes >> 20), (unsigned)s.crc, s.complete, !stat("/sd/OrchidRadio", &st), (unsigned)(millis() - s.start));
}

/// Fills the official node list a few at a time, on the loop task that owns it. Also keeps the radio
/// silent: the official code turns the transmitter on when a region is first chosen.
class TestNodes : public concurrency::OSThread
{
    uint32_t added = 0;

  public:
    TestNodes() : concurrency::OSThread("TestNodes") {}

  protected:
    int32_t runOnce() override
    {
        config.lora.tx_enabled = testTransmit;
        for (int i = 0; i < 10 && added < testNodes; ++i, ++added) {
            const uint32_t num = 0x10000000 + added * 7919;
            meshtastic_User user = meshtastic_User_init_zero;
            snprintf(user.id, sizeof(user.id), "!%08x", (unsigned)num);
            snprintf(user.long_name, sizeof(user.long_name), "Test node %u", (unsigned)added);
            snprintf(user.short_name, sizeof(user.short_name), "T%u", (unsigned)added);
            user.public_key.size = 32;
            esp_fill_random(user.public_key.bytes, 32);
            nodeDB->updateUser(num, user);
            meshtastic_Position pos = meshtastic_Position_init_zero;
            pos.has_latitude_i = pos.has_longitude_i = true;
            pos.latitude_i = 100000000 + num % 100000;
            pos.longitude_i = 200000000 + num % 77777;
            nodeDB->updatePosition(num, pos);
        }
        return 50;
    }
};

void testBegin()
{
    ((concurrency::OSThread *)console)->disable(); // it would swallow our lines; the log still prints
    static TestNodes nodes;
}

void testLine(const std::string &line, Orchid::Lcd::Ui &ui, M5Canvas &canvas, Orchid::Lcd::Platform &device)
{
    using namespace Orchid;
    const char *s = line.c_str();
    unsigned a = 0, b = 0, c = 0;
    if (sscanf(s, "key %u %u %u", &a, &b, &c) >= 1) {
        testKeys.push_back({(Lcd::KeyCode)a, (char)b, c != 0});
    } else if (line == "shot") {
        const auto *pixels = static_cast<const uint8_t *>(canvas.getBuffer());
        const size_t stride = canvas.bufferLength() / Lcd::HEIGHT;
        for (int y = 0; y < Lcd::HEIGHT; ++y) {
            char out[320];
            int n = snprintf(out, sizeof(out), "\r\n@@P%03d:", y);
            for (size_t x = 0; x < stride; ++x)
                n += snprintf(out + n, sizeof(out) - n, "%02x", pixels[y * stride + x]);
            snprintf(out + n, sizeof(out) - n, "#\r\n");
            Serial.print(out);
            delay(3);
        }
    } else if (line == "mem") {
        constexpr auto CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        Serial.printf("\r\n@@MEM free=%u largest=%u lowest=%u stack=%u loopstack=%u nodes=%u bt=%d sat=%u\r\n", (unsigned)heap_caps_get_free_size(CAPS),
                      (unsigned)heap_caps_get_largest_free_block(CAPS), (unsigned)heap_caps_get_minimum_free_size(CAPS),
                      (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)uxTaskGetStackHighWaterMark(xTaskGetHandle("loopTask")),
                      (unsigned)nodeDB->getNumMeshNodes(), ui.status().bluetoothConnected, ui.status().satellites);
    } else if (line == "wake") {
        if (ui.dark())
            testKeys.push_back({Lcd::KeyCode::Button, 0, false});
    } else if (line == "card") {
        reportCard();
    } else if (sscanf(s, "transmit %u", &a) == 1) {
        testTransmit = a;
    } else if (sscanf(s, "nodes %u", &a) == 1) {
        testNodes = a;
    } else if (sscanf(s, "sound %u", &a) == 1) {
        const uint32_t start = millis();
        device.play(Lcd::Sound::Direct, a);
        Serial.printf("\r\n@@SOUND ms=%u\r\n", (unsigned)(millis() - start));
    } else if (sscanf(s, "sleep %u", &a) == 1) {
        testWakeAt = millis() + a * 1000;
        Core::sleeps = Core::sleptMs = 0;
        testRxBefore = RadioLibInterface::instance->rxGood;
        Core::sleepWithUsb = true;
        ui.sleepNow();
    } else {
        int channel = 0, used = 0;
        if (sscanf(s, "msg %x %d %n", &a, &channel, &used) >= 2 && used) {
            Core::Event e = {};
            e.type = Core::EventType::Text;
            e.id = esp_random();
            e.from = a;
            e.to = channel < 0 ? ui.status().nodeNum : EVERYONE;
            e.channel = channel < 0 ? 0 : channel;
            e.snr = 6;
            snprintf(e.peerShort, sizeof(e.peerShort), "T%u", (a - 0x10000000) / 7919);
            snprintf(e.peerLong, sizeof(e.peerLong), "Test node %u", (a - 0x10000000) / 7919);
            copyUtf8(e.text, sizeof(e.text), s + used);
            const uint32_t start = millis();
            const bool ok = ui.chats.received(e, ui.status().nodeNum, ui.now());
            Serial.printf("\r\n@@MSG ok=%d ms=%u\r\n", ok, (unsigned)(millis() - start));
        }
    }
}

void testStep(Orchid::Lcd::Ui &ui, M5Canvas &canvas, Orchid::Lcd::Platform &device)
{
    using namespace Orchid;
    static std::string line;
    if (testWakeAt && (int32_t)(millis() - testWakeAt) >= 0) {
        testWakeAt = 0;
        Core::sleepWithUsb = false;
        testKeys.push_back({Lcd::KeyCode::Button, 0, false});
    }
    static uint32_t saidAt = 0;
    if (Core::sleeps && !testWakeAt && millis() - saidAt > 2000) { // repeated: USB needs a while to come back
        saidAt = millis();
        Serial.printf("\r\n@@SLEEP times=%u slept_ms=%u received=%u sent=%u\r\n", (unsigned)Core::sleeps, (unsigned)Core::sleptMs,
                      (unsigned)(RadioLibInterface::instance->rxGood - testRxBefore), (unsigned)RadioLibInterface::instance->txGood);
    }
    while (Serial.available()) {
        const char c = Serial.read();
        if (c == '\n') {
            testLine(line, ui, canvas, device);
            line.clear();
        } else if (c != '\r' && line.size() < 250) {
            line += c;
        }
    }
}
} // namespace
