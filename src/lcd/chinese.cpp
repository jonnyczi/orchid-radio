#include "lcd/chinese.h"
#include <algorithm>
#include <string.h>

namespace Orchid::Lcd {

namespace {
constexpr int PER_PAGE = 9;

/// Where the page with this choice starts, and the start of the next one. Wide words make short pages.
std::pair<int, int> page(const std::vector<Ime::Word>& words, int choice) {
    int first = 0, x = 4;
    for (int i = 0; i < (int)words.size(); ++i) {
        const int width = 11 + 16 * words[i].length;
        if (i > first && (x + width > WIDTH || i - first >= PER_PAGE)) {
            if (choice < i) return {first, i};
            first = i;
            x = 4;
        }
        x += width;
    }
    return {first, (int)words.size()};
}

const char* punctuation(char key) {
    switch (key) {
    case '<': return "，";
    case '>': return "。";
    case '?': return "？";
    case '!': return "！";
    case ':': return "：";
    case '\'': return "、";
    case '(': return "（";
    case ')': return "）";
    case '[': return "「";
    case ']': return "」";
    default: return nullptr;
    }
}
} // namespace

void ChineseTyping::finish() {
    _choosing = false;
    _field.insert(_composer.take().c_str());
}

bool ChineseTyping::chooseKey(const Key& key) {
    const auto words = _composer.candidates();
    const auto [first, next] = page(words, _choice);
    int chosen = -1;
    if (isLeft(key)) _choice = std::max(0, _choice - 1);
    else if (isRight(key)) _choice = std::min((int)words.size() - 1, _choice + 1);
    else if (key.code == KeyCode::Up || key.ch == ';') _choice = first ? page(words, first - 1).first : 0;
    else if (key.code == KeyCode::Down || key.ch == '.') _choice = next < (int)words.size() ? next : _choice;
    else if (key.code == KeyCode::Enter) chosen = _choice;
    else if (key.code == KeyCode::Char && key.ch >= '1' && key.ch <= '9') chosen = first + key.ch - '1' < next ? first + key.ch - '1' : -1;
    else if (key.code == KeyCode::Esc || key.code == KeyCode::Backspace || key.ch == ' ') _choosing = false;
    if (chosen >= 0 && chosen < (int)words.size()) {
        _composer.choose(words[chosen]);
        _choosing = false;
    }
    return true;
}

bool ChineseTyping::key(const Key& key) {
    const bool letter = key.code == KeyCode::Char;
    if (letter && key.fn && key.ch == ' ') {
        finish();
        _ui.prefs.chinese = !_ui.prefs.chinese;
        _ui.savePrefs();
        return true;
    }
    if (!on()) return false;
    if (_choosing && !key.fn) return chooseKey(key);
    if (_choosing && !letter) return chooseKey(key); // the arrows
    if (letter && key.fn && (key.ch | 0x20) == 'k') {
        _choosing = false;
        _guide = !_guide;
        return true;
    }
    if (letter && !key.fn) {
        const bool symbol = Ime::Composer::symbol(key.ch) && !(key.ch >= 'A' && key.ch <= 'Z');
        if (key.ch == ' ' && _composer.sound().empty()) {
            if (_composer.empty()) return false;
            _choosing = true;
            _choice = 0;
            return true;
        }
        if (symbol || key.ch == ' ') {
            if (_field.get().size() + _composer.text().size() + 3 > _field.max()) {
                _ui.toast("No room for more text");
                return true;
            }
            _composer.type(key.ch);
            _field.insert(_composer.overflow().c_str());
            return true;
        }
        finish();
        const char* mark = punctuation(key.ch);
        if (mark) _field.insert(mark);
        return mark != nullptr; // anything else goes in as it is
    }
    if (_composer.empty()) {
        if (key.code != KeyCode::Esc || !_guide) return false;
        _guide = false;
        return true;
    }
    switch (key.code) {
    case KeyCode::Enter: finish(); return true;
    case KeyCode::Esc: _composer.clear(); return true;
    case KeyCode::Backspace: _composer.erase(); return true;
    case KeyCode::Left: _composer.move(-1); return true;
    case KeyCode::Right: _composer.move(1); return true;
    case KeyCode::Down:
        _choosing = _composer.sound().empty();
        _choice = 0;
        return true;
    case KeyCode::Up:
    case KeyCode::Delete: return true;
    default: finish(); return false; // Tab and shortcuts lose nothing
    }
}

TextField ChineseTyping::shown() const {
    TextField all(SIZE_MAX);
    std::string text = _composer.text();
    text.insert(_composer.cursor(), _composer.sound());
    all.set(_field.get().c_str());
    all.moveTo(_field.cursor());
    all.insert(text.c_str());
    all.moveTo(_field.cursor() + _composer.cursor() + _composer.sound().size());
    return all;
}

size_t ChineseTyping::lines(int width) const {
    TextLine lines[14];
    return wrap(_ui, shown().get().c_str(), width, lines, 14);
}

size_t ChineseTyping::draw(int x, int y, int width, int rows) const {
    const size_t start = _field.cursor();
    return drawField(_ui, shown(), x, y, width, rows, start, start + _composer.text().size() + _composer.sound().size());
}

void ChineseTyping::drawChoices(int y) const {
    const auto words = _composer.candidates();
    const auto [first, next] = page(words, _choice);
    _ui.g.fillRect(0, y, WIDTH, CHOICES, Panel);
    int x = 4;
    for (int i = first; i < next; ++i) {
        const bool selected = i == _choice;
        const int width = 11 + 16 * words[i].length;
        const char number[2] = {(char)('1' + i - first), 0};
        if (selected) _ui.g.fillRoundRect(x - 2, y + 1, width - 1, CHOICES - 2, 3, Select);
        _ui.small(x, y + 4, number, selected ? Bg : Accent);
        _ui.text(x + 7, y + 2, Ime::toUtf8(words[i].text, words[i].length).c_str(), selected ? Bg : Ink);
        x += width;
    }
}

void ChineseTyping::drawGuide(int top) const {
    static const char* const ROWS[] = {"1234567890-", "qwertyuiop", "asdfghjkl;", "zxcvbnm,./"};
    auto& g = _ui.g;
    g.fillRect(0, top, WIDTH, GUIDE, Bg);
    for (int row = 0; row < 4; ++row) {
        for (int i = 0; ROWS[row][i]; ++i) {
            const char key = ROWS[row][i];
            const int x = 3 + i * 21 + (row ? 4 + row * 3 : 0), y = top + 1 + row * 21;
            g.fillRoundRect(x, y, 20, 20, 3, Panel);
            const char label[2] = {(char)(key >= 'a' && key <= 'z' ? key - 32 : key), 0};
            g.setFont(&lgfx::fonts::TomThumb);
            g.setTextColor(Accent);
            g.drawString(label, x + 2, y + 2);
            // The tone marks of the font are too small to tell apart.
            const int a = x + 8, b = y + 8;
            for (int thick = 0; thick < 2; ++thick) {
                if (key == '6') g.drawLine(a, b + 5 + thick, a + 6, b + thick, Orange);
                if (key == '4') g.drawLine(a, b + thick, a + 6, b + 5 + thick, Orange);
                if (key == '3') {
                    g.drawLine(a, b + thick, a + 4, b + 4 + thick, Orange);
                    g.drawLine(a + 4, b + 4 + thick, a + 8, b + thick, Orange);
                }
            }
            if (key == '7') g.fillCircle(a + 3, b + 3, 2, Orange);
            if (!strchr("3467", key))
                _ui.text(x + 5, y + 3, Ime::Composer::symbol(key), strchr("ujm", key) ? Lime : strchr("8ik,9ol.0p;/-", key) ? Blue : Ink);
        }
    }
}

void ChineseTyping::hints(const char* enter) const {
    if (_choosing) _ui.hints({{"1-9", "CHOOSE"}, {"ARROWS", "MOVE"}, {"ESC", "BACK"}});
    else if (!_composer.sound().empty()) _ui.hints({{"SPACE", "TONE 1"}, {"3 4 6 7", "TONES"}, {"FN+K", "KEYS"}});
    else if (composing()) _ui.hints({{"ENTER", "OK"}, {"SPACE", "OTHER WORDS"}, {"FN+K", "KEYS"}});
    else _ui.hints({{*enter ? "ENTER" : "ESC", *enter ? enter : "BACK"}, {"FN+K", "KEYS"}, {"FN+SPACE", "ENGLISH"}});
}

} // namespace Orchid::Lcd
