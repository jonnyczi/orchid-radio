// Menu, settings, monitor, statistics and help, plus the pickers and editors the others use.
#include "lcd/chinese.h"
#include "bridge/firmware_version.h"
#include "lcd/item_list.h"
#include <algorithm>
#include <cstring>

namespace Orchid::Lcd {

namespace {

bool isLetter(const Key& key, char c) { return key.code == KeyCode::Char && !key.fn && (key.ch | 0x20) == c; }

// ---------------------------------------------------------------- building blocks

class Pick : public Screen {
    static constexpr int ROWS = 6;
    std::string _title;
    std::vector<Option> _options;
    int _current;
    std::function<void(int)> _chosen;
    ListCursor _cursor;

public:
    Pick(Ui& ui, const char* title, std::vector<Option> options, int current, std::function<void(int)> chosen)
        : Screen(ui), _title(title), _options(std::move(options)), _current(current), _chosen(std::move(chosen)) {
        for (size_t i = 0; i < _options.size(); ++i) if (_options[i].value == current) _cursor.selected = i;
        _cursor.clamp(_options.size(), ROWS);
    }

    void draw() override {
        ui.title(_title.c_str());
        for (int i = 0; i < ROWS && _cursor.top + i < (int)_options.size(); ++i) {
            const auto& option = _options[_cursor.top + i];
            const bool sel = _cursor.top + i == _cursor.selected;
            const int y = TOP + 1 + i * ROW;
            if (sel) ui.selectRow(y);
            ui.g.drawCircle(11, y + 8, 5, sel ? Bg : Dim);
            if (option.value == _current) ui.g.fillCircle(11, y + 8, 3, sel ? Bg : Accent);
            ui.text(24, y, option.label.c_str(), sel ? Bg : Ink, WIDTH - 28);
        }
        ui.hints({{"ENTER", "CHOOSE"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        if (_cursor.move(key, _options.size(), ROWS)) return true;
        if (key.code == KeyCode::Char && !key.fn) { // jump to the next option starting with this letter
            for (size_t n = 1; n <= _options.size(); ++n) {
                const size_t i = (_cursor.selected + n) % _options.size();
                if ((_options[i].label[0] | 0x20) != (key.ch | 0x20)) continue;
                _cursor.selected = i;
                _cursor.clamp(_options.size(), ROWS);
                return true;
            }
        }
        if (key.code != KeyCode::Enter || _options.empty()) return false;
        auto chosen = _chosen;
        const int value = _options[_cursor.selected].value;
        ui.back();
        chosen(value);
        return true;
    }
};

class Edit : public Screen {
    std::string _title;
    TextField _field;
    ChineseTyping _chinese;
    bool _latinOnly;
    std::function<void(const char*)> _done;

public:
    Edit(Ui& ui, const char* title, const char* value, size_t maxBytes, std::function<void(const char*)> done, bool latinOnly)
        : Screen(ui), _title(title), _field(maxBytes), _chinese(ui, _field), _latinOnly(latinOnly), _done(std::move(done)) { _field.set(value); }
    bool typing() const override { return true; }

    void draw() override {
        ui.title(_title.c_str());
        const bool chinese = !_latinOnly && _chinese.on();
        if (chinese && _chinese.guide()) { // the keys on top, one line below them
            _chinese.drawGuide(TOP);
            if (_chinese.choosing()) _chinese.drawChoices(TOP + ChineseTyping::GUIDE - ChineseTyping::CHOICES);
            ui.g.drawRoundRect(4, TOP + ChineseTyping::GUIDE + 1, WIDTH - 8, ROW + 3, 4, Accent);
            _chinese.draw(10, TOP + ChineseTyping::GUIDE + 2, WIDTH - 22, 1);
            _chinese.hints("SAVE");
            return;
        }
        ui.g.drawRoundRect(4, TOP + 8, WIDTH - 8, 3 * ROW + 6, 4, Accent);
        _chinese.draw(10, TOP + 11, WIDTH - 22, 3);
        char left[24];
        snprintf(left, sizeof(left), "%u of %u", (unsigned)_field.get().size(), (unsigned)_field.max());
        ui.smallRight(WIDTH - 8, TOP + 70, left, Dim);
        if (chinese && _chinese.choosing()) _chinese.drawChoices(TOP + 84);
        if (chinese) _chinese.hints("SAVE");
        else ui.hints({{"ENTER", "SAVE"}, {"ESC", "CANCEL"}});
    }

    bool key(const Key& key) override {
        if (!_latinOnly && _chinese.key(key)) return true;
        if (key.code == KeyCode::Enter) {
            auto done = _done;
            const std::string text = _field.get();
            ui.back();
            done(text.c_str());
            return true;
        }
        return _field.key(key) || key.code == KeyCode::Tab;
    }
};

class Confirm : public Screen {
    std::string _question, _detail;
    std::function<void()> _yes;

public:
    Confirm(Ui& ui, const char* question, const char* detail, std::function<void()> yes)
        : Screen(ui), _question(question), _detail(detail), _yes(std::move(yes)) {}

    void draw() override {
        ui.g.drawRoundRect(6, 24, WIDTH - 12, 88, 6, Accent);
        ui.text((WIDTH - std::min(WIDTH - 24, ui.textWidth(_question.c_str()))) / 2, 34, _question.c_str(), Ink, WIDTH - 24);
        std::string first = _detail, second; // over two lines when it is long
        while (ui.smallWidth(first.c_str()) > WIDTH - 24 && first.rfind(' ') != std::string::npos) first.resize(first.rfind(' '));
        if (first.size() < _detail.size()) second = _detail.substr(first.size() + 1);
        ui.small((WIDTH - ui.smallWidth(first.c_str())) / 2, second.empty() ? 58 : 53, first.c_str(), Dim);
        ui.small((WIDTH - ui.smallWidth(second.c_str())) / 2, 66, second.c_str(), Dim);
        ui.keyCap(60, 86, "Y", "Yes");
        ui.keyCap(140, 86, "N", "No");
        ui.hints({{"Y", "YES"}, {"ESC", "NO"}});
    }

    bool key(const Key& key) override {
        if (isLetter(key, 'y')) {
            auto yes = _yes;
            ui.back();
            yes();
        } else if (isLetter(key, 'n')) ui.back();
        else return key.code == KeyCode::Tab;
        return true;
    }
};

// ---------------------------------------------------------------- menu

class Menu : public Screen {
    int _at = 0;

    void icon(int which, int x, int y, uint8_t c) {
        auto& g = ui.g;
        // Not drawWideLine: anything smoothed reads through a null palette on a 16-color canvas.
        auto line = [&](int x0, int y0, int x1, int y1) {
            g.drawLine(x + x0, y + y0, x + x1, y + y1, c);
            g.drawLine(x + x0, y + y0 + 1, x + x1, y + y1 + 1, c);
        };
        switch (which) {
        case 0:
            g.drawRoundRect(x + 2, y + 3, 22, 16, 3, c); g.drawRoundRect(x + 3, y + 4, 20, 14, 2, c);
            g.fillTriangle(x + 6, y + 18, x + 13, y + 18, x + 6, y + 24, c);
            break;
        case 1:
            g.fillCircle(x + 5, y + 13, 4, c); g.fillCircle(x + 20, y + 5, 4, c); g.fillCircle(x + 20, y + 21, 4, c);
            line(8, 11, 17, 6); line(8, 15, 17, 20);
            break;
        case 2:
            g.drawCircle(x + 13, y + 13, 11, c); g.drawCircle(x + 13, y + 13, 10, c);
            g.fillTriangle(x + 18, y + 7, x + 10, y + 11, x + 15, y + 16, c); g.fillTriangle(x + 8, y + 19, x + 10, y + 11, x + 15, y + 16, Dim);
            break;
        case 3: line(1, 14, 7, 14); line(7, 14, 11, 4); line(11, 4, 16, 22); line(16, 22, 19, 14); line(19, 14, 25, 14); break;
        case 4: for (int i = 0; i < 4; ++i) { const int h[] = {9, 18, 13, 6}; g.fillRect(x + 3 + i * 6, y + 23 - h[i], 4, h[i], c); } break;
        default:
            for (int i = 0; i < 3; ++i) {
                g.fillRect(x + 2, y + 5 + i * 8, 22, 2, c);
                const int k[] = {8, 17, 10};
                g.fillCircle(x + k[i], y + 6 + i * 8, 3, c); g.fillCircle(x + k[i], y + 6 + i * 8, 1, Bg);
            }
        }
    }

    void go(int which) {
        std::unique_ptr<Screen> next;
        switch (which) {
        case 1: next = nodesScreen(ui, false); break;
        case 2: next = compassScreen(ui); break;
        case 3: next = monitorScreen(ui); break;
        case 4: next = statsScreen(ui); break;
        case 5: next = settingsScreen(ui); break;
        default: break;
        }
        ui.home(chatsScreen(ui));
        if (next) ui.open(std::move(next));
    }

public:
    using Screen::Screen;

    void draw() override {
        ui.title("Menu");
        static const char* const NAMES[] = {"Chats", "Nodes", "Compass", "Monitor", "Stats", "Settings"};
        static const uint8_t COLORS[] = {Accent, Green, Blue, Pink, Violet, Ink};
        for (int i = 0; i < 6; ++i) {
            const int x = 3 + i % 3 * 79, y = TOP + 2 + i / 3 * 52;
            if (i == _at) {
                ui.g.fillRoundRect(x, y, 76, 50, 6, Panel);
                ui.g.drawRoundRect(x, y, 76, 50, 6, Accent);
            }
            icon(i, x + 25, y + 4, COLORS[i]);
            ui.small(x + (76 - ui.smallWidth(NAMES[i])) / 2, y + 34, NAMES[i], Ink);
            if (!i) {
                if (const unsigned n = ui.chats.unread(true, true)) {
                    char count[8];
                    snprintf(count, sizeof(count), "%u", std::min(n, 99u));
                    ui.pill(x + 73, y + 3, count, Red);
                }
            }
        }
        ui.hints({{"ARROWS", "MOVE"}, {"ENTER", "OPEN"}, {"1-6", "JUMP"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        const char c = key.code == KeyCode::Char ? key.ch : 0;
        if (key.code == KeyCode::Left || c == ',') _at = (_at + 5) % 6;
        else if (key.code == KeyCode::Right || c == '/') _at = (_at + 1) % 6;
        else if (key.code == KeyCode::Up || c == ';' || key.code == KeyCode::Down || c == '.') _at = (_at + 3) % 6;
        else if (key.code == KeyCode::Enter) go(_at);
        else if (c >= '1' && c <= '6') go(c - '1');
        else if (key.code == KeyCode::Tab) ui.back();
        else return false;
        return true;
    }
};

// ---------------------------------------------------------------- settings

std::string number(int value, const char* unit) { return std::to_string(value) + unit; }

class Channels : public ItemList {
    const char* name() const override { return "Channels"; }

    void editChannel(int i) {
        std::vector<Option> what = {{"Rename", 0}, {"Share my position", 1}, {"Remove", 2}};
        if (!i) what.pop_back(); // the primary channel is always there
        ui.open(pickScreen(ui, ui.settings.channels[i].label, what, -1, [&ui = ui, i](int chosen) {
            auto& channel = ui.settings.channels[i];
            if (chosen == 0) {
                ui.open(editScreen(ui, "Channel name", channel.name, 11, [&ui, i](const char* text) {
                    // Everyone in a channel needs the same name, and a new name starts a new conversation.
                    copyUtf8(ui.settings.channels[i].name, sizeof(ui.settings.channels[i].name), text);
                    ui.applySettings(Core::ChangedChannels);
                }));
            } else if (chosen == 1) {
                ui.open(pickScreen(ui, "Share my position", {{"Never", 0}, {"About 3 km", 13}, {"About 350 m", 16}, {"Exact", 32}},
                    channel.positionBits, [&ui, i](int bits) {
                        ui.settings.channels[i].positionBits = bits;
                        ui.applySettings(Core::ChangedChannels);
                    }));
            } else {
                ui.open(confirmScreen(ui, "Remove this channel?", "Its key is lost. Messages stay.", [&ui, i] {
                    ui.settings.channels[i] = {};
                    ui.applySettings(Core::ChangedChannels);
                }));
            }
        }));
    }

    void add() {
        for (int i = 1; i < (int)Core::MAX_CHANNELS; ++i) {
            if (ui.settings.channels[i].enabled) continue;
            ui.open(editScreen(ui, "New channel name", "", 11, [&ui = ui, i](const char* text) {
                if (!*text) return;
                auto& c = ui.settings.channels[i];
                c = {};
                c.enabled = true;
                copyUtf8(c.name, sizeof(c.name), text);
                c.pskLen = 32;
                for (int k = 0; k < 32; k += 4) {
                    const uint32_t r = ui.platform.random();
                    memcpy(c.psk + k, &r, 4);
                }
                ui.applySettings(Core::ChangedChannels);
                ui.toast("Added with a new key. Share it from the phone app for now.", 5000);
            }));
            return;
        }
        ui.toast("All 8 channels are in use");
    }

    void build() override {
        _items.clear();
        for (int i = 0; i < (int)Core::MAX_CHANNELS; ++i) {
            const auto& c = ui.settings.channels[i];
            if (!c.enabled) continue;
            _items.push_back({std::string("# ") + c.label, c.pskLen == 32 || (c.pskLen && *c.name) ? "" : c.pskLen ? "public" : "no key", [this, i] { editChannel(i); }});
        }
        _items.push_back({"Add a channel", "", [this] { add(); }});
    }

public:
    using ItemList::ItemList;
};


class Settings : public ItemList {
    const char* name() const override { return "Settings"; }

    void choose(const char* title, std::vector<Option> options, int current, std::function<void(int)> then) {
        ui.open(pickScreen(ui, title, std::move(options), current, std::move(then)));
    }

    void build() override {
        auto& s = ui.settings;
        auto& p = ui.prefs;
        Ui& u = ui;
        _items.clear();
        _items.push_back({"My name", s.longName, [&u] {
            u.open(editScreen(u, "My name", u.settings.longName, sizeof(u.settings.longName) - 1, [&u](const char* text) {
                if (!*text) return;
                copyUtf8(u.settings.longName, sizeof(u.settings.longName), text);
                u.applySettings(Core::ChangedOwner);
            }));
        }});
        _items.push_back({"My short name", s.shortName, [&u] {
            u.open(editScreen(u, "Short name, up to 4 letters", u.settings.shortName, 4, [&u](const char* text) {
                if (!*text) return;
                copyUtf8(u.settings.shortName, sizeof(u.settings.shortName), text);
                u.applySettings(Core::ChangedOwner);
            }));
        }});
        _items.push_back({"Region", s.region ? Core::regionName(s.region) : "not set", [this] {
            choose("Region", regionOptions(), ui.settings.region, [&ui = ui](int v) {
                ui.settings.region = v;
                ui.applySettings(Core::ChangedLora);
            });
        }});
        _items.push_back({"Radio preset", s.usePreset ? Core::presetName(s.preset, false) : "custom", [this] {
            choose("Radio preset", presetOptions(ui.settings.region), ui.settings.preset, [&ui = ui](int v) {
                ui.settings.preset = v;
                ui.settings.usePreset = true;
                ui.applySettings(Core::ChangedLora);
            });
        }});
        int channels = 0;
        for (const auto& c : s.channels) channels += c.enabled;
        _items.push_back({"Channels", std::to_string(channels), [&u] { u.open(std::make_unique<Channels>(u)); }});
        _items.push_back({"Phone app", !s.bluetooth ? "Off" : u.status().bluetoothConnected ? "Connected" : "On", [this] {
            choose("Phone app (Bluetooth)", {{"On", 1}, {"Off", 0}}, ui.settings.bluetooth, [](int v) { Core::setBluetooth(v); });
        }});
        static const char* const SOUNDS[] = {"Off", "Direct only", "All messages"};
        _items.push_back({"Sound", SOUNDS[std::min<int>(p.soundFor, 2)], [this] {
            choose("Sound", {{"Off", 0}, {"Direct messages only", 1}, {"All messages", 2}}, ui.prefs.soundFor, [&ui = ui](int v) {
                ui.prefs.soundFor = v;
                ui.savePrefs();
            });
        }});
        _items.push_back({"Volume", number(p.volume, "%"), [this] {
            choose("Volume", {{"20%", 20}, {"40%", 40}, {"60%", 60}, {"80%", 80}, {"100%", 100}}, ui.prefs.volume, [&ui = ui](int v) {
                ui.prefs.volume = v;
                ui.savePrefs();
                ui.platform.play(Sound::Message, v);
            });
        }});
        _items.push_back({"Brightness", number(p.brightness, "%"), [this] {
            choose("Brightness", {{"10%", 10}, {"30%", 30}, {"60%", 60}, {"80%", 80}, {"100%", 100}}, ui.prefs.brightness, [&ui = ui](int v) {
                ui.prefs.brightness = v;
                ui.savePrefs();
                ui.platform.backlight(v);
            });
        }});
        _items.push_back({"Screen off after", p.screenOffSecs ? p.screenOffSecs < 60 ? number(p.screenOffSecs, " s") : number(p.screenOffSecs / 60, " min") : "never", [this] {
            choose("Screen off after", {{"15 seconds", 15}, {"30 seconds", 30}, {"1 minute", 60}, {"2 minutes", 120}, {"5 minutes", 300}, {"Never", 0}},
                ui.prefs.screenOffSecs, [&ui = ui](int v) {
                    ui.prefs.screenOffSecs = v;
                    ui.savePrefs();
                });
        }});
        _items.push_back({"GPS power saving", p.gpsRests ? "on" : "off", [this] {
            choose("GPS power saving", {{"Off", 0}, {"15 min if screen off", 1}}, ui.prefs.gpsRests, [&ui = ui](int v) {
                ui.prefs.gpsRests = v;
                ui.savePrefs();
            });
        }});
        _items.push_back({"Quick replies", "", [&u] { u.open(quickScreen(u, nullptr)); }});
        char zone[16];
        snprintf(zone, sizeof(zone), "UTC%+d", s.utcOffset);
        _items.push_back({"Time zone", s.utcOffset == INT8_MIN ? "not set" : zone, [this] {
            std::vector<Option> options;
            for (int h = -12; h <= 14; ++h) {
                char label[16];
                snprintf(label, sizeof(label), "UTC%+d", h);
                options.push_back({label, h});
            }
            choose("Time zone", options, ui.settings.utcOffset == INT8_MIN ? 0 : ui.settings.utcOffset, [&ui = ui](int v) {
                ui.settings.utcOffset = v;
                ui.applySettings(Core::ChangedDevice);
            });
        }});
        static const Option ROLES[] = {{"Client", 0}, {"Client, does not relay", 1}, {"Tracker", 5}, {"Client, hidden", 8}};
        const char* role = "other";
        for (const auto& r : ROLES) if (r.value == s.role) role = r.label.c_str();
        _items.push_back({"Role", role, [this] {
            choose("Role", {std::begin(ROLES), std::end(ROLES)}, ui.settings.role, [&ui = ui](int v) {
                ui.settings.role = v;
                ui.applySettings(Core::ChangedDevice);
            });
        }});
        _items.push_back({"More settings", "", [&u] { u.open(moreSettingsScreen(u)); }});
        _items.push_back({"Save settings to card", "", [&u] { u.open(saveSettingsScreen(u)); }});
        _items.push_back({"Load settings from card", "", [&u] { u.open(loadSettingsScreen(u)); }});
        _items.push_back({"Announce myself now", "", [&u] {
            Core::announce();
            u.toast("Sent your name to the mesh");
        }});
    }

public:
    using ItemList::ItemList;
};

// ---------------------------------------------------------------- monitor and statistics

class Monitor : public Screen {
    Core::Packet _packets[12] = {};
    size_t _count = 0;
    bool _paused = false;

public:
    using Screen::Screen;

    void tick() override {
        if (_paused) return;
        Core::Packet now[12];
        const size_t n = Core::readPackets(now, 12);
        if (n == _count && (!n || (now[0].at == _packets[0].at && now[0].from == _packets[0].from))) return;
        memcpy(_packets, now, sizeof(now));
        _count = n;
        ui.redraw();
    }

    void draw() override {
        char busy[24];
        snprintf(busy, sizeof(busy), _paused ? "paused" : "%.0f%% busy", ui.status().channelUtilization);
        ui.title("Monitor", busy);
        if (!_count) ui.empty("Listening...", "Every packet heard shows up here");
        for (size_t i = 0; i < 6 && i < _count; ++i) {
            const auto& p = _packets[i];
            const int y = TOP + 1 + i * ROW;
            const bool in = p.kind == Core::PacketKind::Received;
            const uint8_t c = in ? Green : Accent;
            if (in) ui.g.fillTriangle(4, y + 5, 13, y + 5, 8, y + 12, c);
            else ui.g.fillTriangle(4, y + 12, 13, y + 12, 8, y + 5, c);
            char tag[8];
            if (*p.name) copyUtf8(tag, sizeof(tag), p.name);
            else snprintf(tag, sizeof(tag), "%04x", (unsigned)(p.from & 0xffff));
            if (p.kind == Core::PacketKind::Relayed) ui.text(18, y, "Relayed for others", Dim);
            else {
                ui.badge(18, y + 1, in ? tag : ui.settings.shortName, in ? p.from : ui.status().nodeNum);
                ui.text(57, y, Core::packetName(p.port), Ink);
            }
            char note[24];
            if (in) {
                if (p.hops > 0) snprintf(note, sizeof(note), "%d dB  %dh", p.snr, p.hops);
                else snprintf(note, sizeof(note), "%d dB", p.snr);
                ui.smallRight(WIDTH - 4, y + 3, note, Dim);
            }
        }
        ui.hints({{"P", _paused ? "GO ON" : "PAUSE"}, {"TAB", "MENU"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        if (!isLetter(key, 'p')) return false;
        _paused = !_paused;
        return true;
    }
};

class Stats : public Screen {
    uint32_t _drawnAt = 0;

public:
    using Screen::Screen;
    void tick() override {
        if (ui.platform.millis() - _drawnAt > 1000) ui.redraw();
    }
    void draw() override {
        _drawnAt = ui.platform.millis();
        const auto& s = ui.status();
        ui.title("Stats");
        struct { const char* label; char value[32]; } rows[7] = {{"Received", ""}, {"Damaged", ""}, {"Sent / relayed", ""}, {"Air in use", ""}, {"My air time, 1 h", ""}, {"Up / free memory", ""}, {"This node", ""}};
        snprintf(rows[0].value, 32, "%u", (unsigned)s.rxGood);
        snprintf(rows[1].value, 32, "%u", (unsigned)s.rxBad);
        snprintf(rows[2].value, 32, "%u / %u", (unsigned)s.txGood, (unsigned)s.txRelay);
        snprintf(rows[3].value, 32, "%.1f%%", s.channelUtilization);
        snprintf(rows[4].value, 32, "%.1f%% of %u%%", s.airtimeTx, s.regionDutyCycle);
        char up[12];
        Ui::ageText(_drawnAt / 1000, up, sizeof(up));
        snprintf(rows[5].value, 32, "%s / %u KB", up, (unsigned)(ui.platform.freeMemory() / 1024));
        snprintf(rows[6].value, 32, "!%08x", (unsigned)s.nodeNum);
        for (int i = 0; i < 7; ++i) {
            const int y = TOP + 4 + i * 14;
            ui.small(6, y, rows[i].label, Dim);
            ui.smallRight(WIDTH - 6, y, rows[i].value, Ink);
        }
        char version[64];
        snprintf(version, sizeof(version), "ORCHID %s, MESHTASTIC %s", ORCHID_VERSION, Core::coreVersion());
        ui.hints({{"ESC", ""}, {"", version}});
    }
    bool key(const Key&) override { return false; }
};

class Help : public Screen {
public:
    using Screen::Screen;
    void draw() override {
        ui.title("Keys");
        static const Hint LEFT[] = {{"TAB", "Menu"}, {"ESC", "Back"}, {"/", "Find a node"}, {"N", "New message"}, {"TOP", "Screen off"}};
        static const Hint RIGHT[] = {{"F", "Favorite"}, {"M", "Mute"}, {"T", "Route"}, {"P", "Ask position"}, {"DEL", "Remove"}};
        for (int i = 0; i < 5; ++i) {
            ui.keyCap(6, TOP + 5 + i * 16, LEFT[i].key, LEFT[i].label);
            ui.keyCap(126, TOP + 5 + i * 16, RIGHT[i].key, RIGHT[i].label);
        }
        ui.small(6, 106, "In chats, Fn+Space types Zhuyin.", Dim);
        ui.hints({{"ESC", "BACK"}});
    }
    bool key(const Key&) override { return false; }
};

} // namespace

std::vector<Option> regionOptions() {
    std::vector<Option> options;
    for (const auto& r : Core::regions()) options.push_back({r.name, r.code});
    return options;
}

std::vector<Option> presetOptions(uint8_t region) {
    std::vector<Option> options;
    for (int i = 0; i < 16; ++i) {
        const char* n = Core::presetName(i, false);
        if (Core::presetAllowed(region, i) && n && strcmp(n, "Invalid")) options.push_back({n, i});
    }
    return options;
}

std::unique_ptr<Screen> menuScreen(Ui& ui) { return std::make_unique<Menu>(ui); }
std::unique_ptr<Screen> settingsScreen(Ui& ui) { return std::make_unique<Settings>(ui); }
std::unique_ptr<Screen> monitorScreen(Ui& ui) { return std::make_unique<Monitor>(ui); }
std::unique_ptr<Screen> statsScreen(Ui& ui) { return std::make_unique<Stats>(ui); }
std::unique_ptr<Screen> helpScreen(Ui& ui) { return std::make_unique<Help>(ui); }

std::unique_ptr<Screen> regionScreen(Ui& ui) {
    return pickScreen(ui, "Where are you? (radio region)", regionOptions(), 0, [&ui](int region) {
        ui.settings.region = region;
        ui.applySettings(Core::ChangedLora);
    });
}

std::unique_ptr<Screen> pickScreen(Ui& ui, const char* title, std::vector<Option> options, int current, std::function<void(int)> chosen) {
    return std::make_unique<Pick>(ui, title, std::move(options), current, std::move(chosen));
}
std::unique_ptr<Screen> editScreen(Ui& ui, const char* title, const char* value, size_t maxBytes, std::function<void(const char*)> done, bool latinOnly) {
    return std::make_unique<Edit>(ui, title, value, maxBytes, std::move(done), latinOnly);
}
std::unique_ptr<Screen> confirmScreen(Ui& ui, const char* question, const char* detail, std::function<void()> yes) {
    return std::make_unique<Confirm>(ui, question, detail, std::move(yes));
}

} // namespace Orchid::Lcd
