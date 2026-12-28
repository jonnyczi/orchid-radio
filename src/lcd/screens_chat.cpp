// Conversations: the list, one conversation with its message box, and what can be done with a message.
#include "lcd/chinese.h"
#include "lcd/ui.h"
#include <algorithm>
#include <cstring>

namespace Orchid::Lcd {

namespace {

bool isLetter(const Key& key, char c) { return key.code == KeyCode::Char && !key.fn && (key.ch | 0x20) == c; }

class Chats : public Screen {
    static constexpr int ROWS = 6;
    uint8_t _tab = 0; // all, channels, people
    ListCursor _cursor;

    std::vector<size_t> rows() const {
        std::vector<size_t> out;
        const auto& all = ui.chats.chats();
        for (size_t i = 0; i < all.size(); ++i)
            if (_tab == 0 || all[i].channel == (_tab == 1)) out.push_back(i);
        return out;
    }

    void tabs() {
        ui.g.fillRect(0, 0, WIDTH, TOP, Panel);
        const char* names[] = {"All", "Channels", "Direct"};
        const unsigned unread[] = {0, ui.chats.unread(true, false), ui.chats.unread(false, true)};
        int x = 4;
        for (int i = 0; i < 3; ++i) {
            const int start = x;
            x = ui.small(x, 2, names[i], i == _tab ? Ink : Dim);
            if (unread[i]) {
                char n[8];
                snprintf(n, sizeof(n), "%u", std::min(unread[i], 99u));
                x += 3 + ui.smallWidth(n) + 7;
                x = std::max(x, start);
                ui.pill(x, 1, n, Red);
            }
            if (i == _tab) ui.g.fillRect(start, TOP - 2, x - start, 2, Accent);
            x += 7;
        }
        ui.statusRight(x);
    }

public:
    using Screen::Screen;

    void draw() override {
        tabs();
        const auto list = rows();
        _cursor.clamp(list.size(), ROWS);
        if (list.empty()) ui.empty(_tab == 2 ? "No direct messages yet" : "No channels yet", "Press N to write to someone");
        for (int i = 0; i < ROWS && _cursor.top + i < (int)list.size(); ++i) {
            const Chat& chat = ui.chats.chats()[list[_cursor.top + i]];
            const bool sel = _cursor.top + i == _cursor.selected;
            const int y = TOP + 1 + i * ROW;
            if (sel) ui.selectRow(y);
            if (chat.channel) ui.channelMark(4, y + 1, sel ? Bg : chat.slot < 0 ? Dim : Accent);
            else ui.badge(4, y + 1, chat.tag, chat.key);
            int right = WIDTH - 4;
            char note[12];
            if (chat.unread) {
                snprintf(note, sizeof(note), "%u", std::min<unsigned>(chat.unread, 99));
                right = ui.pill(right, y + 2, note, Red) - 4;
            } else if (chat.count) {
                ui.clockText(chat.time, note, sizeof(note));
                ui.smallRight(right, y + 3, note, sel ? Bg : Dim);
                right -= ui.smallWidth(note) + 4;
            }
            const uint8_t ink = sel ? Bg : chat.unread ? Ink : Dim;
            const int x = ui.text(42, y, chat.name, ink, std::min(118, right - 42)) + 6;
            if (right - x > 16) ui.text(x, y, chat.preview, sel ? Line : Dim, right - x);
        }
        ui.hints({{"<>", "SWITCH"}, {"N", "NEW"}, {"TAB", "MENU"}, {"H", "HELP"}});
    }

