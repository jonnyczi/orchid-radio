// Settings of another node, and settings files on the SD card.
#include "bridge/base64.h"
#include "bridge/settings_files.h"
#include "lcd/item_list.h"
#include <cstring>

namespace Orchid::Lcd {

namespace {

const std::vector<Option>& roles() {
    static const std::vector<Option> list = {{"Client", 0}, {"Client, does not relay", 1}, {"Client, hidden", 8}, {"Client base", 12}, {"Router", 2}, {"Router, late", 11}, {"Tracker", 5}, {"Sensor", 6}};
    return list;
}

const char* labelOf(const std::vector<Option>& options, int value) {
    for (const auto& o : options) if (o.value == value) return o.label.c_str();
    return "other";
}

std::unique_ptr<Screen> sectionsScreen(Ui& ui, uint32_t node); // 0 = this one

// ---------------------------------------------------------------- another node

class RemoteList : public ItemList {
protected:
    Core::Remote _now = {};
    std::string _node;

    const char* name() const override { return _node.c_str(); }

    // What the last request did, in the title bar.
    const char* news() const { return _now.busy ? "asking..." : *_now.error ? "failed" : *_now.done ? "saved" : ""; }

    void change(Core::RemoteSet what, uint8_t index, std::function<void(Core::Remote&)> edit) {
        Core::Remote wanted = _now;
        edit(wanted);
        if (_now.busy || !Core::changeRemote(wanted, what, index)) ui.toast("Still busy, please wait");
    }
    void risky(Core::RemoteSet what, uint8_t index, std::function<void(Core::Remote&)> edit) {
        ui.open(confirmScreen(ui, "Change it anyway?", "You may lose contact with that node.", [this, what, index, edit] { change(what, index, edit); }));
    }

public:
    RemoteList(Ui& ui, const char* name) : ItemList(ui), _node(name) { Core::readRemote(_now); }

    void tick() override {
        Core::Remote r;
        Core::readRemote(r);
        if (!memcmp(&r, &_now, sizeof(r))) return;
        if (*r.error && r.have && strcmp(r.error, _now.error)) ui.toast(r.error, 4000);
        else if (*r.done && strcmp(r.done, _now.done)) ui.toast(r.done);
        _now = r;
        ui.redraw();
    }
};

class RemoteChannels : public RemoteList {
    void copyMine(int i) {
        std::vector<Option> mine;
        for (int k = 0; k < (int)Core::MAX_CHANNELS; ++k) if (ui.settings.channels[k].enabled) mine.push_back({ui.settings.channels[k].label, k});
        ui.open(pickScreen(ui, "Copy which of mine?", mine, -1, [this, i](int k) {
            const auto edit = [this, i, k](Core::Remote& r) {
                const uint8_t bits = r.channels[i].positionBits; // what it shares stays its own choice
                r.channels[i] = ui.settings.channels[k];
                r.channels[i].primary = !i;
                r.channels[i].positionBits = bits;
            };
            if (i) ui.open(confirmScreen(ui, "Send this channel?", "That node gets its name and key.", [this, i, edit] { change(Core::RemoteSet::Channel, i, edit); }));
            else risky(Core::RemoteSet::Channel, 0, edit);
        }));
    }

    void edit(int i) {
        std::vector<Option> what = {{"Copy one of mine here", 0}};
        if (_now.channels[i].enabled) {
            what.push_back({"Rename", 1});
            if (i) what.push_back({"Turn off", 2});
        }
        ui.open(pickScreen(ui, "Its channel", what, -1, [this, i](int chosen) {
            if (!chosen) copyMine(i);
            else if (chosen == 1) ui.open(editScreen(ui, "Channel name", _now.channels[i].name, 11, [this, i](const char* text) {
                const std::string name = text;
                risky(Core::RemoteSet::Channel, i, [i, name](Core::Remote& r) { copyUtf8(r.channels[i].name, sizeof(r.channels[i].name), name.c_str()); });
            }));
            else risky(Core::RemoteSet::Channel, i, [i](Core::Remote& r) { r.channels[i].enabled = false; });
        }));
    }

