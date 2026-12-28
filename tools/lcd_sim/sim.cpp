// Runs the small-screen interface on a computer, with a pretend mesh behind it.
// Reads one command per line: "key <name or letter>", "fn <letter>", "type <text>", "wait <ms>",
// "shot <file.ppm>", "text <from> <to> <channel> <text>", "ack <from>", "pin <n>", and so on. See tour.txt.
#include "lcd/logo.h"
#include "lcd/ui.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace Orchid;
using namespace Orchid::Lcd;

static uint32_t clockMs = 1000;
constexpr uint32_t NOW = 1798457520, SELF = 0x5a17c0de;

// ---------------------------------------------------------------- the pretend mesh
namespace Orchid::Core {
static Settings settings;
static Status state;
static std::vector<Node> nodes;
static NodeQuery query;
static std::deque<Event> events;
static uint32_t pin = NO_PIN;
static uint32_t lastText;
static std::vector<Packet> packets;

static void log(const char* what) { printf("CORE %s\n", what); }

bool ready() { return true; }
void readSettings(Settings& out) { out = settings; }
static std::vector<Node> matching() {
    std::vector<Node> out;
    for (const auto& n : nodes) {
        if (query.only ? n.num != query.only : (!query.selfFirst && n.num == SELF) || (query.withPosition && !n.hasPosition)) continue;
        if (!query.only && *query.find && !strcasestr(n.longName, query.find) && !strcasestr(n.shortName, query.find)) continue;
        out.push_back(n);
    }
    std::stable_sort(out.begin(), out.end(), [](const Node& a, const Node& b) {
        if ((a.num == SELF) != (b.num == SELF)) return a.num == SELF;
        if (query.favoritesFirst && a.favorite != b.favorite) return a.favorite;
        if (query.sort == NodeSort::Name) return strcasecmp(a.longName, b.longName) < 0;
        return a.lastHeardEpoch > b.lastHeardEpoch;
    });
    return out;
}
void readStatus(Status& out) { state.utc = NOW + clockMs / 1000; state.nodeTotal = matching().size(); out = state; }
void readNodes(std::vector<Node>& out) {
    out = matching();
    out.erase(out.begin(), out.begin() + std::min<size_t>(query.first, out.size()));
    if (out.size() > 8) out.resize(8);
}
uint32_t queryNodes(const NodeQuery& q) { query = q; ++state.nodeGeneration; return ++state.nodeQuery; }
size_t readPackets(Packet* out, size_t max) { size_t n = std::min(max, packets.size()); std::copy_n(packets.begin(), n, out); return n; }
const char* packetName(uint8_t port) { return port == 1 ? "Message" : port == 3 ? "Position" : port == 4 ? "Name" : port == 5 ? "Confirmation" : "Telemetry"; }
bool nextEvent(Event& out) { if (events.empty()) return false; out = events.front(); events.pop_front(); return true; }
uint32_t pairingPin() { return pin; }
const char* coreVersion() { return "2.8.4"; }
const std::vector<RegionOption>& regions() {
    static const std::vector<RegionOption> list = {{1, "US", 100, 30}, {3, "EU_868", 10, 27}, {8, "TW", 100, 27}, {6, "ANZ", 100, 30}, {12, "TH", 100, 16}, {18, "SG_923", 100, 20}, {21, "KZ_863", 100, 30}};
    return list;
}
const char* regionName(uint8_t r) { for (const auto& o : regions()) if (o.code == r) return o.name; return "UNSET"; }
bool presetAllowed(uint8_t, uint8_t p) { return p < 9; }
const char* presetName(uint8_t p, bool) {
    static const char* const N[] = {"LongFast", "LongSlow", "VeryLongSlow", "MediumSlow", "MediumFast", "ShortSlow", "ShortFast", "LongMod", "ShortTurbo"};
    return p < 9 ? N[p] : "Invalid";
}
static uint32_t did(const char* what) { log(what); return ++state.appliedCommand; }
uint32_t applySettings(const Settings& s, uint32_t changed) { settings = s; printf("CORE settings changed=%u\n", changed); return ++state.appliedCommand; }
uint32_t sendText(uint32_t id, uint32_t to, uint8_t channel, const char* text, uint32_t reply, bool emoji) {
    printf("CORE send to=%08x channel=%u reply=%u emoji=%d text=[%s]\n", to, channel, reply, emoji, text);
    lastText = id;
    return ++state.appliedCommand;
}
uint32_t sendTraceroute(uint32_t, uint32_t) { return did("traceroute"); }
uint32_t announce() { return did("announce"); }
static Remote remote;
static bool allowed = true;
void readRemote(Remote& out) { out = remote; }
uint32_t openRemote(uint32_t node) {
    remote = {};
    remote.node = node;
    if (!node) return did("remote closed");
    if (!allowed) strcpy(remote.error, "this device is not an admin there");
    else {
        remote.have = 15;
        strcpy(remote.longName, "Hilltop"); strcpy(remote.shortName, "HILL"); strcpy(remote.firmware, "2.7.26");
        remote.region = 8; remote.preset = 4; remote.usePreset = true; remote.hopLimit = 3;
    }
    return did("remote opened");
}
uint32_t readRemoteChannels() { remote.channelsHave = 255; memcpy(remote.channels, settings.channels, sizeof(remote.channels)); return did("remote channels"); }
uint32_t changeRemote(const Remote& wanted, RemoteSet what, uint8_t index) {
    printf("CORE remote change %d index=%u\n", (int)what, index);
    remote = wanted;
    strcpy(remote.done, "Saved");
    return ++state.appliedCommand;
}
static std::string profile;
uint32_t requestProfile(bool identity) { profile = identity ? "PROFILE+KEY" : "PROFILE"; return did("profile wanted"); }
bool takeProfile(std::string& out) { if (profile.empty()) return false; out.swap(profile); profile.clear(); return true; }
bool describeProfile(const std::string& data, ProfileInfo& out) {
    out = {};
    if (data.rfind("PROFILE", 0)) return false;
    strcpy(out.longName, "Test handheld"); out.region = 8; out.channels = 3; out.hasIdentity = data.size() > 7;
    return true;
}
uint32_t applyProfile(const std::string& data, LoadPart part) { printf("CORE profile applied %zu part=%d\n", data.size(), (int)part); return ++state.appliedCommand; }

static const FieldOption HOPS[] = {{1, "1"}, {3, "3"}, {7, "7"}, {0, "automatic"}};
static const Section SECTIONS[] = {{"Radio", false}, {"Administrators", false}, {"MQTT", false}, {"Network", true}};
static const Field FIELDS[] = {
    {"Use a preset", FieldKind::Toggle, FieldRisky, 0, 1, nullptr, 0}, {"Hop limit", FieldKind::Choice, 0, 0, 0, HOPS, 3},
    {"Frequency slot", FieldKind::Number, 0, 0, 1000, HOPS + 3, 1}, {"Server", FieldKind::Text, 0, 0, 63, nullptr, 0},
    {"Password", FieldKind::Text, FieldSecret, 0, 31, nullptr, 0}, {"Administrator key 1", FieldKind::Key, 0, 0, 0, nullptr, 0},
    {"Weather every", FieldKind::Number, FieldOthers, 0, 9, nullptr, 0}};
static FieldValue values[7] = {{1, ""}, {3, ""}, {0, ""}, {0, "mqtt.example.org"}, {0, "secret"}, {0, ""}, {0, ""}};
static SectionState open = {};
uint8_t sectionCount() { return 4; }
const Section& section(uint8_t i) { return SECTIONS[i]; }
const Field* field(uint8_t, uint8_t i) { return i < 7 ? &FIELDS[i] : nullptr; }
uint32_t openSection(uint32_t node, uint8_t which) { open = {}; open.node = node; open.section = which; open.ready = true; return did("section opened"); }
void readSection(SectionState& out) { out = open; }
bool readField(uint8_t i, FieldValue& out) { out = values[i]; return open.ready; }
uint32_t changeField(uint8_t s, uint8_t i, const FieldValue& v) {
    printf("CORE field %s=%s%d\n", FIELDS[i].label, v.text, (int)v.number);
    values[i] = v;
    strcpy(open.done, "Saved");
    return ++state.appliedCommand;
}
uint32_t setBluetooth(bool on) { settings.bluetooth = on; return did("bluetooth"); }
uint32_t nodeAction(uint32_t, uint32_t node, NodeAction action) {
    printf("CORE node %08x action %d\n", node, (int)action);
    for (auto& n : nodes) if (n.num == node) {
        if (action == NodeAction::Favorite) n.favorite = true;
        if (action == NodeAction::Unfavorite) n.favorite = false;
        if (action == NodeAction::Ignore) n.ignored = true;
        if (action == NodeAction::ToggleMute) n.muted = !n.muted;
    }
    if (action == NodeAction::Remove) nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.num == node; }), nodes.end());
    ++state.nodeGeneration;
    return ++state.appliedCommand;
}
static PowerUse power = {900000, {300000, 41000000, 0, 2100000, 700000, 400000}, 70, 812, 3700, GpsRest::Works, false, true, true, 0};
void readPowerUse(PowerUse& out) { out = power; }
void resetPowerUse() { power = {0, {}, 0, 0, 3700, GpsRest::Works, false, true, true, 0}; }
void restGpsInPocket(bool) {}
void setPocket(bool on, bool phone) {
    static int last = -1;
    const int now = on * 2 + phone;
    if (now != last) printf("CORE pocket=%d phone=%d\n", on, phone);
    last = now;
}
} // namespace Orchid::Core

