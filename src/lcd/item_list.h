#pragma once
// A list of settings: a label, its value, and what Enter does.
#include "lcd/ui.h"
#include <algorithm>

namespace Orchid::Lcd {

struct Item {
    std::string label, value;
    std::function<void()> open;
};

class ItemList : public Screen {
protected:
    static constexpr int ROWS = 6;
    ListCursor _cursor;
    std::vector<Item> _items;
    virtual const char* name() const = 0;
    virtual void build() = 0;

public:
    using Screen::Screen;

    void shown() override { build(); }

    void draw() override {
        build(); // values may have changed from the app
        ui.title(name());
        _cursor.clamp(_items.size(), ROWS);
        for (int i = 0; i < ROWS && _cursor.top + i < (int)_items.size(); ++i) {
            const Item& item = _items[_cursor.top + i];
            const bool sel = _cursor.top + i == _cursor.selected;
            const int y = TOP + 1 + i * ROW;
            if (sel) ui.selectRow(y);
            const int x = ui.text(4, y, item.label.c_str(), sel ? Bg : Ink);
            const int w = std::min(ui.textWidth(item.value.c_str()), WIDTH - 16 - x);
            ui.text(WIDTH - 6 - w, y, item.value.c_str(), sel ? Bg : Dim, w);
        }
        if ((int)_items.size() > ROWS) {
            const int h = ROWS * ROW * ROWS / _items.size();
            ui.g.fillRect(WIDTH - 2, TOP + 1 + (ROWS * ROW - h) * _cursor.top / ((int)_items.size() - ROWS), 2, h, Accent);
        }
        ui.hints({{"ENTER", "CHANGE"}, {"ESC", "BACK"}});
    }

    bool key(const Key& key) override {
        if (_cursor.move(key, _items.size(), ROWS)) return true;
        if (key.code != KeyCode::Enter || _items.empty()) return false;
        if (const auto open = _items[_cursor.selected].open) open();
        return true;
    }
};

} // namespace Orchid::Lcd
