#pragma once

#include "view_base.h"
#include "view_details.h"
#include "../bridge/core.h"

namespace Orchid {

// Settings of another node, read and changed over the radio. Opened from its page in ViewNodes.
class ViewRemote : public ViewBase {
public:
    void open(uint32_t node);
    bool closed() const { return _node == 0; }

    void onExit() override;
    void draw(M5GFX& gfx) override;
    bool handleTouch(const TouchEvent& ev) override;
    bool hasModal() const override { return _dialog != Dialog::None || (!_details.closed() && _details.hasModal()); }
    void update() override;
    bool scrollPage(int8_t direction) override;

private:
    enum class Page : uint8_t { Main, Channels };
    enum class Dialog : uint8_t { None, Select, Confirm };
    enum class Pick : uint8_t { Role, Region, Preset, HopLimit, TxPower, Channel, OwnChannel };
    static constexpr int MAX_OPTIONS = 40;

    uint32_t _node = 0;
    ViewDetails _details; // on top while it is open
    Core::Remote _state = {};   // as last read
    Core::Remote _wanted = {};  // with the change that is waiting for confirmation
    Core::RemoteSet _change = Core::RemoteSet::Name;
    uint8_t _channel = 0;
    Page _page = Page::Main;
    int _rowPage = 0;
    Dialog _dialog = Dialog::None;
    const char* _message = "";

    Pick _pick = Pick::Role;
    char _labels[MAX_OPTIONS][24] = {};
    int _values[MAX_OPTIONS] = {};
    int _options = 0;
    int _selected = -1;
    int _optionPage = 0;

    bool needsHelp() const { return !_state.busy && !_state.have && _state.error[0]; }
    void drawHelp(M5GFX& gfx);
    void drawMain(M5GFX& gfx);
    void drawChannels(M5GFX& gfx);
    void statusText(char* out, size_t cap) const;
    void openPick(Pick pick);
    void addOption(int value, bool selected, const char* label);
    void picked(int value);
    void confirm(Core::RemoteSet change, const char* message);
    void send(Core::RemoteSet change);
    void editName(bool shortName);
    void renameChannel();
    void back();
};

} // namespace Orchid