static void addNode(uint32_t num, const char* tag, const char* name, float snr, int hops, uint32_t age, bool fav, int32_t lat = 0, int32_t lon = 0, int battery = -1) {
    Core::Node n = {};
    n.num = num;
    copyUtf8(n.shortName, sizeof(n.shortName), tag);
    copyUtf8(n.longName, sizeof(n.longName), name);
    n.snr = snr; n.hopsKnown = hops >= 0; n.hopsAway = std::max(0, hops);
    n.lastHeardEpoch = NOW - age; n.favorite = fav; n.keyVerified = fav;
    n.hasPosition = lat; n.latI = lat; n.lonI = lon;
    n.hasBattery = battery >= 0; n.battery = battery;
    Core::nodes.push_back(n);
}

static void setupMesh() {
    auto& s = Core::settings;
    memset(&s, 0, sizeof(s));
    strcpy(s.longName, "Test handheld"); strcpy(s.shortName, "ME");
    s.region = 8; s.preset = 4; s.usePreset = true; s.bluetooth = true; s.utcOffset = 8;
    const char* names[] = {"MediumFast", "Hiking", "Family"};
    for (int i = 0; i < 3; ++i) {
        auto& c = s.channels[i];
        c.enabled = true; c.primary = !i; c.pskLen = i ? 32 : 16; c.psk[0] = i;
        strcpy(c.label, names[i]);
        if (i) strcpy(c.name, names[i]);
    }
    auto& t = Core::state;
    t = {};
    t.nodeNum = SELF; t.radioOk = t.txAllowed = true; t.regionDutyCycle = 100;
    t.channelUtilization = 4.2; t.airtimeTx = 0.3; t.rxGood = 1284; t.rxBad = 31; t.txGood = 96; t.txRelay = 58;
    t.hasPosition = true; t.latI = 100000000; t.lonI = 200000000; t.bluetoothConnected = true;
    addNode(SELF, "ME", "Test handheld", 0, 0, 0, false);
    addNode(0x11223301, "MEI", "Mei", 6.2, 0, 120, true, 100090000, 200090000, 81);
    addNode(0x11223302, "RIVR", "River cabin", -3, 0, 300, false, 99800000, 199880000, 64);
    addNode(0x11223303, "HILL", "Hilltop relay station", 5.5, 0, 360, false, 100300000, 200180000, 101);
    auto& hill = Core::nodes.back();
    hill.hasEnvironment = true; hill.temperature = 21.4f; hill.humidity = 55; hill.pressure = 1013;
    addNode(0x11223304, "CAMP", "Camp 2", -9, 1, 840, false, 99900000, 200400000);
    addNode(0x11223305, "屋頂", "家裡屋頂", -4, 2, 2160, false);
    addNode(0x11223306, "🐻", "Bear 🐻 mobile", 1, 3, 7200, false);
}