    bool key(const Key& key) override {
        const auto list = rows();
        if (_cursor.move(key, list.size(), ROWS)) return true;
        if (isLeft(key) || isRight(key)) {
            _tab = (_tab + (isRight(key) ? 1 : 2)) % 3;
            _cursor = {};
            return true;
        }
        if (key.code == KeyCode::Esc) { // already home: back to the top
            _tab = 0;
            _cursor = {};
            return true;
        }
        if (isLetter(key, 'n')) { ui.open(nodesScreen(ui, true)); return true; }
        if (isLetter(key, 'h')) { ui.open(helpScreen(ui)); return true; }
        if (list.empty() || _cursor.selected >= (int)list.size()) return false;
        Chat chat = ui.chats.chats()[list[_cursor.selected]];
        if (key.code == KeyCode::Enter) {
            ui.open(conversationScreen(ui, chat));
            return true;
        }
        if (key.code == KeyCode::Backspace || key.code == KeyCode::Delete) {
            char question[64];
            snprintf(question, sizeof(question), "Delete %s?", chat.name);
            ui.open(confirmScreen(ui, question, chat.channel && chat.slot >= 0 ? "Its messages. The channel stays." : "All its messages.",
                [&ui = ui, key = chat.key, channel = chat.channel] {
                    if (Chat* c = ui.chats.find(key, channel)) ui.chats.remove(*c);
                }));
            return true;
        }
        return false;
    }
};

// The last unsent text, so that looking something up does not lose it.
struct { uint32_t key = 0; bool channel = false; std::string text; } lastDraft;

class Conversation : public Screen {
    uint32_t _key;
    bool _channel;
    TextField _field{200};
    ChineseTyping _chinese{ui, _field};
    uint32_t _reply = 0;        // packet being answered
    char _replyTag[8] = "";
    bool _picking = false;
    uint32_t _anchor = 0;       // the message at the bottom, when picking
    int _offset = 0;            // pixels scrolled up inside a tall one
    uint32_t _firstUnread = UINT32_MAX;
    unsigned _newCount = 0;
    uint32_t _seenCount = 0;

    Chat* chat() { return ui.chats.find(_key, _channel); }
    static constexpr int TEXT_WIDTH = 194;

    int height(const Message& m, bool divider) {
        TextLine lines[14];
        return wrap(ui, m.text, m.outgoing() ? 176 : TEXT_WIDTH, lines, 14) * ROW + (m.reactions[0] ? ROW : 0) + (divider ? 14 : 0) + 1;
    }

    void drawState(int right, int y, Delivery state) {
        auto tick = [&](int x, uint8_t c) {
            ui.g.drawLine(x, y + 4, x + 2, y + 6, c);
            ui.g.drawLine(x + 2, y + 6, x + 7, y + 1, c);
        };
        switch (state) {
        case Delivery::Sending: for (int i = 0; i < 3; ++i) ui.g.fillRect(right - 9 + i * 4, y + 5, 2, 2, Dim); break;
        case Delivery::Sent: tick(right - 8, Dim); break;
        case Delivery::Confirmed: tick(right - 13, Green); tick(right - 8, Green); break;
        case Delivery::Failed: ui.small(right - 6, y - 2, "x", Red); break;
        case Delivery::Received: break;
        }
    }

    void drawMessage(const Message& m, int y, bool selected) {
        TextLine lines[14];
        const bool mine = m.outgoing();
        const size_t n = wrap(ui, m.text, mine ? 176 : TEXT_WIDTH, lines, 14);
        const int body = n * ROW;
        if (mine) {
            int w = 0;
            for (size_t i = 0; i < n; ++i) w = std::max(w, ui.textWidth(m.text + lines[i].start, lines[i].length));
            const int x = WIDTH - 4 - w - 8;
            ui.g.fillRoundRect(x, y, w + 8, body, 4, selected ? Select : Bubble);
            drawState(x - 4, y + body - 13, m.delivery);
            for (size_t i = 0; i < n; ++i) ui.text(x + 4, y + i * ROW, m.text + lines[i].start, selected ? Bg : Ink, WIDTH, lines[i].length);
        } else {
            if (selected) ui.g.fillRect(40, y, WIDTH - 40, body, Select);
            ui.badge(4, y + 1, m.tag, m.from);
            for (size_t i = 0; i < n; ++i) ui.text(42, y + i * ROW, m.text + lines[i].start, selected ? Bg : Ink, WIDTH, lines[i].length);
        }
        if (m.reactions[0]) {
            std::string all;
            for (uint8_t r : m.reactions) if (r && r <= 6) all += REACTIONS[r - 1];
            ui.text(mine ? WIDTH - 8 - ui.textWidth(all.c_str()) : 42, y + body, all.c_str(), Ink);
        }
    }

