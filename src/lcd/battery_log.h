#pragma once
// What the battery did since the device came off the charger: for the screen, and as lines in
// OrchidRadio/battery.csv on the SD card.
#include "bridge/core.h"
#include "lcd/chat_store.h"
#include <stdint.h>

namespace Orchid::Lcd {

class BatteryLog {
public:
    static constexpr uint32_t EVERY_MS = 10 * 60 * 1000;
    static constexpr long MAX_FILE = 512 * 1024; // then it becomes battery-old.csv

    /// Often. `folder` is that of the SD card, null without one.
    void step(uint32_t now, uint32_t utc, uint8_t percent, bool computer, const char* folder, ChatStore::FileLock* lock);
    void restart(uint32_t now);

    uint8_t startPercent() const { return _startPercent; }
    uint32_t seconds(uint32_t now) const { return (now - _startAt) / 1000; }
    /// Hours a full battery would last at this rate, 0 = too early to say.
    float fullHours(uint32_t now, uint8_t percent) const;

private:
    uint32_t _startAt = 0, _writtenAt = 0;
    uint16_t _lowest = 0;
    uint8_t _startPercent = 0;
    bool _started = false, _computer = false;

    static void write(const char* folder, uint32_t now, uint32_t utc, uint8_t percent, bool computer, const Core::PowerUse& use);
};

} // namespace Orchid::Lcd
