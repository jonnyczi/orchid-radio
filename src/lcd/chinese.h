#pragma once
// Zhuyin typing on top of a TextField, for keyboards with only Latin letters on the keys.
#include "ime/composer.h"
#include "lcd/ui.h"

namespace Orchid::Lcd {

class ChineseTyping {
public:
    static constexpr int GUIDE = 84, CHOICES = 21; // heights in pixels

    ChineseTyping(Ui& ui, TextField& field) : _ui(ui), _field(field) {}

    bool key(const Key& key); // before the screen and the field; true when it used the key
    void finish();            // moves what is being composed into the field

    bool on() const { return _ui.prefs.chinese; }
    bool composing() const { return !_composer.empty(); }
    bool choosing() const { return _choosing; }
    bool guide() const { return on() && _guide; }

    size_t draw(int x, int y, int width, int rows) const; // like drawField, with the composed text in place
    size_t lines(int width) const;
    void drawGuide(int y) const;
    void drawChoices(int y) const;
    void hints(const char* enter) const;

private:
    Ui& _ui;
    TextField& _field;
    Ime::Composer _composer;
    bool _guide = false, _choosing = false;
    int _choice = 0;

    TextField shown() const;
    bool chooseKey(const Key& key);
};

} // namespace Orchid::Lcd