    void send(const char* text) {
        Chat* c = chat();
        if (!c || !*text) return;
        if (c->channel && c->slot < 0) { ui.toast("This channel was removed"); return; }
        if (!ui.settings.region) { ui.toast("Choose a region in Settings first"); return; }
        const uint32_t id = ui.platform.newId();
        const uint32_t to = c->channel ? EVERYONE : c->key;
        if (!Core::sendText(id, to, c->channel ? c->slot : 0, text, _reply)) { ui.toast("Busy, please try again"); return; }
        if (!ui.chats.sending(*c, id, ui.status().nodeNum, ui.settings.shortName, text, _reply, ui.now()))
            ui.toast("Sent, but not saved: check the SD card");
        _field.set("");
        lastDraft.text.clear();
        _reply = 0;
        _picking = false;
        _firstUnread = UINT32_MAX;
    }

    void keepDraft() {
        lastDraft.key = _key;
        lastDraft.channel = _channel;
        lastDraft.text = _field.get();
    }

    void pick(bool up);
    void actions();

public:
    bool isChannel() const { return _channel; }
    Conversation(Ui& ui, const Chat& chat) : Screen(ui), _key(chat.key), _channel(chat.channel) {
        if (chat.unread) {
            _firstUnread = chat.firstUnread;
            _newCount = chat.unread;
        }
        if (lastDraft.key == _key && lastDraft.channel == _channel) _field.set(lastDraft.text.c_str());
    }

    bool typing() const override { return true; }

    void shown() override {
        if (Chat* c = chat()) ui.chats.markRead(*c);
    }

    void tick() override {
        Chat* c = chat();
        if (!c) { ui.back(); return; }
        // Messages arriving while this is on the screen have been seen.
        if (c->unread) ui.chats.markRead(*c);
        if (_seenCount != c->count) ui.redraw();
    }

