#pragma once
// The interface for small color screens with a keyboard (240x135). Everything here runs on the UI
// task. Hardware is reached through Platform, so the same screens also run on a computer for tests.
#include "lcd/battery_log.h"
#include "lcd/chat_store.h"
#include <M5GFX.h>
#include <functional>
#include <memory>

namespace Orchid::Lcd {

enum class KeyCode : uint8_t { None, Char, Enter, Backspace, Delete, Esc, Tab, Up, Down, Left, Right, Button };

struct Key {
    KeyCode code = KeyCode::None;
    char ch = 0;       // Char only, shift already applied
    bool fn = false;
};

inline bool isLeft(const Key& key) { return key.code == KeyCode::Left || (key.code == KeyCode::Char && key.ch == ','); }
inline bool isRight(const Key& key) { return key.code == KeyCode::Right || (key.code == KeyCode::Char && key.ch == '/'); }

enum class Sound : uint8_t { Message, Direct, Error, Key };

// Stored as is: add new fields at the end only.
struct Prefs {
    uint8_t size = sizeof(Prefs);
    uint8_t soundFor = 2;       // 0 nothing, 1 direct messages, 2 all messages
    uint8_t volume = 60;        // percent
    uint8_t brightness = 60;    // percent
    uint16_t screenOffSecs = 30; // 0 = never
    uint8_t nodeSort = 0;
    uint8_t gpsRests = 0;       // 1 = looks for a position less often with the screen off
    char quick[6][40] = {"OK", "On my way", "I am here", "Where are you?", "Call me when you can", "我快到了"};
    uint8_t chinese = 0;        // typing Zhuyin
};

struct Platform {
    virtual ~Platform() = default;
    virtual uint32_t millis() = 0;
    virtual bool nextKey(Key& key) = 0;
    virtual void wait(uint32_t ms, bool dark) = 0; // returns early on a key or a mesh event; dark allows sleep
    virtual void backlight(uint8_t percent) = 0; // 0 also puts the panel to sleep
    virtual void show(M5Canvas& canvas) = 0;
    virtual void play(Sound sound, uint8_t volume) = 0;
    virtual uint8_t battery(bool& usb) = 0; // percent
    virtual void savePrefs(const Prefs& prefs) = 0;
    virtual uint32_t newId() = 0;           // for a new packet
    virtual uint32_t random() = 0;          // good enough for keys
    virtual uint32_t freeMemory() = 0;
    virtual const char* card() = 0;         // folder of the SD card, null without one
    virtual ChatStore::FileLock* fileLock() { return nullptr; } // hold it while touching files
};

// The 16 colors of the canvas.
enum Color : uint8_t {
    Bg, Panel, Line, Ink, Dim, Accent, Red, Green, Blue, Bubble, Pink, Lime, Violet, Orange, Teal, Select
};

constexpr int WIDTH = 240, HEIGHT = 135;
constexpr int TOP = 17, HINTS = 12, ROW = 17;
constexpr int BODY = HEIGHT - TOP - HINTS; // 106

struct Hint { const char* key; const char* label; };

class Ui;

class Screen {
public:
    explicit Screen(Ui& ui) : ui(ui) {}
    virtual ~Screen() = default;
    virtual void draw() = 0;
    virtual bool key(const Key& key) = 0; // false: the Ui handles Esc and Tab
    virtual void tick() {}                // about ten times a second while visible
    virtual void shown() {}               // opened, or uncovered again
    virtual bool typing() const { return false; } // letters are text, not shortcuts
protected:
    Ui& ui;
};

class Ui {
public:
    Ui(Platform& platform, M5Canvas& canvas, ChatStore& chats, const Prefs& prefs);

    void setup();
    void step(); // one pass: events, keys, drawing, then waits

    void open(std::unique_ptr<Screen> screen);
    void back();
    void home(std::unique_ptr<Screen> screen); // replaces everything
    void redraw() { _dirty = true; }
    void toast(const char* text, uint32_t ms = 2000);
    void openChat(Chat& chat);
    void applySettings(uint32_t changed); // sends `settings` to the official firmware
    void savePrefs();
    void sleepNow();
    bool dark() const { return _dark; }

    // Drawing. Text takes UTF-8 and draws emoji; `width` cuts it off with nothing spilling over.
    int text(int x, int y, const char* s, uint8_t color, int width = WIDTH, int length = -1);
    int small(int x, int y, const char* s, uint8_t color);  // 12 pixel Latin text, returns the end
    void smallRight(int right, int y, const char* s, uint8_t color);
    int textWidth(const char* s, int length = -1);
    int smallWidth(const char* s);
    void badge(int x, int y, const char* tag, uint32_t node);
    void channelMark(int x, int y, uint8_t color);
    int pill(int right, int y, const char* s, uint8_t background); // right-aligned, returns its left edge
    int keyCap(int x, int y, const char* key, const char* label, bool on = true);
    void bars(int x, int y, int level, uint8_t on, uint8_t off);
    void title(const char* s, const char* extra = nullptr);
    void statusRight(int from = 0); // battery, clock and phone, as far as they fit right of `from`
    void hints(std::initializer_list<Hint> list);
    void selectRow(int y, int height = ROW);
    void empty(const char* line1, const char* line2 = "");

