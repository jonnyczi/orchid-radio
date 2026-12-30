// People and other nodes: the list, one node, and the compass that stands in for a map.
//
// Only the nodes on the screen are copied from the official firmware, so moving through the list
// means asking for another few.
#include "lcd/ui.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Orchid::Lcd {

namespace {

bool isLetter(const Key& key, char c) { return key.code == KeyCode::Char && !key.fn && (key.ch | 0x20) == c; }

int signalLevel(const Core::Node& n) {
    if (!n.lastHeardEpoch || n.snr == 0) return 0;
    return n.snr > 5 ? 4 : n.snr > -5 ? 3 : n.snr > -12 ? 2 : 1;
}

const char* longName(const Core::Node& n, char (&buffer)[40]) {
    if (*n.longName) return n.longName;
    snprintf(buffer, sizeof(buffer), "!%08x", (unsigned)n.num);
    return buffer;
}

const char* shortName(const Core::Node& n, char (&buffer)[8]) {
    if (*n.shortName) return n.shortName;
    snprintf(buffer, sizeof(buffer), "%04x", (unsigned)(n.num & 0xffff));
    return buffer;
}

// Flat-earth offsets in meters: plenty for the distances a radio reaches.
void offset(const Core::Status& me, const Core::Node& n, float& east, float& north) {
    const float perDegree = 111320.0f;
    north = (n.latI - me.latI) * 1e-7f * perDegree;
    east = (float)((int64_t)n.lonI - me.lonI) * 1e-7f * perDegree * cosf(me.latI * 1e-7f * (float)M_PI / 180);
}

void distanceText(float meters, char* out, size_t size) {
    if (meters < 1000) snprintf(out, size, "%d m", (int)meters);
    else snprintf(out, size, meters < 100000 ? "%.1f km" : "%.0f km", meters / 1000);
}

constexpr const char* SORTS[] = {"recent", "name", "signal", "nearest"};

class Nodes : public Screen {
    static constexpr int ROWS = 6;
    bool _pick;
    bool _finding = false;
    TextField _find{18};
    ListCursor _cursor;
    std::vector<Core::Node> _rows;
    uint32_t _query = 0, _generation = 0, _askedAt = 0;
    int _askedTop = -1;
    int _total = 0;
    int _loadedTop = 0;
    bool _loaded = false;

    void ask() {
        Core::NodeQuery q;
        q.sort = (Core::NodeSort)(ui.prefs.nodeSort % 4);
        q.selfFirst = !_pick; // nobody writes to themselves
        q.favoritesFirst = true;
        q.first = _cursor.top;
        copyUtf8(q.find, sizeof(q.find), _find.get().c_str());
        _query = Core::queryNodes(q);
        _askedTop = _cursor.top;
        _askedAt = ui.platform.millis();
    }

    void load() {
        Core::Status s;
        Core::readStatus(s);
        if (s.nodeQuery != _query || (_loaded && s.nodeGeneration == _generation && _loadedTop == _askedTop)) return;
        Core::readNodes(_rows);
        _generation = s.nodeGeneration;
        _total = s.nodeTotal;
        _loadedTop = _askedTop;
        _loaded = true;
        const int top = _cursor.top;
        _cursor.clamp(_total, ROWS);
        if (_cursor.top != top) ask();
        ui.redraw();
    }

    const Core::Node* selected() const {
        const int i = _cursor.selected - _loadedTop;
        return _loaded && i >= 0 && i < (int)_rows.size() ? &_rows[i] : nullptr;
    }

public:
    Nodes(Ui& ui, bool pick) : Screen(ui), _pick(pick) {}
    bool typing() const override { return _finding; }
    void shown() override { ask(); }
    void tick() override { load(); }

