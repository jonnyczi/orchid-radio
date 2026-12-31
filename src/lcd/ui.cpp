#include "lcd/ui.h"
#include "lcd/emoji.h"
#include <algorithm>
#include <cstring>
#include <ctime>

namespace Orchid::Lcd {

namespace {
const auto& BIG = lgfx::fonts::efontTW_16; // Latin and Traditional Chinese
const auto& SMALL = lgfx::fonts::Font2;
const auto& TINY = lgfx::fonts::Font0;

constexpr uint32_t PALETTE[16] = {
    0x101418, 0x1f2830, 0x3a4752, 0xf4f7f9, 0xa9b8c4, 0xffc04a, 0xff7a66, 0x6fe08a,
    0x7cc4ff, 0x1d4f73, 0xf5a3c0, 0xb8e986, 0xd3b3ff, 0xffab87, 0x7fe0cf, 0xeef3f6,
};
constexpr uint8_t BADGES[] = {Pink, Blue, Lime, Accent, Violet, Orange, Teal};

uint32_t decode(const char* s, int& bytes) {
    const auto* p = reinterpret_cast<const uint8_t*>(s);
    bytes = charBytes(s);
    switch (bytes) {
    case 2: return (p[0] & 0x1F) << 6 | (p[1] & 0x3F);
    case 3: return (p[0] & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F);
    case 4: return (p[0] & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F);
    default: return p[0];
    }
}

// Joins, skin tones and variation marks only modify the emoji before them.
bool invisible(uint32_t c) {
    return c == 0xFE0F || c == 0xFE0E || c == 0x200D || c == 0x20E3 || (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0000 && c < 0xE0100);
}

int findEmoji(uint32_t c) {
    if (c < 0xA0) return -1;
    const auto* end = EMOJI_CODES + EMOJI_COUNT;
    const auto* at = std::lower_bound(EMOJI_CODES, end, c);
    return at != end && *at == c ? at - EMOJI_CODES : -1;
}

bool ascii(const char* s) {
    for (; *s; ++s) if ((uint8_t)*s >= 0x80) return false;
    return true;
}
} // namespace

int charBytes(const char* s) {
    const uint8_t c = *s;
    const int want = c < 0x80 ? 1 : c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    for (int i = 1; i < want; ++i) if (((uint8_t)s[i] & 0xC0) != 0x80) return i;
    return want;
}

Ui::Ui(Platform& p, M5Canvas& canvas, ChatStore& store, const Prefs& saved)
    : platform(p), g(canvas), chats(store), prefs(saved) {}

void Ui::setup() {
    for (int i = 0; i < 16; ++i) g.setPaletteColor(i, PALETTE[i]);
    g.setTextWrap(false, false);
    Core::readSettings(settings);
    Core::readStatus(_status);
    chats.setChannels(settings);
    _activeAt = platform.millis();
    platform.backlight(prefs.brightness);
    home(chatsScreen(*this));
}

// ---------------------------------------------------------------- navigation

void Ui::open(std::unique_ptr<Screen> screen) {
    _stack.push_back(std::move(screen));
    _stack.back()->shown();
    redraw();
}

void Ui::back() {
    if (_stack.size() > 1) {
        _closed.push_back(std::move(_stack.back()));
        _stack.pop_back();
        _stack.back()->shown();
    } else {
        home(chatsScreen(*this));
    }
    redraw();
}

void Ui::home(std::unique_ptr<Screen> screen) {
    for (auto& s : _stack) _closed.push_back(std::move(s));
    _stack.clear();
    open(std::move(screen));
}

void Ui::openChat(Chat& chat) {
    auto next = conversationScreen(*this, chat);
    home(chatsScreen(*this));
    open(std::move(next));
}

void Ui::toast(const char* s, uint32_t ms) {
    copyUtf8(_toast, sizeof(_toast), s);
    _toastUntil = platform.millis() + ms;
    redraw();
}

void Ui::applySettings(uint32_t changed) {
    if (const uint32_t seq = Core::applySettings(settings, changed)) _waitForCommand = seq;
    else toast("Busy, please try again");
}

void Ui::savePrefs() { platform.savePrefs(prefs); }

// ---------------------------------------------------------------- the loop

void Ui::events() {
    Core::Event event;
    while (Core::nextEvent(event)) {
        switch (event.type) {
        case Core::EventType::Text: {
            const Chat* chat = chats.received(event, _status.nodeNum, _status.utc);
            if (!chat || event.from == _status.nodeNum) break;
            const bool direct = event.to != EVERYONE;
            if (!event.muted && !event.emoji && prefs.volume && prefs.soundFor >= (direct ? 1 : 2))
                platform.play(direct ? Sound::Direct : Sound::Message, prefs.volume);
            break;
        }
        case Core::EventType::Delivered:
        case Core::EventType::Failed:
            if (!chats.delivery(event) && event.type == Core::EventType::Failed && event.asked) {
                std::string line = event.from && event.from != _status.nodeNum && event.peerShort[0] ? std::string(event.peerShort) + ": " : "";
                line += event.noReply ? "no answer" : event.text;
                toast(line.c_str());
            }
            break;
        case Core::EventType::Traceroute: {
            if (!event.asked) break;
            // The way there, by hop, with how well each one was heard.
            std::string line = "You";
            for (int i = 0; i <= event.routeCount && i < 9; ++i) {
                char part[24];
                const uint32_t node = i < event.routeCount && i < 8 ? event.route[i] : event.from;
                const int8_t snr = i < event.snrCount && i < 8 ? event.snrTowards[i] : INT8_MIN;
                if (snr == INT8_MIN) snprintf(part, sizeof(part), ">%04x", (unsigned)(node & 0xffff));
                else snprintf(part, sizeof(part), ">%04x %ddB", (unsigned)(node & 0xffff), snr / 4);
                line += part;
            }
            toast(line.c_str(), 15000);
            break;
        }
        case Core::EventType::Answer:
            if (event.asked) toast("Answer received");
            break;
        case Core::EventType::Notice: toast(event.text, 6000); break;
        case Core::EventType::Waypoint: break;
        }
        redraw();
    }
}

void Ui::refresh() {
    const uint32_t ms = platform.millis();
    if (_refreshAt && ms - _refreshAt < (_dark ? 1000u : 250u)) return;
    _refreshAt = ms ? ms : 1;
    const Core::Status old = _status;
    Core::readStatus(_status);
    if (_status.bluetoothConnected) _phoneAt = ms;
    if (old.bluetoothConnected != _status.bluetoothConnected || old.utc / 60 != _status.utc / 60 ||
        old.nodeGeneration != _status.nodeGeneration || old.nodeQuery != _status.nodeQuery || old.restarting != _status.restarting)
        redraw();
    // Keep showing an edit until the official side has applied it, then follow its state, which also
    // brings in changes made from the app.
    if ((int32_t)(_status.appliedCommand - _waitForCommand) >= 0) {
        Core::Settings fresh;
        Core::readSettings(fresh);
        if (memcmp(&fresh, &settings, sizeof(fresh))) {
            settings = fresh;
            chats.setChannels(settings);
            redraw();
        }
    }
    if (!_askedRegion && _status.nodeNum) {
        _askedRegion = true;
        if (!settings.region) open(regionScreen(*this));
    }
    bool usb = false;
    const uint8_t battery = platform.battery(usb);
    if (battery != _battery || usb != _usb) redraw();
    _battery = battery;
    _usb = usb;
    power.step(ms, _status.utc, battery, usb, platform.card(), platform.fileLock());

    const uint32_t pin = Core::pairingPin();
    if (pin != _pin) {
        _pin = pin;
        if (pin != Core::NO_PIN) wake();
        redraw();
    }
}

void Ui::sleepNow() {
    _dark = true;
    _hintUntil = 0;
    platform.backlight(0);
}

void Ui::wake() {
    _activeAt = platform.millis();
    if (!_dark) return;
    _dark = false;
    _hintUntil = 0;
    Core::setPocket(false);
    _refreshAt = 0;
    refresh();
    draw();
    platform.backlight(prefs.brightness);
}

void Ui::handle(const Key& key) {
    if (_dark) {
        if (key.code == KeyCode::Button) {
            wake();
        } else if (!_hintUntil) {
            // Keys get pressed in a pocket: they only say how to wake it up.
            _hintUntil = platform.millis() + 2500;
            draw();
            platform.backlight(std::min<uint8_t>(prefs.brightness, 30));
        }
        return;
    }
    _activeAt = platform.millis();
    redraw();
    if (key.code == KeyCode::Button) {
        sleepNow();
        return;
    }
    if (_pin != Core::NO_PIN) {
        if (key.code == KeyCode::Esc) _pin = Core::NO_PIN; // hides the number; the phone gives up by itself
        return;
    }
    if (_toastUntil && key.code == KeyCode::Esc) {
        _toastUntil = 0;
        return;
    }
    if (_stack.back()->key(key)) return;
    if (key.code == KeyCode::Esc) back();
    else if (key.code == KeyCode::Tab) open(menuScreen(*this));
}

void Ui::step() {
    events();
    refresh();
    for (Key key; platform.nextKey(key);) handle(key);
    _closed.clear();

    const uint32_t ms = platform.millis();
    if (_dark) {
        if (_hintUntil && (int32_t)(ms - _hintUntil) >= 0) {
            _hintUntil = 0;
            platform.backlight(0);
        }
        // Bluetooth has to stop for the processor to sleep, so a phone in use keeps it running.
        const bool phone = _status.bluetoothConnected || (_phoneAt && ms - _phoneAt < 120000);
        Core::restGpsInPocket(prefs.gpsRests);
        Core::setPocket(true, phone);
        platform.wait(_hintUntil ? 100 : 30000, true);
        return;
    }
    if (prefs.screenOffSecs && _pin == Core::NO_PIN && ms - _activeAt > prefs.screenOffSecs * 1000u) {
        sleepNow();
        return;
    }
    if (_toastUntil && (int32_t)(ms - _toastUntil) >= 0) {
        _toastUntil = 0;
        redraw();
    }
    if (ms - _tickAt >= 100) {
        _tickAt = ms;
        _stack.back()->tick();
    }
    if (chats.generation() != _drawnGeneration) redraw();
    if (_dirty) draw();
    platform.wait(50, false);
}

void Ui::draw() {
    _dirty = false;
    _drawnGeneration = chats.generation();
    g.fillScreen(Bg);
    if (_dark) {
        small((WIDTH - smallWidth("Press the top button")) / 2, 60, "Press the top button", Dim);
    } else if (_pin != Core::NO_PIN) {
        title("Phone app");
        small((WIDTH - smallWidth("Enter this in the Meshtastic app")) / 2, 32, "Enter this in the Meshtastic app", Dim);
        char code[12];
        snprintf(code, sizeof(code), "%03u %03u", (unsigned)(_pin / 1000 % 1000), (unsigned)(_pin % 1000));
        g.setFont(&lgfx::fonts::DejaVu40);
        g.setTextColor(Accent);
        g.drawCenterString(code, WIDTH / 2, 58);
        hints({{"ESC", "HIDE"}});
    } else {
        _stack.back()->draw();
        if (_toastUntil) {
            // Long results, such as a route, wrap over several lines.
            TextLine lines[5];
            const size_t n = wrap(*this, _toast, WIDTH - 16, lines, 5);
            const int h = n * 17 + 8, y = HEIGHT - h - 4;
            g.fillRect(0, HEIGHT - HINTS, WIDTH, HINTS, Bg); // or bits of the hints show below the box
            g.fillRoundRect(3, y, WIDTH - 6, h, 4, Panel);
            g.drawRoundRect(3, y, WIDTH - 6, h, 4, Accent);
            for (size_t i = 0; i < n; ++i) text(8, y + 4 + i * 17, _toast + lines[i].start, Ink, WIDTH - 16, lines[i].length);
        }
    }
    platform.show(g);
}

// ---------------------------------------------------------------- drawing

int Ui::text(int x, int y, const char* s, uint8_t color, int width, int length) {
    const char* end = length < 0 ? s + strlen(s) : s + length;
    const int right = std::min(x + width, WIDTH);
    g.setFont(&BIG);
    g.setTextColor(color);
    while (s < end && *s) {
        int bytes;
        const uint32_t c = decode(s, bytes);
        const int emoji = findEmoji(c);
        if (emoji >= 0) {
            if (x + EMOJI_SIZE > right) break;
            const uint8_t* p = EMOJI_PIXELS + emoji * EMOJI_BYTES;
            for (int i = 0; i < EMOJI_SIZE * EMOJI_SIZE; ++i) {
                const uint8_t v = i & 1 ? p[i / 2] & 0x0F : p[i / 2] >> 4;
                if (v != EMOJI_CLEAR) g.drawPixel(x + i % EMOJI_SIZE, y + i / EMOJI_SIZE, v);
            }
            x += EMOJI_SIZE + 1;
        } else if (c >= 0x20 && !invisible(c)) {
            char one[5] = {};
            memcpy(one, s, bytes);
            int w = g.textWidth(one);
            if (!w) { // not in the font
                w = 10;
                if (x + w > right) break;
                g.drawRect(x + 1, y + 3, 7, 10, color);
            } else {
                if (x + w > right) break;
                g.drawString(one, x, y);
            }
            x += w;
        }
        s += bytes;
    }
    return x;
}

int Ui::textWidth(const char* s, int length) {
    const char* end = length < 0 ? s + strlen(s) : s + length;
    int w = 0;
    g.setFont(&BIG);
    while (s < end && *s) {
        int bytes;
        const uint32_t c = decode(s, bytes);
        if (findEmoji(c) >= 0) {
            w += EMOJI_SIZE + 1;
        } else if (c >= 0x20 && !invisible(c)) {
            char one[5] = {};
            memcpy(one, s, bytes);
            const int cw = g.textWidth(one);
            w += cw ? cw : 10;
        }
        s += bytes;
    }
    return w;
}

int Ui::small(int x, int y, const char* s, uint8_t color) {
    if (!ascii(s)) return text(x, y - 2, s, color);
    g.setFont(&SMALL);
    g.setTextColor(color);
    g.drawString(s, x, y - 2);
    return x + g.textWidth(s);
}

int Ui::smallWidth(const char* s) {
    if (!ascii(s)) return textWidth(s);
    g.setFont(&SMALL);
    return g.textWidth(s);
}

void Ui::smallRight(int right, int y, const char* s, uint8_t color) { small(right - smallWidth(s), y, s, color); }

uint8_t Ui::badgeColor(uint32_t node) {
    node ^= node >> 16;
    node ^= node >> 8;
    return BADGES[node % sizeof(BADGES)];
}

void Ui::badge(int x, int y, const char* tag, uint32_t node) {
    g.fillRoundRect(x, y, 34, 15, 4, badgeColor(node));
    const int w = smallWidth(tag);
    if (w <= 33) small(x + (35 - w) / 2, y + 2, tag, Bg);
    else { // four wide letters
        g.setFont(&TINY);
        g.setTextColor(Bg);
        g.drawCenterString(tag, x + 17, y + 4);
    }
}

void Ui::channelMark(int x, int y, uint8_t color) {
    g.drawRect(x, y, 34, 15, color);
    small(x + 12, y + 2, "#", color);
}

int Ui::pill(int right, int y, const char* s, uint8_t background) {
    const int w = std::max(smallWidth(s) + 7, 14);
    g.fillRoundRect(right - w, y, w, 14, 5, background);
    small(right - w + (w - smallWidth(s) + 1) / 2, y + 1, s, Bg);
    return right - w;
}

int Ui::keyCap(int x, int y, const char* key, const char* label, bool on) {
    g.setFont(&TINY);
    const int w = g.textWidth(key) + 5;
    g.fillRoundRect(x, y, w, 12, 3, on ? Accent : Line);
    g.setTextColor(on ? Bg : Dim);
    g.drawString(key, x + 3, y + 2);
    return small(x + w + 4, y, label, on ? Ink : Dim);
}

void Ui::bars(int x, int y, int level, uint8_t on, uint8_t off) {
    constexpr int H[] = {4, 6, 8, 11};
    for (int i = 0; i < 4; ++i) g.fillRect(x + i * 3, y + 11 - H[i], 2, H[i], i < level ? on : off);
}

void Ui::statusRight(int from) {
    int x = WIDTH - 4;
    g.drawRect(x - 20, 4, 18, 9, Ink);
    g.fillRect(x - 2, 6, 2, 5, Ink);
    g.fillRect(x - 18, 6, 14 * _battery / 100, 5, _usb ? Blue : _battery > 15 ? Green : Red);
    x -= 24;
    char time[16], percent[8];
    snprintf(percent, sizeof(percent), "%u%%", _battery);
    clockText(_status.utc, time, sizeof(time)); // the clock goes first when there is no room for both
    if (x - smallWidth(percent) - (_status.utc ? smallWidth(time) + 6 : 0) >= from) {
        smallRight(x, 3, percent, _battery > 15 ? Dim : Red);
        x -= smallWidth(percent) + 6;
    }
    if (_status.utc && x - smallWidth(time) >= from) {
        smallRight(x, 3, time, Ink);
        x -= smallWidth(time) + 6;
    }
    if (_status.bluetoothConnected && x - 7 >= from) {
        g.drawRect(x - 7, 3, 7, 11, Blue);
        g.fillRect(x - 7, 11, 7, 3, Blue);
    }
}

void Ui::title(const char* s, const char* extra) {
    g.fillRect(0, 0, WIDTH, TOP, Panel);
    int x = 4;
    if (ascii(s)) x = small(x, 3, s, Ink);
    else x = text(x, 0, s, Ink, 130);
    if (extra && *extra) x = small(x + 8, 3, extra, Dim);
    statusRight(x + 4);
}

void Ui::hints(std::initializer_list<Hint> list) {
    const int y = HEIGHT - HINTS;
    g.fillRect(0, y, WIDTH, HINTS, Bg);
    g.setFont(&TINY);
    int total = 0;
    for (const auto& h : list) total += (*h.key ? g.textWidth(h.key) + 5 : 0) + g.textWidth(h.label);
    const int gap = list.size() > 1 ? std::min(16, (WIDTH - 8 - total) / (int)(list.size() - 1)) : 0;
    int x = 4;
    for (const auto& h : list) {
        if (*h.key) {
            const int w = g.textWidth(h.key) + 3;
            g.fillRect(x, y + 1, w, 10, Dim);
            g.setTextColor(Bg);
            g.drawString(h.key, x + 2, y + 2);
            x += w + 2;
        }
        g.setTextColor(Dim);
        g.drawString(h.label, x, y + 2);
        x += g.textWidth(h.label) + gap;
    }
}

void Ui::selectRow(int y, int height) { g.fillRect(0, y, WIDTH, height, Select); }

void Ui::empty(const char* line1, const char* line2) {
    small((WIDTH - smallWidth(line1)) / 2, 50, line1, Ink);
    small((WIDTH - smallWidth(line2)) / 2, 70, line2, Dim);
}

void Ui::clockText(uint32_t utc, char* out, size_t size) {
    out[0] = '\0';
    if (!utc) return;
    const int32_t offset = settings.utcOffset == INT8_MIN ? 0 : settings.utcOffset * 3600;
    const time_t local = utc + offset, today = _status.utc + offset;
    struct tm t;
    gmtime_r(&local, &t);
    const long days = today / 86400 - local / 86400;
    if (!_status.utc || days == 0) strftime(out, size, "%H:%M", &t);
    else if (days > 0 && days < 7) strftime(out, size, "%a", &t);
    else strftime(out, size, "%e %b", &t);
}

void Ui::ageText(uint32_t s, char* out, size_t size) {
    if (s < 60) snprintf(out, size, "now");
    else if (s < 3600) snprintf(out, size, "%um", (unsigned)(s / 60));
    else if (s < 86400) snprintf(out, size, "%uh", (unsigned)(s / 3600));
    else snprintf(out, size, "%ud", (unsigned)std::min<uint32_t>(s / 86400, 999));
}

size_t wrap(Ui& ui, const char* s, int width, TextLine* lines, size_t max) {
    size_t n = 0, start = 0;
    const size_t end = strlen(s);
    while (n < max && start < end) {
        size_t i = start, space = 0;
        int w = 0;
        bool newline = false;
        while (i < end) {
            if (s[i] == '\n') { newline = true; break; }
            const int bytes = charBytes(s + i);
            const int cw = ui.textWidth(s + i, bytes);
            if (w + cw > width) break;
            w += cw;
            i += bytes;
            // Break after a space, or next to anything that is not Latin.
            if (s[i - bytes] == ' ' || bytes >= 3) space = i;
            else if (i < end && charBytes(s + i) >= 3) space = i;
        }
        size_t stop = i;
        if (i < end && !newline && s[i] != ' ' && space > start) stop = space;
        if (stop == start && !newline) stop += charBytes(s + start); // narrower than one character
        lines[n++] = {(uint16_t)start, (uint16_t)(stop - start)};
        start = stop;
        if (newline) ++start;
        else while (start < end && s[start] == ' ') ++start;
    }
    if (!n && max) lines[n++] = {0, 0};
    return n;
}

void ListCursor::clamp(int count, int rows) {
    selected = std::max(0, std::min(selected, count - 1));
    if (selected < top) top = selected;
    if (selected >= top + rows) top = selected - rows + 1;
    top = std::max(0, std::min(top, std::max(0, count - rows)));
}

bool ListCursor::move(const Key& key, int count, int rows) {
    const bool up = key.code == KeyCode::Up || (key.code == KeyCode::Char && key.ch == ';');
    const bool down = key.code == KeyCode::Down || (key.code == KeyCode::Char && key.ch == '.');
    if (!up && !down) return false;
    if (count > 0) selected = (selected + (up ? count - 1 : 1)) % count;
    clamp(count, rows);
    return true;
}

} // namespace Orchid::Lcd
