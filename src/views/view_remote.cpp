#include "view_remote.h"
#include "node_labels.h"
#include "settings_widgets.h"
#include "../mesh_service.h"
#include "../ui_engine.h"
#include <algorithm>
#include <mbedtls/base64.h>

namespace Orchid {

using namespace SWSettings;
using Core::RemoteSet;

namespace {

enum MainRow { RowStatus, RowLong, RowShort, RowRole, RowRegion, RowPreset, RowHops, RowPower, RowChannels, RowMore, RowRestart,
               RowRefresh, RowFirmware, MAIN_ROWS };
const RowDef MAIN[MAIN_ROWS] = {
    {RowKind::Info, "Status"},      {RowKind::Value, "Long name"},  {RowKind::Value, "Short name"},
    {RowKind::Value, "Role"},       {RowKind::Value, "Region"},     {RowKind::Value, "Modem preset"},
    {RowKind::Value, "Hop limit"},  {RowKind::Value, "TX power"},   {RowKind::Value, "Channels"},
    {RowKind::Value, "More settings"}, {RowKind::Action, "Restart it"}, {RowKind::Action, "Read again"}, {RowKind::Info, "Firmware"},
};
constexpr int CHANNEL_ROWS = Core::MAX_CHANNELS + 1; // status first
const RowDef CHANNELS[CHANNEL_ROWS] = {
    {RowKind::Info, "Status"}, {RowKind::Value, "1"}, {RowKind::Value, "2"}, {RowKind::Value, "3"}, {RowKind::Value, "4"},
    {RowKind::Value, "5"},     {RowKind::Value, "6"}, {RowKind::Value, "7"}, {RowKind::Value, "8"},
};
constexpr int OPTIONS_SHOWN = 8;
enum ChannelAction { ChannelRename, ChannelCopy, ChannelOff };

void refresh() { UIEngine::getInstance().requestFullRefresh(); }

template <size_t N> void copyText(char (&dst)[N], const std::string& src) {
    size_t len = std::min(src.size(), N - 1);
    while (len < src.size() && len && ((uint8_t)src[len] & 0xC0) == 0x80) --len; // no half characters
    memcpy(dst, src.data(), len);
    dst[len] = '\0';
}

} // namespace

// ---------------------------------------------------------------- state

void ViewRemote::open(uint32_t node) {
    _node = node;
    _state = {};
    _state.node = node;
    _state.busy = true;
    _page = Page::Main;
    _rowPage = 0;
    _dialog = Dialog::None;
    Core::openRemote(node);
}

void ViewRemote::onExit() {
    _node = 0;
    _dialog = Dialog::None;
    _details.onExit();
    Core::openRemote(0); // forget its settings and session key
}

void ViewRemote::back() {
    _dialog = Dialog::None;
    _rowPage = 0;
    if (_page == Page::Channels) _page = Page::Main;
    else _node = 0; // ViewNodes sees closed() and leaves
    refresh();
}

void ViewRemote::update() {
    _details.update();
    Core::Remote now;
    Core::readRemote(now);
    if (now.node != _node || !memcmp(&now, &_state, sizeof(now))) return; // not opened yet, or no news
    // Reading takes one radio round trip per section: repaint when it settles, not at every step.
    const bool settled = !now.busy || strcmp(now.error, _state.error);
    _state = now;
    if (settled && _dialog == Dialog::None && _details.closed()) refresh();
}

void ViewRemote::send(RemoteSet change) {
    _state.busy = true;
    _state.error[0] = _state.done[0] = '\0';
    Core::changeRemote(_wanted, change, _channel);
    refresh();
}

void ViewRemote::confirm(RemoteSet change, const char* message) {
    _change = change;
    _message = message;
    _dialog = Dialog::Confirm;
    refresh();
}

// ---------------------------------------------------------------- drawing

void ViewRemote::statusText(char* out, size_t cap) const {
    if (_state.busy) snprintf(out, cap, "Working...");
    else if (_state.error[0]) snprintf(out, cap, "%s", _state.error);
    else if (_state.done[0]) snprintf(out, cap, "%s", _state.done);
    else snprintf(out, cap, "Ready");
}

void ViewRemote::drawHelp(M5GFX& gfx) {
    char status[48];
    statusText(status, sizeof(status));
    infoRow(gfx, {viewBodyTop(), ROW_H}, "Status", status);

    static const char* const lines[] = {
        "The other node must list this device",
        "as an administrator:",
        "1 In the Meshtastic app, connect to",
        "  this device and open Security.",
        "2 Copy its public key (shown below).",
        "3 Connect the app to the other node",
        "  and add it as an admin key.",
        "4 Come back here and read again.",
    };
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::top_left);
    gfx.setTextSize(2);
    int y = viewBodyTop() + ROW_H + 14;
    for (const char* line : lines) {
        gfx.drawString(line, CONTENT_X + 4, y);
        y += 24;
    }
    char key[48] = "";
    size_t size = 0;
    if (const uint8_t* bytes = MeshService::getInstance().getPublicKey())
        mbedtls_base64_encode((unsigned char*)key, sizeof(key), &size, bytes, 32);
    key[size] = '\0';
    y += 8;
    if (size) {
        gfx.drawString(String(key).substring(0, 22), CONTENT_X + 190, y + 40);
        gfx.drawString(String(key).substring(22), CONTENT_X + 190, y + 66);
        gfx.qrcode(key, CONTENT_X + 4, y, 170, 3);
    }
    actionRow(gfx, {viewBottom() - 2 * (ROW_H + GAP), ROW_H}, "Read again");
    actionRow(gfx, {viewBottom() - (ROW_H + GAP), ROW_H}, "Back");
}