// ---------------------------------------------------------------- the pretend device
class Desk : public Platform {
public:
    std::deque<Key> keys;
    M5Canvas* canvas = nullptr;
    uint32_t ids = 0x7000;
    uint32_t millis() override { return clockMs; }
    bool nextKey(Key& key) override { if (keys.empty()) return false; key = keys.front(); keys.pop_front(); return true; }
    void wait(uint32_t ms, bool dark) override { clockMs += dark ? std::min(ms, 100u) : ms; }
    void backlight(uint8_t percent) override { printf("DEVICE backlight=%u\n", percent); }
    void show(M5Canvas& c) override { canvas = &c; }
    void play(Sound sound, uint8_t volume) override { printf("DEVICE sound=%d volume=%u\n", (int)sound, volume); }
    uint8_t battery(bool& usb) override { usb = false; return 72; }
    void savePrefs(const Prefs&) override { printf("DEVICE prefs saved\n"); }
    uint32_t newId() override { return ++ids; }
    uint32_t random() override { return ids * 2654435761u; }
    uint32_t freeMemory() override { return 41 * 1024; }
    std::string folder;
    const char* card() override { return folder.empty() ? nullptr : folder.c_str(); }
};

static void shot(M5Canvas& g, const std::string& path) {
    std::ofstream f(path, std::ios::binary);
    f << "P6\n240 135\n255\n";
    for (int y = 0; y < HEIGHT; ++y)
        for (int x = 0; x < WIDTH; ++x) {
            const auto c = g.readPixelRGB(x, y);
            f.put(c.R8()).put(c.G8()).put(c.B8());
        }
}