    void build() override {
        _items.clear();
        for (int i = 0; i < (int)Core::MAX_CHANNELS; ++i) {
            const bool known = _now.channelsHave & (1 << i);
            const auto& c = _now.channels[i];
            _items.push_back({std::to_string(i + 1) + (known && c.enabled ? std::string("  # ") + c.label : ""), !known ? "..." : c.enabled ? "" : "off", [this, i, known] {
                if (known) edit(i);
                else ui.toast("Not read yet");
            }});
        }
    }

public:
    using RemoteList::RemoteList;
};

class Manage : public RemoteList {
    using S = Core::RemoteSet;
    uint32_t _num;

    bool refused() const { return !_now.busy && !_now.have && *_now.error; }

    void build() override {
        _items.clear();
        const auto& r = _now;
        const bool owner = r.have & Core::HaveOwner, device = r.have & Core::HaveDevice, lora = r.have & Core::HaveLora;
        const char* const unknown = r.busy ? "..." : "?";
        const auto add = [this](const char* label, std::string value, bool known, std::function<void()> open) {
            _items.push_back({label, std::move(value), [this, known, open] {
                if (known && !_now.busy) open();
                else ui.toast(_now.busy ? "Still asking, please wait" : "Not read yet");
            }});
        };
        add("Name", owner ? r.longName : unknown, owner, [this] {
            ui.open(editScreen(ui, "Its name", _now.longName, sizeof(_now.longName) - 1, [this](const char* text) {
                const std::string name = text;
                if (*text) change(S::Name, 0, [name](Core::Remote& r) { copyUtf8(r.longName, sizeof(r.longName), name.c_str()); });
            }));
        });
        add("Short name", owner ? r.shortName : unknown, owner, [this] {
            ui.open(editScreen(ui, "Short name, up to 4 letters", _now.shortName, 4, [this](const char* text) {
                const std::string name = text;
                if (*text) change(S::Name, 0, [name](Core::Remote& r) { copyUtf8(r.shortName, sizeof(r.shortName), name.c_str()); });
            }));
        });
        add("Role", device ? labelOf(roles(), r.role) : unknown, device, [this] {
            ui.open(pickScreen(ui, "Role", roles(), _now.role, [this](int v) { change(S::Role, 0, [v](Core::Remote& r) { r.role = v; }); }));
        });
        add("Region", lora ? Core::regionName(r.region) : unknown, lora, [this] {
            ui.open(pickScreen(ui, "Region", regionOptions(), _now.region, [this](int v) { risky(S::Region, 0, [v](Core::Remote& r) { r.region = v; }); }));
        });
        add("Radio preset", lora ? r.usePreset ? Core::presetName(r.preset, false) : "custom" : unknown, lora, [this] {
            ui.open(pickScreen(ui, "Radio preset", presetOptions(_now.region), _now.preset, [this](int v) { risky(S::Preset, 0, [v](Core::Remote& r) { r.preset = v; }); }));
        });
        add("Hop limit", lora ? std::to_string(r.hopLimit) : unknown, lora, [this] {
            std::vector<Option> hops;
            for (int i = 1; i <= 7; ++i) hops.push_back({std::to_string(i), i});
            ui.open(pickScreen(ui, "Hop limit", hops, _now.hopLimit, [this](int v) { change(S::HopLimit, 0, [v](Core::Remote& r) { r.hopLimit = v; }); }));
        });
        add("Transmit power", !lora ? unknown : r.txPower ? std::to_string(r.txPower) + " dBm" : "maximum", lora, [this] {
            std::vector<Option> powers = {{"Maximum allowed", 0}};
            for (const int p : {5, 10, 14, 17, 20, 22, 27}) powers.push_back({std::to_string(p) + " dBm", p});
            ui.open(pickScreen(ui, "Transmit power", powers, _now.txPower, [this](int v) { risky(S::TxPower, 0, [v](Core::Remote& r) { r.txPower = v; }); }));
        });
        add("Channels", "", r.have, [this] {
            Core::readRemoteChannels();
            ui.open(std::make_unique<RemoteChannels>(ui, _node.c_str()));
        });
        add("More settings", "", r.have, [this] { ui.open(sectionsScreen(ui, _num)); });
        add("Firmware", r.have & Core::HaveMetadata ? r.firmware : unknown, true, [] {});
        add("Restart it", "", r.have, [this] {
            ui.open(confirmScreen(ui, "Restart that node?", "It is back in about a minute.", [this] { change(S::Reboot, 0, [](Core::Remote&) {}); }));
        });
    }

public:
    Manage(Ui& ui, uint32_t num, const char* name) : RemoteList(ui, name), _num(num) {
        _now = {};
        _now.busy = true;
        Core::openRemote(num);
    }
    ~Manage() override { Core::openRemote(0); }