    void draw() override {
        char count[40];
        if (_finding || !_find.get().empty()) snprintf(count, sizeof(count), "Find: %s%s", _find.get().c_str(), _finding ? "_" : "");
        else snprintf(count, sizeof(count), "%s", _loaded ? std::to_string(_total).c_str() : "");
        ui.title(_pick ? "Write to" : "Nodes", count);
        if (_loaded && !_total) ui.empty(_find.get().empty() ? "No nodes heard yet" : "Nothing found", _find.get().empty() ? "They appear as they transmit" : "");
        for (int i = 0; i < ROWS; ++i) {
            const int at = _cursor.top + i, from = at - _loadedTop;
            if (!_loaded || from < 0 || from >= (int)_rows.size() || at >= _total) continue;
            const Core::Node& n = _rows[from];
            const bool sel = at == _cursor.selected;
            const int y = TOP + 1 + i * ROW;
            if (sel) ui.selectRow(y);
            char buffer[40], tag[8], age[12] = "", hops[12] = "";
            ui.badge(4, y + 1, shortName(n, tag), n.num);
            const bool self = n.num == ui.status().nodeNum;
            if (self) snprintf(age, sizeof(age), "%u%%", ui.battery());
            else if (n.lastHeardEpoch && ui.now() > n.lastHeardEpoch) Ui::ageText(ui.now() - n.lastHeardEpoch, age, sizeof(age));
            ui.smallRight(WIDTH - 4, y + 3, age, sel ? Bg : Dim);
            if (self) snprintf(hops, sizeof(hops), "you");
            else if (n.hopsKnown) {
                if (n.hopsAway) snprintf(hops, sizeof(hops), "%u hop%s", n.hopsAway, n.hopsAway > 1 ? "s" : "");
                else snprintf(hops, sizeof(hops), "direct");
            }
            ui.smallRight(WIDTH - 32, y + 3, hops, sel ? Bg : Blue);
            int right = WIDTH - 74;
            if (!self && n.hopsKnown && !n.hopsAway) ui.bars(right - 11, y + 3, signalLevel(n), sel ? Bubble : Green, sel ? Dim : Line);
            right -= 15;
            int x = 42;
            if (n.favorite) x = ui.text(x, y, "⭐", Accent);
            ui.text(x, y, longName(n, buffer), sel ? Bg : n.ignored ? Line : Ink, right - x);
        }
        if (_finding) ui.hints({{"ENTER", "DONE"}, {"ESC", "CLEAR"}});
        else if (_pick) ui.hints({{"ENTER", "WRITE"}, {"/", "FIND"}, {"ESC", "BACK"}});
        else ui.hints({{"ENTER", "OPEN"}, {"F", "FAV"}, {"S", "SORT"}, {"/", "FIND"}, {"TAB", "MENU"}});
    }

    bool key(const Key& key) override {
        if (_finding) {
            if (key.code == KeyCode::Enter) { _finding = false; return true; }
            if (key.code == KeyCode::Esc) { _finding = false; _find.set(""); }
            else if (key.code == KeyCode::Up || key.code == KeyCode::Down) { _finding = false; return this->key(key); }
            else if (!_find.key(key)) return false;
            _cursor = {};
            ask();
            return true;
        }
        const int top = _cursor.top;
        if (_cursor.move(key, _total, ROWS)) {
            if (_cursor.top != top) ask();
            return true;
        }
        if (key.code == KeyCode::Char && key.ch == '/') { _finding = true; return true; }
        if (key.code == KeyCode::Esc && !_find.get().empty()) {
            _find.set("");
            _cursor = {};
            ask();
            return true;
        }
        if (isLetter(key, 'h')) { ui.open(helpScreen(ui)); return true; }
        if (isLetter(key, 's')) {
            ui.prefs.nodeSort = (ui.prefs.nodeSort + 1) % 4;
            ui.savePrefs();
            char text[32];
            snprintf(text, sizeof(text), "Sorted by %s", SORTS[ui.prefs.nodeSort]);
            ui.toast(text, 1200);
            _cursor = {};
            ask();
            return true;
        }
        const Core::Node* n = selected();
        if (!n) return false;
        if (key.code == KeyCode::Enter) {
            if (_pick) {
                if (n->unmessagable) ui.toast("This node does not take messages");
                else ui.openChat(ui.chats.person(n->num, n->longName, n->shortName));
            } else ui.open(nodeScreen(ui, n->num));
            return true;
        }
        if (isLetter(key, 'f') && !_pick && n->num != ui.status().nodeNum) {
            Core::nodeAction(ui.platform.newId(), n->num, n->favorite ? Core::NodeAction::Unfavorite : Core::NodeAction::Favorite);
            return true;
        }
        return false;
    }
};

class NodePage : public Screen {
    uint32_t _num;
    Core::Node _node = {};
    bool _loaded = false, _missing = false;
    uint32_t _query = 0;

    void load() {
        Core::Status s;
        Core::readStatus(s);
        if (s.nodeQuery != _query) return;
        std::vector<Core::Node> rows;
        Core::readNodes(rows);
        _missing = rows.empty();
        if (_missing || (_loaded && !memcmp(&rows[0], &_node, sizeof(_node)))) return;
        _node = rows[0];
        _loaded = true;
        ui.redraw();
    }