    static uint8_t badgeColor(uint32_t node);
    void clockText(uint32_t utc, char* out, size_t size); // 19:32, Mon or 3 Dec
    static void ageText(uint32_t seconds, char* out, size_t size);
    uint32_t now() const { return _status.utc; } // 0 = not known yet

    Platform& platform;
    M5Canvas& g;
    ChatStore& chats;
    Prefs prefs;
    Core::Settings settings = {};
    const Core::Status& status() const { return _status; }
    BatteryLog power;
    uint8_t battery() const { return _battery; } // percent
    bool onComputer() const { return _usb; }

private:
    friend class SimAccess;
    void events();
    void refresh();
    void draw();
    void wake();
    void handle(const Key& key);

    std::vector<std::unique_ptr<Screen>> _stack;
    std::vector<std::unique_ptr<Screen>> _closed; // freed once the call into them has returned
    Core::Status _status = {};
    uint32_t _waitForCommand = 0;
    uint32_t _refreshAt = 0, _tickAt = 0, _activeAt = 0, _phoneAt = 0, _hintUntil = 0;
    uint32_t _toastUntil = 0;
    uint32_t _pin = Core::NO_PIN;
    uint32_t _drawnGeneration = 0;
    char _toast[64] = "";
    uint8_t _battery = 0;
    bool _usb = false;
    bool _dirty = true;
    bool _dark = false;
    bool _askedRegion = false;
};

// Line breaking shared by the conversation and the message editor.
struct TextLine { uint16_t start, length; };
size_t wrap(Ui& ui, const char* text, int width, TextLine* lines, size_t max);
int charBytes(const char* s);

// A line of text being edited.
class TextField {
public:
    explicit TextField(size_t maxBytes) : _limit(maxBytes) {}
    bool key(const Key& key); // true when it used the key
    void set(const char* text) { _text = text; _cursor = _text.size(); }
    void insert(const char* text);
    void moveTo(size_t cursor) { _cursor = cursor; }
    const std::string& get() const { return _text; }
    size_t cursor() const { return _cursor; }
    size_t max() const { return _limit; }
private:
    std::string _text;
    size_t _cursor = 0;
    size_t _limit;
};
// Draws the lines around the cursor. Returns how many lines the text has.
/// The bytes from markStart to markEnd are underlined. Returns the number of lines.
size_t drawField(Ui& ui, const TextField& field, int x, int y, int width, int rows, size_t markStart = 0, size_t markEnd = 0);

// Screens, each in the file its name suggests.
std::unique_ptr<Screen> chatsScreen(Ui& ui);
std::unique_ptr<Screen> conversationScreen(Ui& ui, const Chat& chat);
std::unique_ptr<Screen> quickScreen(Ui& ui, std::function<void(const char*)> chosen);
std::unique_ptr<Screen> emojiScreen(Ui& ui, std::function<void(const char*)> chosen);
std::unique_ptr<Screen> nodesScreen(Ui& ui, bool pick);       // pick: choosing who to write to
std::unique_ptr<Screen> nodeScreen(Ui& ui, uint32_t node); // our own number opens ownScreen()
std::unique_ptr<Screen> ownScreen(Ui& ui);
std::unique_ptr<Screen> compassScreen(Ui& ui);
std::unique_ptr<Screen> menuScreen(Ui& ui);
std::unique_ptr<Screen> monitorScreen(Ui& ui);
std::unique_ptr<Screen> statsScreen(Ui& ui);
std::unique_ptr<Screen> settingsScreen(Ui& ui);
std::unique_ptr<Screen> helpScreen(Ui& ui);
std::unique_ptr<Screen> regionScreen(Ui& ui);
std::unique_ptr<Screen> manageScreen(Ui& ui, uint32_t node, const char* name); // settings of another node
std::unique_ptr<Screen> moreSettingsScreen(Ui& ui);
std::unique_ptr<Screen> saveSettingsScreen(Ui& ui);
std::unique_ptr<Screen> loadSettingsScreen(Ui& ui);

struct Option { std::string label; int value; };
std::vector<Option> regionOptions();
std::vector<Option> presetOptions(uint8_t region);
std::unique_ptr<Screen> pickScreen(Ui& ui, const char* title, std::vector<Option> options, int current, std::function<void(int)> chosen);
std::unique_ptr<Screen> editScreen(Ui& ui, const char* title, const char* value, size_t maxBytes, std::function<void(const char*)> done, bool latinOnly = false);
std::unique_ptr<Screen> confirmScreen(Ui& ui, const char* question, const char* detail, std::function<void()> yes);

// A selection in a list that scrolls. `rows` fit on the screen.
struct ListCursor {
    int selected = 0, top = 0;
    bool move(const Key& key, int count, int rows);
    void clamp(int count, int rows);
};

} // namespace Orchid::Lcd