void ViewRemote::drawMain(M5GFX& gfx) {
    RowRect rects[MAIN_ROWS];
    const int pages = layoutPagedRows(MAIN, MAIN_ROWS, _rowPage, rects);
    char text[48];
    snprintf(text, sizeof(text), "[%d/%d]", _rowPage + 1, pages);
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(text, 466, viewTop() + VIEW_HEADER_HEIGHT / 2);
    const bool owner = _state.have & Core::HaveOwner, lora = _state.have & Core::HaveLora;
    for (int i = 0; i < MAIN_ROWS; ++i) {
        if (!rects[i].h) continue;
        snprintf(text, sizeof(text), "--");
        switch (i) {
            case RowStatus: statusText(text, sizeof(text)); break;
            case RowLong: if (owner) sanitizeDisplayText(_state.longName, text, sizeof(text)); break;
            case RowShort: if (owner) sanitizeDisplayText(_state.shortName, text, sizeof(text)); break;
            case RowRole: if (_state.have & Core::HaveDevice) roleLabel(_state.role, text, sizeof(text)); break;
            case RowRegion: if (lora) snprintf(text, sizeof(text), "%s", Core::regionName(_state.region)); break;
            case RowPreset:
                if (lora) snprintf(text, sizeof(text), "%s", _state.usePreset ? Core::presetName(_state.preset, false) : "Custom");
                break;
            case RowHops: if (lora) snprintf(text, sizeof(text), "%u", _state.hopLimit); break;
            case RowPower:
                if (lora && _state.txPower) snprintf(text, sizeof(text), "%d dBm", _state.txPower);
                else if (lora) snprintf(text, sizeof(text), "Maximum");
                break;
            case RowChannels:
            case RowMore: snprintf(text, sizeof(text), "View"); break;
            case RowFirmware: if (_state.have & Core::HaveMetadata) sanitizeDisplayText(_state.firmware, text, sizeof(text)); break;
        }
        if (MAIN[i].kind == RowKind::Info) infoRow(gfx, rects[i], MAIN[i].label, text);
        else if (MAIN[i].kind == RowKind::Action) actionRow(gfx, rects[i], MAIN[i].label);
        else valueRow(gfx, rects[i], MAIN[i].label, text);
    }
}