    void ask(Core::NodeAction action, const char* text) {
        if (Core::nodeAction(ui.platform.newId(), _num, action)) ui.toast(text);
    }

public:
    NodePage(Ui& ui, uint32_t num) : Screen(ui), _num(num) {}

    void shown() override {
        Core::NodeQuery q;
        q.only = _num;
        _query = Core::queryNodes(q);
    }
    void tick() override {
        const bool missing = _missing;
        load();
        if (missing != _missing) ui.redraw();
    }

    void draw() override {
        ui.title("Node");
        if (!_loaded) {
            if (_missing) ui.empty("This node is not in the list");
            ui.hints({{"ESC", "BACK"}});
            return;
        }
        char buffer[40], tag[8], line[48];
        int y = TOP + 3;
        ui.badge(4, y + 1, shortName(_node, tag), _num);
        ui.text(42, y, longName(_node, buffer), Ink, _node.keyVerified ? 125 : 190);
        if (_node.keyVerified) ui.smallRight(WIDTH - 4, y + 2, "VERIFIED", Green);
        y += 20;

        char age[12] = "?";
        if (_node.lastHeardEpoch && ui.now() >= _node.lastHeardEpoch) Ui::ageText(ui.now() - _node.lastHeardEpoch, age, sizeof(age));
        if (_node.hopsKnown && _node.hopsAway) snprintf(line, sizeof(line), "Heard %s, %u hops", age, _node.hopsAway);
        else snprintf(line, sizeof(line), "Heard %s%s", age, _node.hopsKnown ? ", direct" : "");
        ui.small(4, y, line, Dim);
        if (_node.hopsKnown && !_node.hopsAway) {
            snprintf(line, sizeof(line), "Signal %.1f dB", _node.snr);
            ui.small(132, y, line, Dim);
        }
        y += 14;
        if (_node.hasBattery) {
            if (_node.battery > 100) snprintf(line, sizeof(line), "Plugged in");
            else snprintf(line, sizeof(line), "Battery %u%%", _node.battery);
            ui.small(4, y, line, Dim);
        } else ui.small(4, y, "Battery unknown", Dim);
        const auto& me = ui.status();
        if (_node.hasPosition && me.hasPosition) {
            float east, north;
            offset(me, _node, east, north);
            distanceText(hypotf(east, north), line, sizeof(line));
            static const char* const WAYS[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
            const int way = (int)lroundf(atan2f(east, north) / (float)M_PI * 4 + 8) % 8;
            strcat(line, " ");
            strcat(line, WAYS[way]);
            ui.small(132, y, line, Dim);
        } else ui.small(132, y, _node.hasPosition ? "Has a position" : "No position", Dim);
        y += 16;
        ui.g.drawFastHLine(4, y, WIDTH - 8, Line);
        y += 5;
        const int columns[] = {4, 98, 170};
        ui.keyCap(columns[0], y, "ENTER", "Write", !_node.unmessagable);
        ui.keyCap(columns[1], y, "T", "Route");
        ui.keyCap(columns[2], y, "F", _node.favorite ? "Unfav" : "Favorite");
        y += 16;
        ui.keyCap(columns[0], y, "P", "Position");
        ui.keyCap(columns[1], y, "B", "Battery");
        ui.keyCap(columns[2], y, "M", _node.muted ? "Unmute" : "Mute");
        y += 16;
        ui.keyCap(columns[0], y, "A", "Its settings");
        if (_node.hasEnvironment) {
            Core::weatherText(line, sizeof(line), _node.temperature, _node.humidity, _node.pressure);
            ui.smallRight(WIDTH - 4, y, line, Ink);
        }
        ui.hints({{"U", "NAME"}, {"I", _node.ignored ? "UNIGNORE" : "IGNORE"}, {"DEL", "REMOVE"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        if (!_loaded) return false;
        using A = Core::NodeAction;
        if (key.code == KeyCode::Enter) {
            if (_node.unmessagable) ui.toast("This node does not take messages");
            else ui.openChat(ui.chats.person(_num, _node.longName, _node.shortName));
        } else if (isLetter(key, 't')) {
            if (Core::sendTraceroute(ui.platform.newId(), _num)) ui.toast("Asking for the route...", 4000);
        } else if (isLetter(key, 'f')) ask(_node.favorite ? A::Unfavorite : A::Favorite, _node.favorite ? "No longer a favorite" : "Favorite");
        else if (isLetter(key, 'm')) ask(A::ToggleMute, _node.muted ? "Sound on" : "Muted");
        else if (isLetter(key, 'p')) ask(A::RequestPosition, "Asking where it is...");
        else if (isLetter(key, 'b')) ask(A::RequestTelemetry, "Asking for its battery...");
        else if (isLetter(key, 'u')) ask(A::RequestInfo, "Asking for its name...");
        else if (isLetter(key, 'a')) {
            char name[40];
            ui.open(manageScreen(ui, _num, longName(_node, name)));
        } else if (isLetter(key, 'i')) {
            if (_node.ignored) { ask(A::Unignore, "Listening to it again"); return true; }
            ui.open(confirmScreen(ui, "Ignore this node?", "You no longer get its messages.", [this] { ask(A::Ignore, "Ignored"); }));
        } else if (key.code == KeyCode::Backspace || key.code == KeyCode::Delete) {
            ui.open(confirmScreen(ui, "Remove from the list?", "It returns when it is heard again.", [this] {
                ask(A::Remove, "Removed");
                ui.back();
            }));
        } else return false;
        return true;
    }
};

/// This device: its battery, and what used it.
class Own : public Screen {
    uint32_t _drawnAt = 0;

    static void duration(uint32_t seconds, char* out, size_t size) {
        if (seconds < 3600) snprintf(out, size, "%u min", (unsigned)(seconds / 60));
        else snprintf(out, size, "%u h %02u min", (unsigned)(seconds / 3600), (unsigned)(seconds / 60 % 60));
    }

public:
    using Screen::Screen;
    void tick() override {
        if (ui.platform.millis() - _drawnAt > 1000) ui.redraw();
    }

    void draw() override {
        _drawnAt = ui.platform.millis();
        ui.title("This device");
        Core::PowerUse use;
        Core::readPowerUse(use);
        char line[64], time[24];
        int y = TOP + 3;
        ui.badge(4, y + 1, ui.settings.shortName, ui.status().nodeNum);
        ui.text(42, y, ui.settings.longName, Ink, 190);
        y += 19;
        const auto row = [&](const char* label, const char* value, uint8_t color = Ink) {
            ui.small(6, y, label, Dim);
            ui.smallRight(WIDTH - 6, y, value, color);
            y += 14;
        };
        snprintf(line, sizeof(line), "%u%%, %.2f V%s", ui.battery(), use.millivolts / 1000.0f, ui.onComputer() ? ", computer" : "");
        row("Battery", line, ui.battery() > 15 ? Ink : Red);
        duration(ui.power.seconds(_drawnAt), time, sizeof(time));
        snprintf(line, sizeof(line), "%s, from %u%%", time, ui.power.startPercent());
        row("Measured", line);
        const float hours = ui.power.fullHours(_drawnAt, ui.battery());
        if (hours) snprintf(line, sizeof(line), "about %.0f h", hours);
        row("A full battery", hours ? line : "too early to say");

        uint32_t total = use.asleepMs;
        for (const uint32_t s : use.awakeMs) total += s;
        const auto share = [&](uint32_t s) { return total ? (unsigned)((s * 100ull + total / 2) / total) : 0u; };
        snprintf(line, sizeof(line), "%u%%", share(use.asleepMs));
        row("Asleep", line, Green);
        // Awake for: the largest first, as many as fit.
        static const char* const NAMES[] = {"screen", "phone", "computer", "packets", "GPS", "other"};
        int order[(int)Core::Awake::Count];
        for (int i = 0; i < (int)Core::Awake::Count; ++i) order[i] = i;
        std::sort(std::begin(order), std::end(order), [&](int a, int b) { return use.awakeMs[a] > use.awakeMs[b]; });
        std::string awake;
        for (const int i : order) {
            if (!share(use.awakeMs[i])) continue;
            snprintf(line, sizeof(line), "%s%s %u%%", awake.empty() ? "" : ", ", NAMES[i], share(use.awakeMs[i]));
            if (ui.smallWidth((awake + line).c_str()) > WIDTH - 60) break;
            awake += line;
        }
        row("Awake", awake.empty() ? "-" : awake.c_str());
        static const char* const GPS[] = {"not tried yet", "yes", "no, it ignores the command"};
        row("GPS rests", GPS[(int)use.gps]);
        ui.hints({{"R", "MEASURE AGAIN"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        if (!isLetter(key, 'r')) return false;
        ui.power.restart(ui.platform.millis());
        return true;
    }
};

class Compass : public Screen {
    std::vector<Core::Node> _rows;
    uint32_t _query = 0, _generation = 0;
    int _selected = 0;
    int _zoom = 0; // steps away from the automatic range

public:
    using Screen::Screen;

    void shown() override {
        Core::NodeQuery q;
        q.sort = Core::NodeSort::Distance;
        q.selfFirst = false;
        q.withPosition = true;
        _query = Core::queryNodes(q);
        _generation = 0;
    }

    void tick() override {
        Core::Status s;
        Core::readStatus(s);
        if (s.nodeQuery != _query || s.nodeGeneration == _generation) return;
        Core::readNodes(_rows);
        _generation = s.nodeGeneration;
        _selected = std::max(0, std::min(_selected, (int)_rows.size() - 1));
        ui.redraw();
    }

    void draw() override {
        ui.title("Compass");
        const auto& me = ui.status();
        if (!me.hasPosition || _rows.empty()) {
            if (!me.hasPosition) ui.empty("Your position is not known yet", me.satellites ? "GPS is searching" : "GPS needs a view of the sky");
            else ui.empty("No nodes with a position yet");
            ui.hints({{"ESC", "BACK"}});
            return;
        }
        // A round range that fits the nodes shown.
        float farthest = 0;
        for (const auto& n : _rows) {
            float e, no;
            offset(me, n, e, no);
            farthest = std::max(farthest, hypotf(e, no));
        }
        static const int RANGES[] = {100, 250, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000, 500000, 2000000, 20000000};
        constexpr int COUNT = sizeof(RANGES) / sizeof(RANGES[0]);
        int r = 0;
        while (r < COUNT - 1 && RANGES[r] < farthest) ++r;
        r = std::max(0, std::min(COUNT - 1, r + _zoom));

        constexpr int CX = 54, CY = 70, R = 48;
        ui.g.drawCircle(CX, CY, R, Line);
        ui.g.drawCircle(CX, CY, R / 2, Line);
        ui.g.fillTriangle(CX - 4, CY + 4, CX + 4, CY + 4, CX, CY - 6, Ink);
        ui.small(CX - 4, TOP + 6, "N", Accent);
        for (int i = (int)_rows.size() - 1; i >= 0; --i) {
            float e, no;
            offset(me, _rows[i], e, no);
            const float d = hypotf(e, no), scale = d > RANGES[r] ? R / d : (float)R / RANGES[r];
            const int x = CX + (int)lroundf(e * scale), y = CY - (int)lroundf(no * scale);
            ui.g.fillCircle(x, y, i == _selected ? 5 : 3, Ui::badgeColor(_rows[i].num));
            if (i == _selected) ui.g.drawCircle(x, y, 7, Ink);
        }
        const int top = std::max(0, std::min(_selected - 4, (int)_rows.size() - 5));
        for (int i = 0; i < 5 && top + i < (int)_rows.size(); ++i) {
            const auto& n = _rows[top + i];
            char tag[8], d[16];
            float e, no;
            offset(me, n, e, no);
            distanceText(hypotf(e, no), d, sizeof(d));
            const int y = TOP + 3 + i * 17;
            ui.badge(118, y, shortName(n, tag), n.num);
            ui.text(158, y - 1, d, top + i == _selected ? Ink : Dim);
        }
        char ring[32], d[16];
        distanceText(RANGES[r], d, sizeof(d));
        snprintf(ring, sizeof(ring), "Outer ring %s", d);
        ui.small(118, 109, ring, Dim);
        ui.hints({{"ARROWS", "PICK"}, {"+-", "ZOOM"}, {"ENTER", "OPEN"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        ListCursor cursor;
        cursor.selected = _selected;
        if (cursor.move(key, _rows.size(), 5)) { _selected = cursor.selected; return true; }
        if (key.code == KeyCode::Char && (key.ch == '+' || key.ch == '=')) { _zoom = std::max(_zoom - 1, -8); return true; }
        if (key.code == KeyCode::Char && (key.ch == '-' || key.ch == '_')) { _zoom = std::min(_zoom + 1, 8); return true; }
        if (key.code == KeyCode::Enter && !_rows.empty()) { ui.open(nodeScreen(ui, _rows[_selected].num)); return true; }
        return false;
    }
};

} // namespace

std::unique_ptr<Screen> nodesScreen(Ui& ui, bool pick) { return std::make_unique<Nodes>(ui, pick); }
std::unique_ptr<Screen> nodeScreen(Ui& ui, uint32_t node) {
    if (node == ui.status().nodeNum) return ownScreen(ui);
    return std::make_unique<NodePage>(ui, node);
}
std::unique_ptr<Screen> ownScreen(Ui& ui) { return std::make_unique<Own>(ui); }
std::unique_ptr<Screen> compassScreen(Ui& ui) { return std::make_unique<Compass>(ui); }

} // namespace Orchid::Lcd