    void draw() override {
        Chat* c = chat();
        if (!c) return;
        _seenCount = c->count;
        const Message* picked = _picking ? ui.chats.message(*c, _anchor) : nullptr;
        char extra[32] = "";
        if (picked) {
            char at[12];
            ui.clockText(picked->time, at, sizeof(at));
            if (picked->outgoing()) snprintf(extra, sizeof(extra), "%s", at);
            else snprintf(extra, sizeof(extra), "%s  %d dB", at, picked->snr);
        }
        char name[40];
        snprintf(name, sizeof(name), "%s%s", c->channel ? "# " : "", c->name);

        // The message box grows with the text.
        const bool writing = !_field.get().empty() || _chinese.composing(), guide = _chinese.guide();
        const int rows = guide ? 1 : std::min<int>(3, _chinese.lines(WIDTH - 20));
        const bool showReply = _reply && !guide;
        const int boxHeight = rows * ROW + 3 + (showReply ? 13 : 0);
        const int boxTop = HEIGHT - HINTS - boxHeight - 1;

        int bottom = boxTop - 2 - (_chinese.choosing() ? ChineseTyping::CHOICES : 0);
        uint32_t index = _picking ? _anchor : c->count - 1;
        if (_picking) bottom += _offset;
        if (!c->count) ui.empty(c->channel ? "No messages in this channel yet" : "No messages yet");
        for (; c->count && bottom > TOP; --index) {
            if (const Message* m = ui.chats.message(*c, index)) {
                const bool divider = index == _firstUnread;
                const int h = height(*m, divider);
                const int y = bottom - h;
                if (divider) {
                    char label[16];
                    snprintf(label, sizeof(label), "%u new", _newCount);
                    const int w = ui.smallWidth(label), x = (WIDTH - w) / 2;
                    ui.small(x, y + 1, label, Red);
                    ui.g.drawFastHLine(4, y + 7, x - 8, Red);
                    ui.g.drawFastHLine(x + w + 4, y + 7, WIDTH - x - w - 8, Red);
                }
                drawMessage(*m, y + (divider ? 14 : 0), _picking && index == _anchor);
                bottom = y;
            }
            if (!index) break;
        }
        ui.title(name, extra); // drawn last: messages scroll behind it

        ui.g.fillRect(0, boxTop - 1, WIDTH, HEIGHT - boxTop + 1, Bg);
        ui.g.drawRoundRect(4, boxTop, WIDTH - 8, boxHeight, 4, writing ? Accent : Line);
        int y = boxTop + 1;
        if (guide) _chinese.drawGuide(TOP);
        if (_chinese.choosing()) _chinese.drawChoices(boxTop - 1 - ChineseTyping::CHOICES);
        if (showReply) {
            char label[32];
            snprintf(label, sizeof(label), "Reply to %s", _replyTag);
            ui.small(9, y + 1, label, Accent);
            y += 13;
        }
        if (writing) _chinese.draw(9, y, WIDTH - 20, rows);
        else ui.small(9, y + 3, _channel && c->slot < 0 ? "This channel was removed" : _chinese.on() ? "Type in Zhuyin" : "Just start typing", Dim);

        if (_picking) ui.hints({{"ENTER", "CHOOSE"}, {"FN+ARROWS", "MOVE"}, {"ESC", "DONE"}});
        else if (_chinese.on()) _chinese.hints(writing ? "SEND" : "");
        else if (writing) {
            char left[16];
            snprintf(left, sizeof(left), "%u LEFT", (unsigned)(_field.max() - _field.get().size()));
            ui.hints({{"ENTER", "SEND"}, {"FN+E", "EMOJI"}, {"ESC", "KEEP"}, {"", left}});
        } else ui.hints({{"FN+ARROWS", "PICK"}, {"FN+Q", "QUICK REPLY"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        Chat* c = chat();
        if (!c) { ui.back(); return true; }
        if (!_picking && _chinese.key(key)) return true;
        if (key.code == KeyCode::Up || key.code == KeyCode::Down) {
            pick(key.code == KeyCode::Up);
            return true;
        }
        if (_picking && key.code == KeyCode::Enter) { actions(); return true; }
        if (_picking && key.code == KeyCode::Esc) { _picking = false; return true; }
        if (key.code == KeyCode::Enter) { send(_field.get().c_str()); return true; }
        if (key.fn && (key.ch | 0x20) == 'q') {
            ui.open(quickScreen(ui, [this](const char* text) { send(text); }));
            return true;
        }
        if (key.fn && (key.ch | 0x20) == 'e') {
            ui.open(emojiScreen(ui, [this](const char* text) { _field.insert(text); }));
            return true;
        }
        if (key.code == KeyCode::Esc) {
            if (_reply) { _reply = 0; return true; }
            keepDraft();
            return false;
        }
        if (key.code == KeyCode::Tab) { keepDraft(); return false; }
        if (_field.key(key)) { _picking = false; return true; }
        return false;
    }

    void replyTo(const Message& m) {
        _reply = m.id;
        copyUtf8(_replyTag, sizeof(_replyTag), m.outgoing() ? "yourself" : m.tag);
        _picking = false;
    }
    void react(uint32_t id, uint8_t which) {
        Chat* c = chat();
        if (!c || (c->channel && c->slot < 0)) return;
        if (Core::sendText(ui.platform.newId(), c->channel ? EVERYONE : c->key, c->channel ? c->slot : 0, REACTIONS[which], id, true))
            ui.chats.react(*c, id, REACTIONS[which]);
        _picking = false;
    }
    void quick(const char* text, const Message& m) {
        replyTo(m);
        send(text);
    }
};

void Conversation::pick(bool up) {
    Chat* c = chat();
    if (!c || !c->count) return;
    if (!_picking) {
        if (!up) return;
        _picking = true;
        _anchor = c->count - 1;
        _offset = 0;
        return;
    }
    constexpr int VIEW = 80;
    const Message* m = ui.chats.message(*c, _anchor);
    const int h = m ? height(*m, false) : 0;
    if (up) {
        if (h - _offset > VIEW) _offset += 51;
        else if (_anchor) { --_anchor; _offset = 0; }
    } else {
        if (_offset > 0) _offset = std::max(0, _offset - 51);
        else if (_anchor + 1 < c->count) ++_anchor;
        else _picking = false;
    }
}

class Actions : public Screen {
    Conversation& _conversation;
    Message _message;
    ListCursor _cursor;

public:
    Actions(Ui& ui, Conversation& conversation, const Message& message) : Screen(ui), _conversation(conversation), _message(message) {}

    int count() const { return _message.outgoing() ? 2 : 3; }

    void draw() override {
        ui.badge(4, TOP + 3, _message.tag, _message.from);
        ui.text(42, TOP + 2, _message.text, Ink, WIDTH - 46);
        for (int i = 0; i < 6; ++i) {
            const int x = 4 + i * 39;
            ui.g.drawRoundRect(x, 40, 36, 22, 4, Line);
            char n[2] = {(char)('1' + i), 0};
            ui.small(x + 4, 45, n, Dim);
            ui.text(x + 14, 43, REACTIONS[i], Ink);
        }
        const char* keys[] = {"R", "Q", "N"};
        char about[32];
        snprintf(about, sizeof(about), "About %s", _message.tag);
        const char* labels[] = {"Reply", "Quick reply", about};
        for (int i = 0; i < count(); ++i) {
            const int y = 68 + i * 18;
            const bool sel = i == _cursor.selected;
            if (sel) ui.selectRow(y, 18);
            ui.pill(20, y + 2, keys[i], sel ? Accent : Dim);
            ui.text(26, y + 1, labels[i], sel ? Bg : Ink);
        }
        if (_message.outgoing()) {
            const bool channel = _conversation.isChannel();
            const char* state = "Sending...";
            if (_message.delivery == Delivery::Sent) state = channel ? "Sent, no relay heard" : "Passed on, not confirmed";
            if (_message.delivery == Delivery::Confirmed) state = channel ? "Passed on by the mesh" : "Received";
            if (_message.delivery == Delivery::Failed) state = "Not confirmed, may be lost";
            ui.text(26, 68 + 2 * 18 + 1, state, _message.delivery == Delivery::Failed ? Red : _message.delivery == Delivery::Confirmed ? Green : Dim);
        }
        ui.title("This message");
        ui.hints({{"1-6", "REACT"}, {"ENTER", "CHOOSE"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        if (_cursor.move(key, count(), 3)) return true;
        int what = -1;
        if (key.code == KeyCode::Enter) what = _cursor.selected;
        if (isLetter(key, 'r')) what = 0;
        if (isLetter(key, 'q')) what = 1;
        if (isLetter(key, 'n') && count() > 2) what = 2;
        if (key.code == KeyCode::Char && key.ch >= '1' && key.ch <= '6') {
            _conversation.react(_message.id, key.ch - '1');
            ui.back();
            return true;
        }
        if (what == 0) {
            _conversation.replyTo(_message);
            ui.back();
        } else if (what == 1) {
            Conversation& c = _conversation;
            const Message m = _message;
            ui.back();
            ui.open(quickScreen(ui, [&c, m](const char* text) { c.quick(text, m); }));
        } else if (what == 2) {
            ui.open(nodeScreen(ui, _message.from));
        } else {
            return false;
        }
        return true;
    }
};

void Conversation::actions() {
    Chat* c = chat();
    const Message* m = c ? ui.chats.message(*c, _anchor) : nullptr;
    if (m) ui.open(std::unique_ptr<Screen>(new Actions(ui, *this, *m)));
}

class Quick : public Screen {
    std::function<void(const char*)> _chosen;
    ListCursor _cursor;

public:
    Quick(Ui& ui, std::function<void(const char*)> chosen) : Screen(ui), _chosen(std::move(chosen)) {}

    void draw() override {
        ui.title(_chosen ? "Quick reply" : "Quick replies");
        for (int i = 0; i < 6; ++i) {
            const int y = TOP + 1 + i * ROW;
            const bool sel = i == _cursor.selected;
            if (sel) ui.selectRow(y);
            const char n[2] = {(char)('1' + i), 0};
            ui.pill(20, y + 1, n, sel ? Accent : Dim);
            ui.text(26, y, *ui.prefs.quick[i] ? ui.prefs.quick[i] : "(empty)", sel ? Bg : Ink, WIDTH - 30);
        }
        if (_chosen) ui.hints({{"1-6", "SEND"}, {"E", "EDIT"}, {"ESC", "BACK"}});
        else ui.hints({{"ENTER", "EDIT"}, {"ESC", "BACK"}});
    }

    void edit() {
        const int i = _cursor.selected;
        ui.open(editScreen(ui, "Quick reply", ui.prefs.quick[i], sizeof(ui.prefs.quick[i]) - 1, [&ui = ui, i](const char* text) {
            copyUtf8(ui.prefs.quick[i], sizeof(ui.prefs.quick[i]), text);
            ui.savePrefs();
        }));
    }

    bool key(const Key& key) override {
        if (_cursor.move(key, 6, 6)) return true;
        if (isLetter(key, 'e')) { edit(); return true; }
        int which = -1;
        if (key.code == KeyCode::Char && key.ch >= '1' && key.ch <= '6') which = key.ch - '1';
        if (key.code == KeyCode::Enter) which = _cursor.selected;
        if (which < 0) return false;
        _cursor.selected = which;
        if (!_chosen || !*ui.prefs.quick[which]) { edit(); return true; }
        auto chosen = _chosen;
        ui.back();
        chosen(ui.prefs.quick[which]);
        return true;
    }
};

const char* const PICKER[] = {
    "👍", "👎", "❤️", "😂", "😀", "😊", "😉", "😍", "😎", "🤔",
    "😮", "😢", "😭", "😡", "😴", "🙏", "👋", "👌", "💪", "🎉",
    "🔥", "✅", "❌", "❗", "❓", "☀️", "🌧️", "⚡", "🏠", "🚗",
    "🏍️", "🚲", "⛰️", "🏕️", "🍜", "🍺", "☕", "🔋", "📍", "🆘",
};
constexpr int PICKER_COLUMNS = 10, PICKER_COUNT = sizeof(PICKER) / sizeof(PICKER[0]);

class EmojiPicker : public Screen {
    std::function<void(const char*)> _chosen;
    int _at = 0;

public:
    EmojiPicker(Ui& ui, std::function<void(const char*)> chosen) : Screen(ui), _chosen(std::move(chosen)) {}

    void draw() override {
        ui.title("Emoji");
        for (int i = 0; i < PICKER_COUNT; ++i) {
            const int x = 5 + i % PICKER_COLUMNS * 23, y = TOP + 4 + i / PICKER_COLUMNS * 25;
            if (i == _at) {
                ui.g.fillRoundRect(x, y, 23, 23, 4, Line);
                ui.g.drawRoundRect(x, y, 23, 23, 4, Accent);
            }
            ui.text(x + 4, y + 3, PICKER[i], Ink);
        }
        ui.hints({{"ARROWS", "MOVE"}, {"ENTER", "ADD"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        const bool up = key.code == KeyCode::Up || key.ch == ';', down = key.code == KeyCode::Down || key.ch == '.';
        if (isLeft(key)) _at = (_at + PICKER_COUNT - 1) % PICKER_COUNT;
        else if (isRight(key)) _at = (_at + 1) % PICKER_COUNT;
        else if (up) _at = (_at + PICKER_COUNT - PICKER_COLUMNS) % PICKER_COUNT;
        else if (down) _at = (_at + PICKER_COLUMNS) % PICKER_COUNT;
        else if (key.code == KeyCode::Enter) {
            auto chosen = _chosen;
            const int at = _at;
            ui.back();
            chosen(PICKER[at]);
        } else return false;
        return true;
    }
};

} // namespace

std::unique_ptr<Screen> chatsScreen(Ui& ui) { return std::make_unique<Chats>(ui); }
std::unique_ptr<Screen> conversationScreen(Ui& ui, const Chat& chat) { return std::make_unique<Conversation>(ui, chat); }
std::unique_ptr<Screen> quickScreen(Ui& ui, std::function<void(const char*)> chosen) { return std::make_unique<Quick>(ui, std::move(chosen)); }
std::unique_ptr<Screen> emojiScreen(Ui& ui, std::function<void(const char*)> chosen) { return std::make_unique<EmojiPicker>(ui, std::move(chosen)); }

// ---------------------------------------------------------------- text editing

bool TextField::key(const Key& key) {
    auto before = [this](size_t at) {
        if (at) do --at; while (at && ((uint8_t)_text[at] & 0xC0) == 0x80);
        return at;
    };
    switch (key.code) {
    case KeyCode::Char: {
        if (key.fn) return false;
        const char one[2] = {key.ch, 0};
        insert(one);
        return true;
    }
    case KeyCode::Backspace: {
        const size_t at = before(_cursor);
        _text.erase(at, _cursor - at);
        _cursor = at;
        return true;
    }
    case KeyCode::Delete:
        if (_cursor < _text.size()) _text.erase(_cursor, charBytes(_text.c_str() + _cursor));
        return true;
    case KeyCode::Left: _cursor = before(_cursor); return true;
    case KeyCode::Right:
        if (_cursor < _text.size()) _cursor += charBytes(_text.c_str() + _cursor);
        return true;
    default: return false;
    }
}

void TextField::insert(const char* text) {
    const size_t n = strlen(text);
    if (_text.size() + n > _limit) return;
    _text.insert(_cursor, text);
    _cursor += n;
}

size_t drawField(Ui& ui, const TextField& field, int x, int y, int width, int rows, size_t markStart, size_t markEnd) {
    TextLine lines[14];
    const char* text = field.get().c_str();
    const size_t n = wrap(ui, text, width, lines, 14);
    size_t at = 0;
    while (at + 1 < n && field.cursor() >= lines[at + 1].start) ++at;
    const size_t top = at + 1 > (size_t)rows ? at + 1 - rows : 0;
    for (size_t i = top; i < n && i < top + rows; ++i) {
        const size_t start = lines[i].start, end = start + lines[i].length;
        ui.text(x, y + (i - top) * ROW, text + start, Ink, WIDTH, lines[i].length);
        const size_t from = std::max(markStart, start), to = std::min(markEnd, end);
        if (from < to) ui.g.drawFastHLine(x + ui.textWidth(text + start, from - start), y + (i - top) * ROW + 16, ui.textWidth(text + from, to - from), Accent);
    }
    const int length = std::max(0, (int)field.cursor() - (int)lines[at].start);
    ui.g.fillRect(x + std::min(ui.textWidth(text + lines[at].start, length), width), y + (at - top) * ROW + 1, 2, 14, Accent);
    return n;
}

} // namespace Orchid::Lcd
