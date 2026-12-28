#pragma once

#include "view_base.h"
#include "settings_widgets.h"
#include "../bridge/core.h"
#include <string>
#include <vector>

namespace Orchid {

// The detailed settings of this device or of another node, drawn from the shared list in the bridge.
// Shown inside the settings screen and inside ViewRemote.
class ViewDetails : public ViewBase {
public:
    void open(uint32_t node); // 0 = this device
    bool closed() const { return !_open; }

    void onExit() override { _open = false; }
    void draw(M5GFX& gfx) override;
    bool handleTouch(const TouchEvent& ev) override;
    bool hasModal() const override { return _dialog != Dialog::None; }
    void update() override;
    bool scrollPage(int8_t direction) override;

private:
    enum class Dialog : uint8_t { None, Select, Confirm };
    static constexpr int OPTIONS_SHOWN = 8;

    bool _open = false;
    uint32_t _node = 0;
    int _section = -1; // -1 = the list of sections
    int _rowPage = 0;
    Core::SectionState _state = {};
    Dialog _dialog = Dialog::None;
    int _optionPage = 0;
    uint8_t _field = 0;
    Core::FieldValue _wanted = {};

    std::vector<SWSettings::RowDef> _rows;
    std::vector<uint8_t> _indexes; // of the section or setting on each row

    void listRows();
    void back();
    void tapped(uint8_t index);
    void change();
    void send();
    std::string valueText(const Core::Field& field, const Core::FieldValue& value) const;
};

} // namespace Orchid
