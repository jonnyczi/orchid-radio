#pragma once
// Rests a GPS chip that has no power switch. The official code can only switch off GPS chips that have a pin
// for it; the CASIC chips (ATGM336H and relatives) may also obey "$PCAS12,<seconds>", but not every module
// does. So the first tries are watched, and a module that keeps talking or does not come back is left alone.
#include "bridge/core.h"
#include <algorithm>
#include <functional>
#include <stdint.h>
#include <stdio.h>
#include <string>

namespace Orchid::Core {

class GpsSleep {
public:
    static constexpr uint32_t CHUNK_MS = 15 * 60 * 1000; // a chip nobody can wake is never gone for longer
    static constexpr uint32_t SETTLE_MS = 1500, WATCH_MS = 4500, WAKE_MS = 10000;
    static constexpr uint32_t SEARCH_MS = 60000; // how long a search may keep a dark device awake

    static constexpr uint32_t REPEATS = 5; // for a chip that woke up and missed the command

    std::function<void(const std::string&)> send;
    uint32_t chunk = CHUNK_MS; // shorter: sooner back when a search starts early

    /// The official code starts a search, or ends one. `ms` = until the next one, 0 = until told otherwise.
    /// Said again during a pause, with what is left of it.
    void power(bool search, uint32_t ms, uint32_t now) {
        if (search) {
            _searching = true;
            _watching = false;
            _wanted = false;
            _heard = false;
            _checkWake = _slept && !asleep(now);
            _searchAt = now;
            return;
        }
        _searching = false;
        _wanted = true;
        _forever = !ms;
        _wantedUntil = now + ms;
        if (!asleep(now)) rest(now);
    }

    /// Often. `heard`: the chip has sent something since the last call.
    void run(bool heard, uint32_t now) {
        if (heard) _heard = true;
        if (!asleep(now)) _resting = false; // forgotten in time: the clock wraps
        if (_watching && now - _sentAt >= SETTLE_MS) {
            if (heard) { // still talking
                _watching = false;
                _slept = false;
                _resting = false;
                if (++_ignored >= 2) _state = GpsRest::Ignored;
            } else if (now - _sentAt >= WATCH_MS) {
                _watching = false;
                _slept = true;
                _ignored = 0;
                _state = GpsRest::Works;
            }
        }
        if (_searching && _checkWake && now - _searchAt >= WAKE_MS) {
            _checkWake = false;
            if (!_heard) _state = GpsRest::Ignored; // it slept too well: never again until a restart
        }
        if (_wanted && !_watching && !asleep(now)) rest(now);
        else if (_wanted && _slept && heard && asleep(now) && now - _sentAt >= SETTLE_MS && _repeats < REPEATS) {
            const uint8_t repeats = _repeats + 1;
            rest(now);
            _repeats = repeats;
        }
    }

    /// Reasons for a dark device to stay awake: to see whether the chip obeys, and to read a position.
    bool busy(uint32_t now) const { return _watching || (_searching && now - _searchAt < SEARCH_MS); }
    bool asleep(uint32_t now) const { return _resting && (int32_t)(_until - now) > 0; }
    uint32_t remaining(uint32_t now) const { return asleep(now) ? _until - now : 0; }
    bool searching() const { return _searching; }
    GpsRest state() const { return _state; }

private:
    GpsRest _state = GpsRest::Unknown;
    bool _searching = false, _wanted = false, _forever = false, _watching = false, _slept = false, _resting = false;
    bool _heard = false, _checkWake = false;
    uint32_t _wantedUntil = 0, _until = 0, _sentAt = 0, _searchAt = 0;
    uint8_t _ignored = 0, _repeats = 0;

    void rest(uint32_t now) {
        if (_state == GpsRest::Ignored) return;
        const int32_t left = _forever ? (int32_t)chunk : (int32_t)(_wantedUntil - now);
        if (left < 20000) return; // not worth it
        const uint32_t seconds = std::min(std::min<uint32_t>(left, chunk), CHUNK_MS) / 1000;
        char text[24];
        snprintf(text, sizeof(text), "PCAS12,%u", (unsigned)seconds);
        uint8_t sum = 0;
        for (const char* p = text; *p; ++p) sum ^= *p;
        char line[32];
        snprintf(line, sizeof(line), "$%s*%02X\r\n", text, sum);
        if (send) send(line);
        _sentAt = now;
        _until = now + seconds * 1000 + 500;
        _resting = true;
        _repeats = 0;
        _watching = !_slept; // once it has obeyed, only waking up is checked
    }
};

} // namespace Orchid::Core