void ViewRemote::drawChannels(M5GFX& gfx) {
    RowRect rects[CHANNEL_ROWS];
    layoutPagedRows(CHANNELS, CHANNEL_ROWS, _rowPage, rects);
    char text[48];
    statusText(text, sizeof(text));
    if (rects[0].h) infoRow(gfx, rects[0], "Status", text);
    for (int i = 0; i < (int)Core::MAX_CHANNELS; ++i) {
        const RowRect& r = rects[i + 1];
        if (!r.h) continue;
        const auto& c = _state.channels[i];
        if (!(_state.channelsHave & (1 << i))) snprintf(text, sizeof(text), "--");
        else if (!c.enabled) snprintf(text, sizeof(text), "(off)");
        else {
            char name[20];
            sanitizeDisplayText(c.label, name, sizeof(name));
            snprintf(text, sizeof(text), "%s%s", name, c.pskLen ? "" : " (open)");
        }
        valueRow(gfx, r, i ? CHANNELS[i + 1].label : "1 (primary)", text);
    }
}

void ViewRemote::draw(M5GFX& gfx) {
    if (!_details.closed()) return _details.draw(gfx);
    const MeshNode* node = MeshService::getInstance().findNode(_node);
    char name[12], title[40];
    sanitizeDisplayText(node ? node->shortName : "", name, sizeof(name));
    snprintf(title, sizeof(title), "REMOTE: %s%s", name, _page == Page::Channels ? " CHANNELS" : "");
    header(gfx, title);
    if (needsHelp()) drawHelp(gfx);
    else if (_page == Page::Channels) drawChannels(gfx);
    else drawMain(gfx);

    if (_dialog == Dialog::Confirm) {
        confirmModal(gfx, "CONFIRM CHANGE", _message);
    } else if (_dialog == Dialog::Select) {
        static const char* const titles[] = {"ROLE", "REGION", "MODEM PRESET", "HOP LIMIT", "TX POWER", "CHANNEL", "COPY WHICH CHANNEL?"};
        const char* labels[OPTIONS_SHOWN];
        const int start = _optionPage * OPTIONS_SHOWN;
        const int count = std::min(OPTIONS_SHOWN, _options - start);
        for (int i = 0; i < count; ++i) labels[i] = _labels[start + i];
        selectModal(gfx, titles[(int)_pick], labels, count, _selected - start);
        if (_options > OPTIONS_SHOWN) {
            snprintf(title, sizeof(title), "[%d/%d]", _optionPage + 1, (_options + OPTIONS_SHOWN - 1) / OPTIONS_SHOWN);
            gfx.setTextSize(1);
            gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
            gfx.setTextDatum(textdatum_t::middle_right);
            gfx.drawString(title, SEL_X + SEL_W - 14, SEL_TOP + 21);
        }
    }
}

// ---------------------------------------------------------------- editing

void ViewRemote::addOption(int value, bool selected, const char* label) {
    if (_options == MAX_OPTIONS) return;
    if (selected) _selected = _options;
    snprintf(_labels[_options], sizeof(_labels[0]), "%s", label);
    _values[_options++] = value;
}

