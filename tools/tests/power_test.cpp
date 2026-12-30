// The GPS chip's rest and the battery log, with a pretend clock. Built and run by test_power.py.
#include "bridge/gps_sleep.h"
#include "bridge/naps.h"
#include "lcd/battery_log.h"
#include <cstdio>
#include <fstream>
#include <sstream>

using namespace Orchid;
using Core::GpsRest;
using Core::GpsSleep;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { ++failed; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static Core::PowerUse use = {60000, {1000, 2000, 3000, 4000, 5000, 6000}, 9, 7, 4100, GpsRest::Works, false, false, false, 0};
static int resets = 0;
void Core::readPowerUse(PowerUse& out) { out = use; }
void Core::resetPowerUse() { ++resets; }

/// A chip that sends every second unless it sleeps.
struct Chip {
    bool obeys = true, wakes = true;
    uint32_t until = 0;
    bool slept = false;
    int commands = 0;
    std::string last;
    bool talking(uint32_t now) const { return !slept || (wakes && (int32_t)(now - until) >= 0); }
};

static uint32_t now;
static void pass(GpsSleep& g, Chip& c, uint32_t ms) {
    for (const uint32_t end = now + ms; (int32_t)(end - now) > 0; now += 50) g.run(now % 1000 < 50 && c.talking(now), now);
}
static void wire(GpsSleep& g, Chip& c) {
    g.send = [&c](const std::string& line) {
        ++c.commands;
        c.last = line;
        if (c.obeys) { c.slept = true; c.until = now + strtoul(line.c_str() + 8, nullptr, 10) * 1000; }
    };
}

static void gps(uint32_t start) {
    now = start;
    {   // Obeys: one command per pause, awake again for the next search.
        GpsSleep g; Chip c; wire(g, c);
        g.power(true, 0, now);
        CHECK(g.busy(now));
        pass(g, c, 70000);
        CHECK(!g.busy(now)); // a long search does not keep the device awake
        g.power(false, 600000, now);
        CHECK(c.last == "$PCAS12,600*18\r\n");
        CHECK(g.busy(now));
        pass(g, c, 10000);
        CHECK(!g.busy(now) && g.state() == GpsRest::Works && c.commands == 1);
        pass(g, c, 591000);
        CHECK(!g.asleep(now));
        g.power(true, 0, now);
        pass(g, c, 20000);
        CHECK(g.state() == GpsRest::Works);
        g.power(false, 3600000, now); // longer than one command may last
        pass(g, c, 3600000);
        CHECK(c.commands >= 5 && c.commands <= 6);
        g.power(false, 0, now); // switched off
        pass(g, c, 7200000);
        CHECK(c.commands >= 12);
    }
    {   // Ignores it: two tries, then peace.
        GpsSleep g; Chip c; c.obeys = false; wire(g, c);
        g.power(false, 900000, now);
        pass(g, c, 900000);
        CHECK(g.state() == GpsRest::Ignored && c.commands == 2 && !g.busy(now) && !g.asleep(now));
        g.power(false, 900000, now);
        pass(g, c, 900000);
        CHECK(c.commands == 2);
    }
    {   // Never comes back: not sent again.
        GpsSleep g; Chip c; c.wakes = false; wire(g, c);
        g.power(false, 60000, now);
        pass(g, c, 62000);
        g.power(true, 0, now);
        pass(g, c, 15000);
        CHECK(g.state() == GpsRest::Ignored);
        g.power(false, 60000, now);
        CHECK(c.commands == 1);
    }
}

static void moreGps(uint32_t start) {
    now = start;
    {   // The pause gets longer when the screen goes dark, and shorter when it comes on.
        GpsSleep g; Chip c; wire(g, c);
        g.power(false, 60000, now);
        pass(g, c, 50000);
        g.chunk = 120000;
        g.power(false, 840000, now);
        CHECK(c.commands == 1 && g.asleep(now));
        pass(g, c, 20000);
        CHECK(c.commands == 2 && c.last.rfind("$PCAS12,120*", 0) == 0);
        pass(g, c, 110000);
        g.power(true, 0, now); // back within a chunk
        pass(g, c, 20000);
        CHECK(!g.asleep(now) && c.talking(now) && g.state() == GpsRest::Works);
    }
    {   // Misses one command: told again. Misses all: left alone until the next pause.
        GpsSleep g; Chip c; wire(g, c);
        g.power(false, 60000, now);
        pass(g, c, 62000);
        c.obeys = false;
        g.power(false, 600000, now);
        pass(g, c, 1000);
        c.obeys = true;
        pass(g, c, 3000);
        CHECK(!c.talking(now));
        const int before = c.commands;
        pass(g, c, 500000);
        CHECK(c.commands == before);
        pass(g, c, 100000);
        c.obeys = false;
        g.power(false, 600000, now);
        const int then = c.commands;
        pass(g, c, 300000);
        CHECK(c.commands <= then + 5 && g.state() == GpsRest::Works);
    }
}

struct Packet {
    uint32_t to;
    struct {
        int portnum;
        bool want_response;
        struct { size_t size; uint8_t bytes[8]; } payload;
    } decoded;
};

/// Only the user counts, not what the app sends while it is merely connected.
static void appActions() {
    constexpr uint32_t ALL = 0xffffffff, NODE = 0x1234;
    using Naps::isUserAction;
    CHECK(isUserAction(Packet{ALL, {1, false, {2, {'h', 'i'}}}}));
    CHECK(isUserAction(Packet{NODE, {70, true, {}}}));
    CHECK(isUserAction(Packet{NODE, {67, true, {}}})); // asks for telemetry
    CHECK(isUserAction(Packet{NODE, {6, true, {2, {0x08, 0x01}}}})); // a setting
    CHECK(!isUserAction(Packet{NODE, {6, false, {6, {0xdd, 0x02, 1, 2, 3, 4}}}})); // the clock
    CHECK(!isUserAction(Packet{ALL, {3, false, {4, {1, 2, 3, 4}}}})); // the phone's position
    CHECK(!isUserAction(Packet{ALL, {4, true, {}}}));
    CHECK(!isUserAction(Packet{NODE, {5, false, {}}})); // a receipt
    CHECK(!isUserAction(Packet{NODE, {71, true, {}}}));
}

static int lines(const std::string& path) {
    std::ifstream in(path);
    int n = 0;
    for (std::string l; std::getline(in, l);) ++n;
    return n;
}

int main(int, char** argv) {
    gps(1000);
    gps(0u - 1000000u); // across the wrap of the clock
    appActions();
    moreGps(1000);
    moreGps(0u - 100000u);

    const std::string folder = argv[1], file = folder + "/OrchidRadio/battery.csv";
    Lcd::BatteryLog log;
    uint32_t t = 5000;
    log.step(t, 0, 90, false, folder.c_str(), nullptr);
    CHECK(lines(file) == 2 && log.startPercent() == 90 && log.fullHours(t, 90) == 0);
    for (int i = 0; i < 60; ++i) log.step(t += 60000, 1, 80, false, folder.c_str(), nullptr);
    CHECK(lines(file) == 8);
    CHECK((int)(log.fullHours(t, 80) + 0.5f) == 10); // 10% in an hour
    std::ifstream in(file);
    std::string first, second;
    std::getline(in, first); std::getline(in, second);
    CHECK(second == "0,5,4100,90,0,60,1,2,3,4,5,6,7,1");
    CHECK(std::count(first.begin(), first.end(), ',') == std::count(second.begin(), second.end(), ','));
    use.millivolts = 3700; log.step(t += 1000, 1, 34, false, nullptr, nullptr);
    CHECK(resets == 0);
    use.millivolts = 3900; log.step(t += 1000, 1, 60, false, nullptr, nullptr); // a charger
    CHECK(resets == 1 && log.startPercent() == 60 && log.seconds(t) == 0);
    log.step(t += 1000, 1, 60, true, nullptr, nullptr);
    log.step(t += 1000, 1, 61, false, nullptr, nullptr); // unplugged from the computer
    CHECK(resets == 2 && log.startPercent() == 61);
    puts(failed ? "failed" : "ok");
    return failed != 0;
}
