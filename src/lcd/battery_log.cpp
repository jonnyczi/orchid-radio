#include "lcd/battery_log.h"
#include <algorithm>
#include <stdio.h>
#include <sys/stat.h>

namespace Orchid::Lcd {

void BatteryLog::restart(uint32_t now) {
    Core::resetPowerUse();
    _startAt = now;
    _started = false;
}

void BatteryLog::step(uint32_t now, uint32_t utc, uint8_t percent, bool computer, const char* folder, ChatStore::FileLock* lock) {
    Core::PowerUse use;
    Core::readPowerUse(use);
    if (!use.millivolts) return;
    // The device can tell that it hangs on a computer, but not on a charger: there only the voltage rises.
    if (_started && ((_computer && !computer) || use.millivolts > _lowest + 120)) restart(now);
    _computer = computer;
    if (!_started) {
        _started = true;
        _startPercent = percent;
        _lowest = use.millivolts;
    }
    _lowest = std::min(_lowest, use.millivolts);
    if (!folder || (_writtenAt && now - _writtenAt < EVERY_MS)) return;
    _writtenAt = now ? now : 1;
    if (lock) lock->lock();
    write(folder, now, utc, percent, computer, use);
    if (lock) lock->unlock();
}

void BatteryLog::write(const char* folder, uint32_t now, uint32_t utc, uint8_t percent, bool computer, const Core::PowerUse& use) {
    const std::string ours = std::string(folder) + "/OrchidRadio", path = ours + "/battery.csv";
    mkdir(ours.c_str(), 0777);
    struct stat info;
    bool fresh = stat(path.c_str(), &info) != 0;
    if (!fresh && info.st_size > MAX_FILE) {
        const std::string old = ours + "/battery-old.csv";
        remove(old.c_str());
        fresh = rename(path.c_str(), old.c_str()) == 0;
    }
    FILE* file = fopen(path.c_str(), "a");
    if (!file) return;
    if (fresh) fputs("utc,uptime_s,millivolts,percent,on_computer,asleep_s,screen_s,phone_s,computer_s,packets_s,gps_s,other_s,packets,gps_rest\n", file);
    fprintf(file, "%u,%u,%u,%u,%d,%u", (unsigned)utc, (unsigned)(now / 1000), use.millivolts, percent, computer, (unsigned)(use.asleepMs / 1000));
    for (const uint32_t ms : use.awakeMs) fprintf(file, ",%u", (unsigned)(ms / 1000));
    fprintf(file, ",%u,%u\n", (unsigned)use.packets, (unsigned)use.gps);
    fclose(file);
}

float BatteryLog::fullHours(uint32_t now, uint8_t percent) const {
    const int used = _startPercent - percent;
    const uint32_t s = seconds(now);
    return _started && used >= 5 && s >= 1800 ? s / 3600.0f * 100 / used : 0;
}

} // namespace Orchid::Lcd