void ViewRemote::openPick(Pick pick) {
    _pick = pick;
    _options = 0;
    _selected = -1;
    char text[24];
    switch (pick) {
        case Pick::Role:
            // Those that make sense for an ordinary node; 3 and 4 are retired.
            for (const int role : {0, 1, 2, 11, 12, 5, 6, 8}) addOption(role, role == _state.role, roleName(role));
            break;
        case Pick::Region:
            for (const auto& region : Core::regions()) addOption(region.code, region.code == _state.region, region.name);
            break;
        case Pick::Preset:
            for (int preset = 0; preset < 32; ++preset)
                if (Core::presetAllowed(_state.region, preset))
                    addOption(preset, _state.usePreset && preset == _state.preset, Core::presetName(preset, false));
            break;
        case Pick::HopLimit:
            for (int hops = 1; hops <= 7; ++hops) {
                snprintf(text, sizeof(text), "%d", hops);
                addOption(hops, hops == _state.hopLimit, text);
            }
            break;
        case Pick::TxPower:
            for (const int power : {0, 5, 10, 14, 17, 20, 22, 27}) {
                snprintf(text, sizeof(text), power ? "%d dBm" : "Maximum allowed", power);
                addOption(power, power == _state.txPower, text);
            }
            break;
        case Pick::Channel:
            if (_state.channels[_channel].enabled) addOption(ChannelRename, false, "Rename it");
            addOption(ChannelCopy, false, "Copy one of mine here");
            if (_channel && _state.channels[_channel].enabled) addOption(ChannelOff, false, "Turn it off");
            break;
        case Pick::OwnChannel: {
            Core::Settings own;
            Core::readSettings(own);
            for (int i = 0; i < (int)Core::MAX_CHANNELS; ++i) {
                if (!own.channels[i].enabled) continue;
                sanitizeDisplayText(own.channels[i].label, text, sizeof(text));
                addOption(i, false, text);
            }
            break;
        }
    }
    _optionPage = _selected < 0 ? 0 : _selected / OPTIONS_SHOWN;
    _dialog = Dialog::Select;
    refresh();
}

void ViewRemote::picked(int value) {
    static const char* const LOSE_CONTACT = "You may lose contact with it.\nChange it anyway?";
    _dialog = Dialog::None;
    if (_pick != Pick::OwnChannel) _wanted = _state;
    auto& channel = _wanted.channels[_channel];
    switch (_pick) {
        case Pick::Role: _wanted.role = value; send(RemoteSet::Role); break;
        case Pick::Region: _wanted.region = value; confirm(RemoteSet::Region, LOSE_CONTACT); break;
        case Pick::Preset: _wanted.preset = value; confirm(RemoteSet::Preset, LOSE_CONTACT); break;
        case Pick::HopLimit: _wanted.hopLimit = value; send(RemoteSet::HopLimit); break;
        case Pick::TxPower: _wanted.txPower = value; confirm(RemoteSet::TxPower, "Less power can lose contact.\nChange it?"); break;
        case Pick::Channel:
            if (value == ChannelRename) {
                renameChannel();
            } else if (value == ChannelCopy) {
                openPick(Pick::OwnChannel);
            } else {
                channel.enabled = false;
                confirm(RemoteSet::Channel, "Turn off this channel\non the other node?");
            }
            break;
        case Pick::OwnChannel: {
            Core::Settings own;
            Core::readSettings(own);
            const uint8_t bits = channel.positionBits; // what it shares stays its own choice
            channel = own.channels[value];
            channel.enabled = true;
            channel.primary = _channel == 0;
            channel.positionBits = bits;
            confirm(RemoteSet::Channel, _channel ? "Send this channel and its key\nto the other node?" : LOSE_CONTACT);
            break;
        }
    }
}

void ViewRemote::editName(bool shortName) {
    UIEngine::getInstance().openKeyboard(shortName ? _state.shortName : _state.longName, [this, shortName](const std::string& text) {
        if (!_node || text.empty()) return;
        _wanted = _state;
        if (shortName) {
            char four[5]; // official limit: 4 bytes
            copyText(four, text);
            copyText(_wanted.shortName, four);
        } else {
            copyText(_wanted.longName, text);
        }
        send(RemoteSet::Name);
    });
}

void ViewRemote::renameChannel() {
    UIEngine::getInstance().openKeyboard(_state.channels[_channel].name, [this](const std::string& text) {
        if (!_node) return;
        _wanted = _state;
        char name[12]; // official limit: 11 characters
        copyText(name, text);
        copyText(_wanted.channels[_channel].name, name);
        confirm(RemoteSet::Channel, "Others must use the same name.\nRename this channel?");
    });
}

// ---------------------------------------------------------------- touch

