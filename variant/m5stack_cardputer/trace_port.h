#pragma once
// Only in [env:cardputer-trace]: the normal firmware, plus OrchidRadio/trace.csv on the SD card with what the device
// does, also while it is dark. Lines in over USB: "time <utc>" sets the clock, "now" shows the newest line,
// "dump" sends the file, "mark <text>" notes the start of a test.
// "why" shows what wakes it, "button" presses the top button.
#include "SerialConsole.h"
#include "concurrency/OSThread.h"
#include <esp_timer.h>
#include <string.h>
#include "gps/RTC.h"
#include <string>
#include <sys/time.h>

namespace Orchid::Naps
{
const uint32_t *plannedNaps();
const uint32_t *endedNaps();
} // namespace Orchid::Naps
namespace Orchid::Core
{
uint32_t lastAppPacket();
} // namespace Orchid::Core

namespace
{
struct Peek : Thread {
    using Thread::interval;
    static unsigned long every(Thread *thread) { return thread->*&Peek::interval; }
};

bool tracePress = false; // both on the UI task
constexpr char TRACE_FILE[] = "/sd/OrchidRadio/trace.csv";
constexpr char TRACE_COLUMNS[] = "utc,uptime_ms,millivolts,usb,dark,bt_on,bt_connected,gps,gps_rest,sats,naps,asleep_ms,screen_ms,"
                                 "phone_ms,computer_ms,packets_ms,gps_ms,other_ms,rx,tx,note";

std::string traceLine(Orchid::Lcd::Ui &ui, const char *note)
{
    using namespace Orchid;
    Core::PowerUse p;
    Core::readPowerUse(p);
    Core::Status s;
    Core::readStatus(s);
    char out[320];
    int n = snprintf(out, sizeof(out), "%u,%u,%u,%d,%d,%d,%d,%s,%u,%u,%u,%u", (unsigned)s.utc, (unsigned)millis(), p.millivolts, ui.onComputer(),
                     ui.dark(), p.bluetoothOn, s.bluetoothConnected, p.gpsAsleep ? "asleep" : p.gpsSearching ? "search" : "idle",
                     (unsigned)p.gps, s.satellites, (unsigned)p.naps, (unsigned)p.asleepMs);
    for (const uint32_t ms : p.awakeMs)
        n += snprintf(out + n, sizeof(out) - n, ",%u", (unsigned)ms);
    snprintf(out + n, sizeof(out) - n, ",%u,%u,%s", (unsigned)s.rxGood, (unsigned)s.txGood, note);
    return out;
}

void traceStep(Orchid::Lcd::Ui &ui)
{
    static std::string pending = std::string(TRACE_COLUMNS) + "\n", line;
    static uint32_t lineAt = 0, savedAt = 0, was = ~0u;
    static bool started = false;
    if (!started) {
        started = true;
        ((concurrency::OSThread *)console)->disable(); // it would swallow our lines; the log still prints
    }
    const auto note = [&](const char *text) {
        pending += traceLine(ui, text) + "\n";
        lineAt = millis();
    };
    const auto save = [&] {
        savedAt = millis();
        concurrency::LockGuard guard(spiLock);
        if (FILE *file = fopen(TRACE_FILE, "a")) {
            fputs(pending.c_str(), file);
            fclose(file);
            pending.clear();
        } else if (pending.size() > 8000) {
            pending.clear();
        }
    };
    static uint16_t every = 0;
    Orchid::Core::PowerUse use;
    Orchid::Core::readPowerUse(use);
    if (use.phoneEveryMs != every) {
        every = use.phoneEveryMs;
        char text[32];
        snprintf(text, sizeof(text), "phone every %u ms", every);
        note(text);
    }
    static uint32_t appPacket = 0;
    if (const uint32_t p = Orchid::Core::lastAppPacket(); p != appPacket) {
        appPacket = p;
        char text[40];
        snprintf(text, sizeof(text), "app sent port %u%s", (unsigned)(p >> 16), p & 0x8000 ? " (user)" : "");
        note(text);
    }
    const uint32_t is = ui.dark() | ui.status().bluetoothConnected << 1 | ui.onComputer() << 2;
    if (is != was || millis() - lineAt >= 10000) {
        note(is != was ? "change" : "");
        was = is;
    }
    if (millis() - savedAt >= 60000)
        save();
    while (Serial.available()) {
        const char c = Serial.read();
        if (c != '\n') {
            if (c != '\r' && line.size() < 100)
                line += c;
            continue;
        }
        unsigned long utc = 0;
        if (sscanf(line.c_str(), "time %lu", &utc) == 1) {
            const struct timeval tv = {(time_t)utc, 0};
            perhapsSetRTC(RTCQualityNTP, &tv, true);
        } else if (line.rfind("mark ", 0) == 0) {
            note(line.c_str() + 5);
            save();
        } else if (line == "naps on" || line == "naps off") {
            Orchid::Core::allowNaps(line == "naps on");
            note(line.c_str());
            save();
        } else if (line == "button") {
            tracePress = true;
        } else if (line == "why") {
            for (int i = 0; i < 8; ++i)
                Serial.printf("\r\n@@planned %d: %u", i, (unsigned)Orchid::Naps::plannedNaps()[i]);
            for (int i = 0; i < 16; ++i)
                Serial.printf("\r\n@@ended %d: %u", i, (unsigned)Orchid::Naps::endedNaps()[i]);
            for (int i = 0; i < concurrency::mainController.size(); ++i) {
                Thread *thread = concurrency::mainController.get(i);
                if (thread && thread->enabled)
                    Serial.printf("\r\n@@thread %s: %d ms", thread->ThreadName.c_str(), (int)Peek::every(thread));
                delay(3);
            }
            char *text = nullptr;
            size_t size = 0;
            if (FILE *memory = open_memstream(&text, &size)) {
                esp_timer_dump(memory);
                fclose(memory);
                for (char *row = strtok(text, "\n"); row; row = strtok(nullptr, "\n")) {
                    Serial.printf("\r\n@@timer %s", row);
                    delay(3);
                }
                free(text);
            }
            Serial.print("\r\n@@END\r\n");
        } else if (line == "dump") {
            save();
            concurrency::LockGuard guard(spiLock);
            if (FILE *file = fopen(TRACE_FILE, "r")) {
                char text[340];
                while (fgets(text, sizeof(text), file)) {
                    text[strcspn(text, "\n")] = 0;
                    Serial.printf("\r\n@@T%s#\r\n", text);
                    delay(2);
                }
                fclose(file);
            }
            Serial.print("\r\n@@END\r\n");
        }
        if (line == "now" || utc) {
            char local[16] = "";
            ui.clockText(getValidTime(RTCQualityFromNet), local, sizeof(local));
            Serial.printf("\r\n@@N%s#\r\n@@CLOCK utc=%u shows=%s offset=%d\r\n", traceLine(ui, "").c_str(),
                          (unsigned)getValidTime(RTCQualityFromNet), local, (int)ui.settings.utcOffset);
        }
        line.clear();
    }
}
} // namespace
