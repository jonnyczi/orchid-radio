#include "view_details.h"
#include "../ui_engine.h"
#include <algorithm>

namespace Orchid {

using namespace SWSettings;
using Core::FieldKind;

namespace {
void refresh() { UIEngine::getInstance().requestFullRefresh(); }
} // namespace

void ViewDetails::open(uint32_t node) {
    _open = true;
    _node = node;
    _section = -1;
    _rowPage = 0;
    _dialog = Dialog::None;
    _state = {};
    listRows();
}

void ViewDetails::listRows() {
    _rows.clear();
    _indexes.clear();
    if (_section < 0) {
        for (int i = 0; i < Core::sectionCount(); ++i) {
            if (Core::section(i).othersOnly && !_node) continue;
            _rows.push_back({RowKind::Value, Core::section(i).label});
            _indexes.push_back(i);
        }
        return;
    }
    _rows.push_back({RowKind::Info, "Status"});
    _indexes.push_back(0);
    for (int i = 0; const auto* f = Core::field(_section, i); ++i) {
        if ((f->flags & Core::FieldOthers) && !_node) continue;
        _rows.push_back({f->kind == FieldKind::Toggle ? RowKind::Toggle : RowKind::Value, f->label});
        _indexes.push_back(i);
    }
}

void ViewDetails::back() {
    _dialog = Dialog::None;
    _rowPage = 0;
    if (_section < 0) _open = false; // whoever shows this view sees closed()
    _section = -1;
    listRows();
    refresh();
}

void ViewDetails::update() {
    if (!_open || _section < 0) return;
    Core::SectionState now;
    Core::readSection(now);
    if (now.node != _node || now.section != _section || !memcmp(&now, &_state, sizeof(now))) return;
    _state = now;
    if (_dialog == Dialog::None) refresh();
}

std::string ViewDetails::valueText(const Core::Field& f, const Core::FieldValue& v) const {
    if (f.kind == FieldKind::Text || f.kind == FieldKind::Key) {
        if (!*v.text) return "none";
        if (f.flags & Core::FieldSecret) return "***";
        char text[24];
        sanitizeDisplayText(v.text, text, sizeof(text));
        return f.kind == FieldKind::Key ? std::string(text, 8) + "..." : text;
    }
    for (int i = 0; i < f.optionCount; ++i)
        if (f.options[i].value == v.number) return f.options[i].label;
    return std::to_string(v.number);
}

void ViewDetails::draw(M5GFX& gfx) {
    header(gfx, _section < 0 ? (_node ? "REMOTE: MORE SETTINGS" : "MORE SETTINGS") : Core::section(_section).label);
    std::vector<RowRect> rects(_rows.size());
    const int pages = layoutPagedRows(_rows.data(), _rows.size(), _rowPage, rects.data());
    char title[16];
    if (pages > 1) {
        snprintf(title, sizeof(title), "[%d/%d]", _rowPage + 1, pages);
        gfx.setTextSize(2);
        gfx.setTextDatum(textdatum_t::middle_right);
        gfx.drawString(title, 466, viewTop() + VIEW_HEADER_HEIGHT / 2);
    }
    for (size_t i = 0; i < _rows.size(); ++i) {
        if (!rects[i].h) continue;
        if (_section < 0) {
            valueRow(gfx, rects[i], _rows[i].label, "");
        } else if (!i) {
            infoRow(gfx, rects[i], "Status", _state.busy ? "Working..." : *_state.error ? _state.error : *_state.done ? _state.done : _state.ready ? "Ready" : "Not read");
        } else {
            Core::FieldValue v = {};
            const bool known = _state.ready && Core::readField(_indexes[i], v);
            if (known && _rows[i].kind == RowKind::Toggle) toggleRow(gfx, rects[i], _rows[i].label, v.number);
            else valueRow(gfx, rects[i], _rows[i].label, known ? valueText(*Core::field(_section, _indexes[i]), v).c_str() : "--");
        }
    }
    if (_dialog == Dialog::Confirm) {
        confirmModal(gfx, "CONFIRM CHANGE", _node ? "You may lose contact with it.\nChange it anyway?" : "Others may not hear you.\nChange it anyway?");
    } else if (_dialog == Dialog::Select) {
        const auto* f = Core::field(_section, _field);
        const char* labels[OPTIONS_SHOWN];
        const int start = _optionPage * OPTIONS_SHOWN;
        const int count = std::min(OPTIONS_SHOWN, f->optionCount - start);
        int selected = -1;
        for (int i = 0; i < count; ++i) {
            labels[i] = f->options[start + i].label;
            if (f->options[start + i].value == _wanted.number) selected = i;
        }
        selectModal(gfx, f->label, labels, count, selected);
        if (f->optionCount > OPTIONS_SHOWN) {
            snprintf(title, sizeof(title), "[%d/%d]", _optionPage + 1, (f->optionCount + OPTIONS_SHOWN - 1) / OPTIONS_SHOWN);
            gfx.setTextSize(1);
            gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
            gfx.setTextDatum(textdatum_t::middle_right);
            gfx.drawString(title, SEL_X + SEL_W - 14, SEL_TOP + 21);
        }
    }
}

void ViewDetails::send() {
    _dialog = Dialog::None;
    if (Core::changeField(_section, _field, _wanted)) _state.busy = true;
    else snprintf(_state.error, sizeof(_state.error), "%s", "busy, please try again");
    refresh();
}

void ViewDetails::change() {
    if (!(Core::field(_section, _field)->flags & Core::FieldRisky)) return send();
    _dialog = Dialog::Confirm;
    refresh();
}

void ViewDetails::tapped(uint8_t index) {
    const auto* f = Core::field(_section, index);
    if (_state.busy || !Core::readField(index, _wanted)) return;
    _field = index;
    if (f->kind == FieldKind::Toggle) {
        _wanted.number = !_wanted.number;
        change();
    } else if (f->kind == FieldKind::Choice) {
        _optionPage = 0;
        for (int i = 0; i < f->optionCount; ++i)
            if (f->options[i].value == _wanted.number) _optionPage = i / OPTIONS_SHOWN;
        _dialog = Dialog::Select;
        refresh();
    } else {
        const bool number = f->kind == FieldKind::Number;
        UIEngine::getInstance().openKeyboard(number ? std::to_string(_wanted.number) : std::string(_wanted.text), [this, number](const std::string& text) {
            if (!_open || _section < 0) return;
            if (number) {
                char* end;
                _wanted.number = strtol(text.c_str(), &end, 10);
                if (text.empty() || *end) {
                    snprintf(_state.error, sizeof(_state.error), "%s", "please type a number");
                    refresh();
                    return;
                }
            } else {
                snprintf(_wanted.text, sizeof(_wanted.text), "%s", text.c_str());
            }
            change();
        });
    }
}

bool ViewDetails::scrollPage(int8_t direction) {
    if (_dialog == Dialog::Confirm) return true;
    int& page = _dialog == Dialog::Select ? _optionPage : _rowPage;
    const int pages = _dialog == Dialog::Select ? (Core::field(_section, _field)->optionCount + OPTIONS_SHOWN - 1) / OPTIONS_SHOWN
                                                : layoutPagedRows(_rows.data(), _rows.size(), 0);
    const int next = page + (direction > 0 ? 1 : -1);
    if (next < 0 || next >= pages) return true;
    page = next;
    refresh();
    return true;
}

bool ViewDetails::handleTouch(const TouchEvent& ev) {
    if (ev.type == TouchEventType::SwipeUp || ev.type == TouchEventType::SwipeDown)
        return scrollPage(ev.type == TouchEventType::SwipeUp ? 1 : -1);
    if (_dialog != Dialog::None) {
        if (ev.type != TouchEventType::Click) return true;
        if (_dialog == Dialog::Confirm) {
            if (confirmHitOk(ev)) {
                send();
                return true;
            }
            if (!confirmHitCancel(ev) && inConfirmCard(ev)) return true;
        } else {
            const auto* f = Core::field(_section, _field);
            const int start = _optionPage * OPTIONS_SHOWN;
            const int hit = selectModalHit(ev, std::min(OPTIONS_SHOWN, f->optionCount - start));
            if (hit >= 0) {
                _wanted.number = f->options[start + hit].value;
                change();
                return true;
            }
        }
        _dialog = Dialog::None;
        refresh();
        return true;
    }
    if (isEdgeBackSwipe(ev)) {
        back();
        return true;
    }
    if (ev.type != TouchEventType::Click) return false;
    if (ev.y >= viewTop() && ev.y <= viewTop() + VIEW_HEADER_HEIGHT) { // header: one level up
        back();
        return true;
    }
    std::vector<RowRect> rects(_rows.size());
    layoutPagedRows(_rows.data(), _rows.size(), _rowPage, rects.data());
    for (size_t i = 0; i < _rows.size(); ++i) {
        if (!rects[i].h || !inRow(ev, rects[i])) continue;
        if (_section >= 0) {
            if (i) tapped(_indexes[i]);
            return true;
        }
        _section = _indexes[i];
        _rowPage = 0;
        _state = {};
        _state.busy = true;
        Core::openSection(_node, _section);
        listRows();
        refresh();
        return true;
    }
    return true;
}

} // namespace Orchid