bool ViewRemote::scrollPage(int8_t direction) {
    if (!_details.closed()) return _details.scrollPage(direction);
    if (_dialog == Dialog::Confirm) return true;
    int& page = _dialog == Dialog::Select ? _optionPage : _rowPage;
    const int pages = _dialog == Dialog::Select ? (_options + OPTIONS_SHOWN - 1) / OPTIONS_SHOWN
                      : needsHelp()             ? 1
                      : _page == Page::Main     ? layoutPagedRows(MAIN, MAIN_ROWS, 0)
                                                : layoutPagedRows(CHANNELS, CHANNEL_ROWS, 0);
    const int next = page + (direction > 0 ? 1 : -1);
    if (next < 0 || next >= pages) return true;
    page = next;
    refresh();
    return true;
}

bool ViewRemote::handleTouch(const TouchEvent& ev) {
    if (!_details.closed()) return _details.handleTouch(ev);
    if (ev.type == TouchEventType::SwipeUp || ev.type == TouchEventType::SwipeDown)
        return scrollPage(ev.type == TouchEventType::SwipeUp ? 1 : -1);

    if (_dialog == Dialog::Confirm) {
        if (ev.type != TouchEventType::Click) return true;
        if (confirmHitOk(ev)) {
            _dialog = Dialog::None;
            send(_change);
        } else if (confirmHitCancel(ev) || !inConfirmCard(ev)) {
            _dialog = Dialog::None;
            refresh();
        }
        return true;
    }
    if (_dialog == Dialog::Select) {
        if (ev.type != TouchEventType::Click) return true;
        const int start = _optionPage * OPTIONS_SHOWN;
        const int hit = selectModalHit(ev, std::min(OPTIONS_SHOWN, _options - start));
        if (hit >= 0) {
            picked(_values[start + hit]);
        } else {
            _dialog = Dialog::None;
            refresh();
        }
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
    if (needsHelp()) {
        if (inRow(ev, {viewBottom() - 2 * (ROW_H + GAP), ROW_H})) open(_node), refresh();
        else if (inRow(ev, {viewBottom() - (ROW_H + GAP), ROW_H})) back();
        return true;
    }
    if (_state.busy) return true; // one thing at a time: the answer may change what is on screen

    if (_page == Page::Channels) {
        RowRect rects[CHANNEL_ROWS];
        layoutPagedRows(CHANNELS, CHANNEL_ROWS, _rowPage, rects);
        for (int i = 0; i < (int)Core::MAX_CHANNELS; ++i) {
            if (!rects[i + 1].h || !inRow(ev, rects[i + 1]) || !(_state.channelsHave & (1 << i))) continue;
            _channel = i;
            openPick(Pick::Channel);
        }
        return true;
    }

    RowRect rects[MAIN_ROWS];
    layoutPagedRows(MAIN, MAIN_ROWS, _rowPage, rects);
    int row = -1;
    for (int i = 0; i < MAIN_ROWS; ++i)
        if (rects[i].h && inRow(ev, rects[i])) row = i;
    const bool owner = _state.have & Core::HaveOwner, lora = _state.have & Core::HaveLora;
    _channel = 0;
    switch (row) {
        case RowLong: if (owner) editName(false); break;
        case RowShort: if (owner) editName(true); break;
        case RowRole: if (_state.have & Core::HaveDevice) openPick(Pick::Role); break;
        case RowRegion: if (lora) openPick(Pick::Region); break;
        case RowPreset: if (lora) openPick(Pick::Preset); break;
        case RowHops: if (lora) openPick(Pick::HopLimit); break;
        case RowPower: if (lora) openPick(Pick::TxPower); break;
        case RowChannels:
            _page = Page::Channels;
            _rowPage = 0;
            if (_state.channelsHave != 0xFF) {
                _state.busy = true;
                Core::readRemoteChannels();
            }
            refresh();
            break;
        case RowMore:
            if (!_state.have) break;
            _details.open(_node);
            refresh();
            break;
        case RowRestart:
            _wanted = _state;
            confirm(RemoteSet::Reboot, "Restart the other node?");
            break;
        case RowRefresh:
            open(_node);
            refresh();
            break;
        default: break;
    }
    return true;
}

} // namespace Orchid
