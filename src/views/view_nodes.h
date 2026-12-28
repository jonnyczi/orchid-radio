#pragma once

#include "view_base.h"
#include "view_remote.h"
#include "../mesh_service.h"
#include <string>
#include <vector>

namespace Orchid {

// The node list, the page of one node, and what can be done with it.
class ViewNodes : public ViewBase {
public:
    ViewNodes() = default;
    ~ViewNodes() override = default;

    void onEnter() override;
    void onExit() override;
    void draw(M5GFX& gfx) override;
    bool handleTouch(const TouchEvent& ev) override;
    bool hasModal() const override;
    void update() override;
    bool scrollPage(int8_t direction) override;
    bool resetToRoot() override;

private:
    enum class Page : uint8_t { List, Node, Remote };
    enum class Dialog : uint8_t { None, Sort, Filter, Ignore, Remove, Traceroute };
    enum class Sort : uint8_t { Heard, Name, Distance, Hops, Signal, Battery };
    enum class Filter : uint8_t { All, Favorites, Direct, Position, Key, Ignored };
    enum class Act : uint8_t {
        Message, Map, Traceroute, Info, Position, Telemetry, Favorite, Mute, Verify, Remote, Ignore, Remove, Back
    };
    struct Button { Act act; const char* label; bool enabled; int x, y, w; };

    Page _page = Page::List;
    Dialog _dialog = Dialog::None;
    Sort _sort = Sort::Heard;
    Filter _filter = Filter::All;
    std::string _search;
    int _listPage = 1;
    std::vector<uint32_t> _shown;   // node of each card on screen: the order can change before a tap
    uint32_t _node = 0;
    uint32_t _drawnState = 0;       // what the node page showed, to repaint only on a change
    uint32_t _tracerouteStarted = 0;
    uint32_t _tracerouteLastSeen = 0;
    ViewRemote _remote;

    std::vector<const MeshNode*> visibleNodes() const;
    int pageCount(size_t nodes) const;
    void clampListPage(size_t nodes);
    uint32_t nodeState() const;
    std::vector<Button> buttons(const MeshNode& node) const;
    void openPage(Page page);
    void openDialog(Dialog dialog);
    void run(Act act);
    void drawList(M5GFX& gfx);
    void drawCard(M5GFX& gfx, const MeshNode& node, int y);
    void drawNodePage(M5GFX& gfx, const MeshNode& node);
    void drawTraceroutePanel(M5GFX& gfx);
    bool handleDialogTouch(const TouchEvent& ev);
    static void drawPadlock(M5GFX& gfx, int x, int y, bool locked);
};

} // namespace Orchid
