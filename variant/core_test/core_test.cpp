// Stands in for the screens on Linux: reads commands from stdin and prints what the UI would see.
// Lines start with "UI " so that a test can pick them out of the firmware log.
#include "bridge/core.h"
#include "platform/portduino/PortduinoGlue.h"
#include <Arduino.h>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

using namespace Orchid;
bool bluetoothPaused = false;

static void printState()
{
    Core::Settings s;
    Core::Status t;
    Core::readSettings(s);
    Core::readStatus(t);
    printf("UI state node=!%08x long=%s short=%s region=%s preset=%s slot=%u freq=%.3f hop=%u role=%u applied=%u restarting=%d tz=%d\n",
           t.nodeNum, s.longName, s.shortName, Core::regionName(s.region), Core::presetName(s.preset, false), s.slot,
           t.frequency, s.hopLimit, s.role, t.appliedCommand, t.restarting, s.utcOffset);
    for (int i = 0; i < 8; ++i)
        if (s.channels[i].enabled)
            printf("UI channel %d primary=%d label=%s name=%s psk=%u\n", i, s.channels[i].primary, s.channels[i].label,
                   s.channels[i].name, s.channels[i].pskLen);
    std::vector<Core::Node> nodes;
    Core::readNodes(nodes);
    for (const auto &n : nodes) {
        char weather[40] = "";
        if (n.hasEnvironment)
            Core::weatherText(weather, sizeof(weather), n.temperature, n.humidity, n.pressure);
        printf("UI node !%08x %s/%s key=%d pos=%d lat=%d lon=%d fav=%d ign=%d mute=%d verified=%d bat=%d weather=%s\n", n.num, n.longName,
               n.shortName, n.hasKey, n.hasPosition, n.latI, n.lonI, n.favorite, n.ignored, n.muted, n.keyVerified,
               n.hasBattery ? n.battery : -1, weather);
    }
}

static void printVerification()
{
    static const char *stages[] = {"none", "waiting", "enter", "checking", "show", "compare"};
    Core::Verification v;
    Core::readVerification(v);
    printf("UI verify stage=%s wrong=%d name=%s number=%u code=%s\n", stages[(int)v.stage], v.wrongNumber, v.name, v.number, v.code);
}

static void printRemote()
{
    Core::Remote r;
    Core::readRemote(r);
    printf("UI remote busy=%d have=%x channels=%x error=[%s] done=[%s] long=%s short=%s fw=%s role=%u region=%u preset=%u hop=%u\n",
           r.busy, r.have, r.channelsHave, r.error, r.done, r.longName, r.shortName, r.firmware, r.role, r.region, r.preset,
           r.hopLimit);
    for (int i = 0; i < 8; ++i)
        if (r.channelsHave & (1 << i))
            printf("UI remote channel %d enabled=%d primary=%d label=%s psk=%u\n", i, r.channels[i].enabled,
                   r.channels[i].primary, r.channels[i].label, r.channels[i].pskLen);
}

static void events()
{
    static const char *names[] = {"text", "delivered", "failed", "traceroute", "waypoint", "answer", "notice"};
    for (;;) {
        Core::Event e;
        while (Core::nextEvent(e)) {
            printf("UI %s id=%u from=!%08x to=!%08x ch=%u hops=%u/%u muted=%d reply=%u emoji=%d text=%s\n", names[(int)e.type], e.id, e.from, e.to,
                   e.channel, e.routeCount, e.backCount, e.muted, e.replyTo, e.emoji, e.text);
            fflush(stdout);
        }
        delay(20);
    }
}