    void tick() override {
        Core::Remote r;
        Core::readRemote(r);
        if (r.node == _num) RemoteList::tick(); // else the request is still on its way
    }

    void draw() override {
        if (!refused()) {
            ItemList::draw();
            const char* text = news();
            if (*text) ui.hints({{"ENTER", "CHANGE"}, {"R", "READ"}, {"ESC", "BACK"}, {"", text}});
            else ui.hints({{"ENTER", "CHANGE"}, {"R", "READ AGAIN"}, {"ESC", "BACK"}});
            return;
        }
        ui.title(name());
        const bool denied = strstr(_now.error, "admin");
        ui.text(4, TOP + 2, denied ? "It does not accept you yet" : _now.error, Red, WIDTH - 8);
        if (denied) {
            ui.small(4, TOP + 24, "Its owner adds your key in the app:", Dim);
            ui.small(4, TOP + 37, "Security, Admin key. Your key is:", Dim);
            const std::string key = toBase64(ui.status().publicKey, 32);
            ui.text(4, TOP + 54, key.substr(0, 22).c_str(), Ink);
            ui.text(4, TOP + 71, key.substr(22).c_str(), Ink);
        }
        ui.hints({{"R", "TRY AGAIN"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        if (key.code == KeyCode::Char && !key.fn && (key.ch | 0x20) == 'r') {
            if (!_now.busy) Core::openRemote(_num);
            return true;
        }
        return !refused() && ItemList::key(key);
    }
};

// ---------------------------------------------------------------- detailed settings, of this node or another

class Details : public ItemList {
    uint32_t _node;
    uint8_t _section;
    Core::SectionState _now = {};
    std::vector<uint8_t> _fields;

    const char* name() const override { return Core::section(_section).label; }

    std::string display(const Core::Field& f, const Core::FieldValue& v) const {
        if (f.kind == Core::FieldKind::Toggle) return v.number ? "on" : "off";
        if (f.kind == Core::FieldKind::Text || f.kind == Core::FieldKind::Key) return !*v.text ? "none" : f.flags & Core::FieldSecret ? "***" : v.text;
        for (int i = 0; i < f.optionCount; ++i) if (f.options[i].value == v.number) return f.options[i].label;
        return std::to_string(v.number);
    }

    void set(uint8_t index, const Core::FieldValue& value) {
        const auto send = [&ui = ui, section = _section, index, value, this] {
            *_now.done = *_now.error = 0; // the same outcome again is news too
            if (!Core::changeField(section, index, value)) ui.toast("Still busy, please wait");
        };
        if (Core::field(_section, index)->flags & Core::FieldRisky)
            ui.open(confirmScreen(ui, "Change it anyway?", _node ? "You may lose contact with that node." : "Others may not hear you any more.", send));
        else send();
    }

    void edit(uint8_t index) {
        if (_now.busy) { ui.toast("Still asking, please wait"); return; }
        const Core::Field& f = *Core::field(_section, index);
        Core::FieldValue value;
        if (!Core::readField(index, value)) return;
        if (f.kind == Core::FieldKind::Toggle) {
            value.number = !value.number;
            set(index, value);
        } else if (f.kind == Core::FieldKind::Choice) {
            std::vector<Option> options;
            for (int i = 0; i < f.optionCount; ++i) options.push_back({f.options[i].label, f.options[i].value});
            ui.open(pickScreen(ui, f.label, options, value.number, [this, index](int v) {
                Core::FieldValue chosen = {};
                chosen.number = v;
                set(index, chosen);
            }));
        } else {
            const bool number = f.kind == Core::FieldKind::Number;
            const std::string old = number ? std::to_string(value.number) : value.text;
            ui.open(editScreen(ui, f.label, old.c_str(), number ? 7 : f.kind == Core::FieldKind::Key ? 44 : f.max, [this, index, number](const char* text) {
                Core::FieldValue typed = {};
                if (number) {
                    char* end;
                    typed.number = strtol(text, &end, 10);
                    if (end == text || *end) { ui.toast("Please type a number"); return; }
                } else copyUtf8(typed.text, sizeof(typed.text), text);
                set(index, typed);
            }, true));
        }
    }

    void build() override {
        _items.clear();
        _fields.clear();
        Core::FieldValue value;
        for (int i = 0; const Core::Field* f = Core::field(_section, i); ++i) {
            if ((f->flags & Core::FieldOthers) && !_node) continue;
            const bool known = _now.ready && Core::readField(i, value);
            _items.push_back({f->label, known ? display(*f, value) : _now.busy ? "..." : "?", [this, i, known] { if (known) edit(i); }});
        }
    }

public:
    Details(Ui& ui, uint32_t node, uint8_t section) : ItemList(ui), _node(node), _section(section) { Core::openSection(node, section); }

    void tick() override {
        Core::SectionState s;
        Core::readSection(s);
        if (s.node != _node || s.section != _section || !memcmp(&s, &_now, sizeof(s))) return;
        if (*s.error && strcmp(s.error, _now.error)) ui.toast(s.error, 4000);
        else if (*s.done && strcmp(s.done, _now.done)) ui.toast(s.done, 1500);
        _now = s;
        ui.redraw();
    }
};

class Sections : public ItemList {
    uint32_t _node;
    const char* name() const override { return "More settings"; }
    void build() override {
        _items.clear();
        for (int i = 0; i < Core::sectionCount(); ++i) {
            const auto& s = Core::section(i);
            if (_node || !s.othersOnly) _items.push_back({s.label, "", [this, i] { ui.open(std::make_unique<Details>(ui, _node, i)); }});
        }
    }

public:
    Sections(Ui& ui, uint32_t node) : ItemList(ui), _node(node) {}
};

std::unique_ptr<Screen> sectionsScreen(Ui& ui, uint32_t node) { return std::make_unique<Sections>(ui, node); }

// ---------------------------------------------------------------- settings files

struct Locked {
    ChatStore::FileLock* lock;
    explicit Locked(Ui& ui) : lock(ui.platform.fileLock()) { if (lock) lock->lock(); }
    ~Locked() { if (lock) lock->unlock(); }
};

std::string fileName(const std::string& path) { return path.substr(path.rfind('/') + 1); }

class Saving : public Screen {
    uint32_t _since;

public:
    Saving(Ui& ui, bool withIdentity) : Screen(ui), _since(ui.platform.millis()) { Core::requestProfile(withIdentity); }

    void draw() override {
        ui.title("Save settings");
        ui.empty("Saving...");
        ui.hints({});
    }
    bool key(const Key&) override { return true; }

    void tick() override {
        std::string data, path;
        const bool ready = Core::takeProfile(data);
        if (!ready && ui.platform.millis() - _since < 5000) return;
        if (!data.empty() && ui.platform.card()) {
            char date[16] = "";
            if (const time_t now = ui.now()) {
                const time_t local = now + (ui.settings.utcOffset == INT8_MIN ? 0 : ui.settings.utcOffset * 3600);
                strftime(date, sizeof(date), "-%Y%m%d", gmtime(&local));
            }
            Locked lock(ui);
            path = SettingsFiles::add(ui.platform.card(), std::string(ui.settings.shortName) + date, data);
        }
        ui.back();
        ui.toast(path.empty() ? "Could not write to the SD card" : ("Saved as " + fileName(path)).c_str(), 5000);
    }
};

class Files : public ItemList {
    std::vector<std::string> _paths;

    const char* name() const override { return "Load settings"; }

    void chosen(const std::string& path) {
        auto data = std::make_shared<std::string>();
        {
            Locked lock(ui);
            *data = SettingsFiles::read(path);
        }
        Core::ProfileInfo info;
        if (!Core::describeProfile(*data, info)) {
            ui.toast("This is not a Meshtastic settings file", 4000);
            return;
        }
        const auto load = [&ui = ui, data](Core::LoadPart part) {
            if (Core::applyProfile(*data, part)) ui.toast("Loading, then it restarts", 15000);
            else ui.toast("Busy, please try again");
        };
        char detail[64];
        snprintf(detail, sizeof(detail), "%s, %u channel%s. Replaces your settings.", info.region ? Core::regionName(info.region) : "No region", info.channels, info.channels == 1 ? "" : "s");
        const std::string question = std::string("Load ") + (*info.longName ? info.longName : "this file") + "?";
        const std::string text = detail;
        std::vector<Option> parts = {{"Settings and channels", 0}, {"Channels only", (int)Core::LoadPart::Channels}};
        if (info.hasIdentity) parts.push_back({"All, and its identity", (int)Core::LoadPart::Identity});
        ui.open(pickScreen(ui, "Load what?", parts, 0, [&ui = ui, question, text, load](int part) {
            const char* warning = part == (int)Core::LoadPart::Identity ? "Never use one identity on two devices." : part ? "Replaces all your channels." : text.c_str();
            ui.open(confirmScreen(ui, question.c_str(), warning, [load, part] { load((Core::LoadPart)part); }));
        }));
    }

    void build() override {
        _items.clear();
        for (const auto& path : _paths) _items.push_back({fileName(path), "", [this, path] { chosen(path); }});
    }

public:
    explicit Files(Ui& ui) : ItemList(ui) {
        if (!ui.platform.card()) return;
        Locked lock(ui);
        _paths = SettingsFiles::list(ui.platform.card());
    }
    void draw() override {
        ItemList::draw();
        if (!_items.empty()) return;
        if (ui.platform.card()) ui.empty("No settings files", "Put .cfg files on the SD card");
        else ui.empty("No SD card");
    }
};

} // namespace

std::unique_ptr<Screen> manageScreen(Ui& ui, uint32_t node, const char* name) { return std::make_unique<Manage>(ui, node, name); }

std::unique_ptr<Screen> moreSettingsScreen(Ui& ui) { return sectionsScreen(ui, 0); }

std::unique_ptr<Screen> saveSettingsScreen(Ui& ui) {
    return pickScreen(ui, "Save what?", {{"Settings and channels", 0}, {"Also my private key", 1}}, 0, [&ui](int identity) {
        if (!ui.platform.card()) ui.toast("This needs an SD card");
        else if (!identity) ui.open(std::make_unique<Saving>(ui, false));
        else ui.open(confirmScreen(ui, "Include the key?", "Whoever has the file can pose as you.", [&ui] { ui.open(std::make_unique<Saving>(ui, true)); }));
    });
}
std::unique_ptr<Screen> loadSettingsScreen(Ui& ui) { return std::make_unique<Files>(ui); }

} // namespace Orchid::Lcd