static uint32_t number(const std::string& s) { return s == "all" ? EVERYONE : s == "me" ? SELF : strtoul(s.c_str(), nullptr, 16); }

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setupMesh();
    if (argc > 2 && !strcmp(argv[2], "new")) Core::settings.region = 0;
    Desk desk;
    M5Canvas canvas;
    canvas.setColorDepth(lgfx::palette_4bit);
    if (!canvas.createSprite(WIDTH, HEIGHT)) return 1;
    ChatStore chats;
    if (!chats.open(argc > 1 ? argv[1] : "/tmp/lcd-sim-chats", 1000)) return 1;
    Prefs prefs;
    Ui ui(desk, canvas, chats, prefs);
    ui.setup();
    ui.step();

    static const std::pair<const char*, KeyCode> NAMES[] = {
        {"enter", KeyCode::Enter}, {"esc", KeyCode::Esc}, {"tab", KeyCode::Tab}, {"up", KeyCode::Up}, {"down", KeyCode::Down},
        {"left", KeyCode::Left}, {"right", KeyCode::Right}, {"back", KeyCode::Backspace}, {"del", KeyCode::Delete}, {"button", KeyCode::Button}};
    auto run = [&](uint32_t ms) { const uint32_t end = clockMs + ms; do ui.step(); while (clockMs < end); };
    std::string line;
    static uint32_t packetId = 0x100;
    while (std::getline(std::cin, line)) {
        std::istringstream in(line);
        std::string command, a;
        in >> command;
        if (command.empty() || command[0] == '#') continue;
        if (command == "key" || command == "fn") {
            in >> a;
            Key key;
            for (const auto& n : NAMES) if (a == n.first) key.code = n.second;
            if (key.code == KeyCode::None) { key.code = KeyCode::Char; key.ch = a == "space" ? ' ' : a[0]; }
            key.fn = command == "fn";
            desk.keys.push_back(key);
            run(120);
        } else if (command == "type") {
            std::getline(in >> std::ws, a);
            for (char c : a) desk.keys.push_back({KeyCode::Char, c, false});
            run(120);
        } else if (command == "wait") {
            uint32_t ms;
            in >> ms;
            run(ms);
        } else if (command == "logo") { // the startup picture, which the device draws before the interface runs
            in >> a;
            M5Canvas screen;
            screen.setColorDepth(16);
            screen.createSprite(WIDTH, HEIGHT);
            drawLogo(screen);
            shot(screen, a);
        } else if (command == "shot") {
            in >> a;
            shot(canvas, a);
        } else if (command == "text" || command == "react") {
            std::string from, to;
            int channel;
            in >> from >> to >> channel;
            std::getline(in >> std::ws, a);
            Core::Event e = {};
            e.type = Core::EventType::Text;
            e.id = ++packetId;
            e.from = number(from); e.to = number(to); e.channel = channel; e.snr = 6;
            if (command == "react") { e.emoji = true; e.replyTo = packetId - 1; }
            copyUtf8(e.text, sizeof(e.text), a.c_str());
            for (const auto& n : Core::nodes) if (n.num == (e.from == SELF ? e.to : e.from)) { strcpy(e.peerShort, n.shortName); strcpy(e.peerLong, n.longName); }
            Core::events.push_back(e);
            run(120);
        } else if (command == "ack" || command == "fail") {
            in >> a;
            Core::Event e = {};
            e.type = command == "ack" ? Core::EventType::Delivered : Core::EventType::Failed;
            e.id = Core::lastText;
            e.from = number(a);
            e.noReply = command == "fail";
            strcpy(e.text, "no reply");
            Core::events.push_back(e);
            run(120);
        } else if (command == "pin") {
            in >> a;
            Core::pin = a == "none" ? Core::NO_PIN : std::stoul(a);
            run(400);
        } else if (command == "packets") {
            Core::packets = {{clockMs, 0x11223301, EVERYONE, Core::PacketKind::Received, 1, 6, 0, "MEI"}, {clockMs, SELF, 0x11223301, Core::PacketKind::Sent, 5, 0, 0, "ME"},
                             {clockMs, 0x11223305, EVERYONE, Core::PacketKind::Received, 3, -4, 2, "屋頂"}, {clockMs, 0, 0, Core::PacketKind::Relayed, 0, 0, -1, ""},
                             {clockMs, 0x11223303, EVERYONE, Core::PacketKind::Received, 67, 5, 0, "HILL"}};
            run(200);
        } else if (command == "card") { // a folder that stands for the SD card
            in >> desk.folder;
        } else if (command == "refuse") {
            Core::allowed = false;
        } else if (command == "nogps") {
            Core::state.hasPosition = false;
            run(400);
        } else {
            fprintf(stderr, "unknown command: %s\n", line.c_str());
            return 1;
        }
    }
    printf("DONE chats=%zu\n", chats.chats().size());
}