static void commands()
{
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream in(line);
        std::string op, rest;
        in >> op;
        Core::Settings s;
        Core::readSettings(s);
        if (op == "state") {
            printState();
        } else if (op == "text") {
            uint32_t id, to;
            unsigned ch;
            in >> id >> std::hex >> to >> std::dec >> ch >> std::ws;
            std::getline(in, rest);
            printf("UI queued %u\n", Core::sendText(id, to, ch, rest.c_str()));
        } else if (op == "reply" || op == "react") { // reply <id> <to> <channel> <packet> <text>
            uint32_t id, to, packet;
            unsigned ch;
            in >> id >> std::hex >> to >> std::dec >> ch >> packet >> std::ws;
            std::getline(in, rest);
            Core::sendText(id, to, ch, rest.c_str(), packet, op == "react");
        } else if (op == "node") { // node <id> <node> <action number>
            uint32_t id, node;
            int action;
            in >> id >> std::hex >> node >> std::dec >> action;
            Core::nodeAction(id, node, (Core::NodeAction)action);
        } else if (op == "query") { // query <sort> <self> <first> <only> [find]
            int sort, self, first;
            Core::NodeQuery q;
            in >> sort >> self >> first >> std::hex >> q.only >> std::dec >> std::ws;
            std::getline(in, rest);
            q.sort = (Core::NodeSort)sort, q.selfFirst = self, q.first = first;
            strncpy(q.find, rest.c_str(), sizeof(q.find) - 1);
            const uint32_t seq = Core::queryNodes(q);
            Core::Status t;
            for (int i = 0; i < 100; ++i) {
                Core::readStatus(t);
                if (t.nodeQuery == seq)
                    break;
                delay(20);
            }
            std::vector<Core::Node> nodes;
            Core::readNodes(nodes);
            printf("UI query done=%d total=%u rows=%u:", t.nodeQuery == seq, t.nodeTotal, (unsigned)nodes.size());
            for (const auto &n : nodes)
                printf(" %s", n.shortName);
            printf(".\n");
        } else if (op == "packets") {
            Core::Packet list[16];
            const size_t n = Core::readPackets(list, 16);
            for (size_t i = 0; i < n; ++i)
                printf("UI packet kind=%d from=!%08x name=%s port=%s\n", (int)list[i].kind, list[i].from, list[i].name,
                       Core::packetName(list[i].port));
        } else if (op == "verify") {
            printVerification();
        } else if (op == "vstart") {
            uint32_t node;
            in >> std::hex >> node;
            Core::startVerification(node);
        } else if (op == "vnumber" || op == "vfinish") {
            uint32_t n;
            in >> n;
            op == "vnumber" ? Core::enterVerificationNumber(n) : Core::finishVerification(n);
        } else if (op == "remote") {
            printRemote();
        } else if (op == "sopen" || op == "sset") { // sopen <node|0> <section name>; sset <section> <field>=<value>
            uint32_t node = 0;
            if (op == "sopen")
                in >> std::hex >> node >> std::dec;
            std::string name;
            in >> name;
            int s = 0;
            while (s + 1 < Core::sectionCount() && std::string(Core::section(s).label).rfind(name, 0) != 0)
                ++s;
            if (op == "sopen") {
                Core::openSection(node, s);
                Core::SectionState state;
                for (int i = 0; i < 2000; ++i) {
                    delay(20);
                    Core::readSection(state);
                    if (state.section == s && (state.ready || *state.error) && !state.busy)
                        break;
                }
                printf("UI section %s ready=%d error=[%s]\n", Core::section(s).label, state.ready, state.error);
                for (int i = 0; const auto *f = Core::field(s, i); ++i) {
                    Core::FieldValue v;
                    if (Core::readField(i, v))
                        printf("UI field %s=%s%d\n", f->label, v.text, (int)v.number);
                }
            } else {
                std::getline(in >> std::ws, rest);
                const size_t eq = rest.find('=');
                Core::FieldValue v = {};
                for (int i = 0; const auto *f = Core::field(s, i); ++i) {
                    if (rest.substr(0, eq) != f->label)
                        continue;
                    if (f->kind == Core::FieldKind::Text || f->kind == Core::FieldKind::Key)
                        strlcpy(v.text, rest.c_str() + eq + 1, sizeof(v.text));
                    else
                        v.number = atoi(rest.c_str() + eq + 1);
                    Core::changeField(s, i, v);
                }
                Core::SectionState state = {};
                for (int i = 0; i < 2000 && !*state.done && !*state.error; ++i) {
                    delay(20);
                    Core::readSection(state);
                }
                printf("UI set done=[%s] error=[%s]\n", state.done, state.error);
            }
        } else if (op == "psave") { // psave <file> <with identity>
            int identity;
            in >> rest >> identity;
            Core::requestProfile(identity);
            std::string data;
            for (int i = 0; i < 100 && !Core::takeProfile(data); ++i)
                delay(20);
            std::ofstream(rest, std::ios::binary) << data;
            printf("UI saved %zu\n", data.size());
        } else if (op == "pload") {
            int identity;
            in >> rest >> identity;
            std::ifstream file(rest, std::ios::binary);
            const std::string data((std::istreambuf_iterator<char>(file)), {});
            Core::ProfileInfo info;
            const bool ok = Core::describeProfile(data, info);
            printf("UI profile ok=%d name=%s region=%u channels=%u identity=%d\n", ok, info.longName, info.region, info.channels, info.hasIdentity);
            if (ok)
                Core::applyProfile(data, (Core::LoadPart)identity);
        } else if (op == "ropen") {
            uint32_t node;
            in >> std::hex >> node;
            Core::openRemote(node);
        } else if (op == "rchannels") {
            Core::readRemoteChannels();
        } else if (op == "rname") {
            Core::Remote r;
            Core::readRemote(r);
            in >> r.shortName >> std::ws;
            std::getline(in, rest);
            strncpy(r.longName, rest.c_str(), sizeof(r.longName) - 1);
            Core::changeRemote(r, Core::RemoteSet::Name);
        } else if (op == "rhop" || op == "rrole") {
            Core::Remote r;
            unsigned value;
            Core::readRemote(r);
            in >> value;
            (op == "rhop" ? r.hopLimit : r.role) = value;
            Core::changeRemote(r, op == "rhop" ? Core::RemoteSet::HopLimit : Core::RemoteSet::Role);
        } else if (op == "rchannel") {
            Core::Remote r;
            Core::readRemote(r);
            unsigned i;
            in >> i;
            r.channels[i & 7] = s.channels[i & 7]; // our own channel of that number
            Core::changeRemote(r, Core::RemoteSet::Channel, i & 7);
        } else if (op == "rreboot") {
            Core::Remote r;
            Core::readRemote(r);
            Core::changeRemote(r, Core::RemoteSet::Reboot);
        } else if (op == "trace") {
            uint32_t id, to;
            in >> id >> std::hex >> to;
            Core::sendTraceroute(id, to);
        } else if (op == "name") {
            in >> s.shortName >> std::ws;
            std::getline(in, rest);
            strncpy(s.longName, rest.c_str(), sizeof(s.longName) - 1);
            Core::applySettings(s, Core::ChangedOwner);
        } else if (op == "lora") {
            unsigned region, preset, slot, hop;
            in >> region >> preset >> slot >> hop;
            s.region = region, s.preset = preset, s.hopLimit = hop, s.usePreset = true;
            if (slot)
                s.slot = slot;
            Core::applySettings(s, Core::ChangedLora);
        } else if (op == "channel") {
            unsigned i;
            in >> i;
            Core::Channel &c = s.channels[i & 7];
            memset(&c, 0, sizeof(c));
            c.enabled = true;
            in >> c.name;
            c.pskLen = 32;
            memset(c.psk, 0x42, 32);
            c.positionBits = 32;
            Core::applySettings(s, Core::ChangedChannels);
        } else if (op == "share") { // share <channel> <bits>
            unsigned i, bits;
            in >> i >> bits;
            s.channels[i & 7].positionBits = bits;
            Core::applySettings(s, Core::ChangedChannels);
        } else if (op == "tz") {
            int tz;
            in >> tz;
            s.utcOffset = tz;
            Core::applySettings(s, Core::ChangedDevice);
        } else if (op == "pos") {
            int lat, lon, alt;
            in >> lat >> lon >> alt;
            Core::setPosition(lat, lon, alt);
        } else if (op == "announce") {
            Core::announce();
        } else if (op == "regions") {
            for (const auto &r : Core::regions())
                printf("UI region %u %s duty=%u slots=%u f1=%.4f\n", r.code, r.name, r.dutyCycle, Core::slotCount(r.code, 0),
                       Core::slotFrequency(r.code, 0, 1));
        } else if (op == "flush") {
            printf("UI flushed %d\n", Core::flush(3000));
        }
        fflush(stdout);
    }
}

void lateInitVariant()
{
    // The simulated radio is chosen by now. Left on, this flag also disables direct-message encryption,
    // and receivers reject direct messages without it.
    portduino_config.force_simradio = false;
    Core::begin();
    printf("UI ready\n");
    fflush(stdout);
    std::thread(events).detach();
    std::thread(commands).detach();
}
