#include "view_nodes.h"
#include "node_labels.h"
#include "settings_widgets.h"
#include "view_chat.h"
#include "view_map.h"
#include "../bsp_papermono.h"
#include "../ui_engine.h"
#include "../epd_driver.h"
#include <algorithm>
#include <climits>

namespace Orchid {

static void batteryText(char* out, size_t size, uint8_t battery) {
    if (battery > 100) snprintf(out, size, "plugged in");
    else if (battery) snprintf(out, size, "%u%%", (unsigned)battery);
    else snprintf(out, size, "--");
}

using namespace SWSettings;

static constexpr int NODE_CARD_H = 80;
static constexpr int TOOL_H = 44;
static constexpr int TOOL_GAP = 8;
static constexpr int TOOL_W = (CONTENT_W - 2 * TOOL_GAP) / 3;
static constexpr int INFO_LINE_H = 24;
static constexpr int INFO_LINES = 7;
static constexpr int NODE_BTN_H = 50;
static constexpr int NODE_BTN_GAP = 8;

static const char* const SORT_LABELS[] = {"LAST HEARD", "NAME", "DISTANCE", "HOPS", "SIGNAL", "BATTERY"};
static const char* const FILTER_LABELS[] = {"ALL", "FAVORITES", "DIRECT", "ON THE MAP", "KEY KNOWN", "IGNORED"};
static constexpr int NUM_SORTS = 6, NUM_FILTERS = 6;

static int listTop() { return viewBodyTop() + TOOL_H + TOOL_GAP; }
static int nodeCardStep() { return NODE_CARD_H + 8; }
static size_t nodePageSize() { return 1 + (viewBottom() - listTop() - NODE_CARD_H) / nodeCardStep(); }
static bool onMap(const MeshNode& node) { return node.hasPosition && (node.lat != 0.0 || node.lon != 0.0); }

// ---------------------------------------------------------------- list contents

static bool contains(const char* text, const std::string& lowerNeedle) {
    std::string lower(text);
    for (char& c : lower) c = (char)tolower((unsigned char)c);
    return lower.find(lowerNeedle) != std::string::npos;
}

std::vector<const MeshNode*> ViewNodes::visibleNodes() const {
    const auto& mesh = MeshService::getInstance();
    const auto& source = _filter == Filter::Ignored ? mesh.getIgnoredNodes() : mesh.getNodes();
    const uint32_t self = mesh.getLocalNodeNum();
    std::string needle = _search;
    for (char& c : needle) c = (char)tolower((unsigned char)c);

    std::vector<const MeshNode*> out;
    out.reserve(source.size());
    for (const auto& node : source) {
        if (!needle.empty() && !contains(node.longName, needle) && !contains(node.shortName, needle) &&
            !contains(node.idStr, needle)) continue;
        if (_filter == Filter::Favorites && !node.favorite) continue;
        if (_filter == Filter::Direct && (node.nodeNum == self || !node.hopsKnown || node.hopsAway)) continue;
        if (_filter == Filter::Position && !onMap(node)) continue;
        if (_filter == Filter::Key && !node.hasPublicKey) continue;
        out.push_back(&node);
    }
    // The source is already ordered by last heard; every other order keeps that among equals.
    std::stable_sort(out.begin(), out.end(), [&](const MeshNode* a, const MeshNode* b) {
        if ((a->nodeNum == self) != (b->nodeNum == self)) return a->nodeNum == self;
        const auto distance = [](const MeshNode* n) { return onMap(*n) ? n->distanceKm : 1e9; };
        const auto hops = [](const MeshNode* n) { return n->hopsKnown ? n->hopsAway : INT_MAX; };
        // Signal says something only about nodes we hear ourselves.
        const auto signal = [&](const MeshNode* n) { return hops(n) ? -1000.0f : n->snr; };
        switch (_sort) {
            case Sort::Name: return strcasecmp(a->longName, b->longName) < 0;
            case Sort::Distance: return distance(a) < distance(b);
            case Sort::Hops: return hops(a) < hops(b);
            case Sort::Signal: return signal(a) > signal(b);
            case Sort::Battery: return a->battery > b->battery;
            default: return a->favorite && !b->favorite;
        }
    });
    return out;
}

int ViewNodes::pageCount(size_t nodes) const {
    const size_t size = nodePageSize();
    return nodes ? (int)((nodes + size - 1) / size) : 1;
}

void ViewNodes::clampListPage(size_t nodes) {
    _listPage = std::max(1, std::min(_listPage, pageCount(nodes)));
}

// ---------------------------------------------------------------- navigation

void ViewNodes::onEnter() {
    _page = Page::List;
    _dialog = Dialog::None;
    _node = 0;
}

void ViewNodes::onExit() {
    if (_page == Page::Remote) _remote.onExit();
}

bool ViewNodes::hasModal() const {
    return _dialog != Dialog::None || (_page == Page::Remote && _remote.hasModal());
}

bool ViewNodes::resetToRoot() {
    if (_page == Page::List) return false;
    openPage(Page::List);
    return true;
}

void ViewNodes::openPage(Page page) {
    if (_page == Page::Remote && page != Page::Remote) _remote.onExit();
    _page = page;
    _dialog = Dialog::None;
    if (page == Page::Remote) _remote.open(_node);
    UIEngine::getInstance().requestFullRefresh();
}

void ViewNodes::openDialog(Dialog dialog) {
    _dialog = dialog;
    UIEngine::getInstance().requestFullRefresh();
}

uint32_t ViewNodes::nodeState() const {
    const auto& mesh = MeshService::getInstance();
    const MeshNode* n = mesh.findNode(_node);
    if (!n) return 0;
    uint32_t h = 2166136261u;
    const auto add = [&h](const void* data, size_t size) {
        for (size_t i = 0; i < size; ++i) h = (h ^ static_cast<const uint8_t*>(data)[i]) * 16777619u;
    };
    const uint8_t flags[] = {n->favorite, n->ignored, n->muted, n->hasPublicKey, n->keyVerified, n->hasPosition,
                             n->battery, n->hopsAway, n->role};
    add(flags, sizeof(flags));
    add(&n->lat, sizeof(n->lat));
    add(&n->lon, sizeof(n->lon));
    add(n->longName, strlen(n->longName));
    const auto& request = mesh.getNodeRequest();
    if (request.node == _node) add(request.text, strlen(request.text));
    return h | 1;
}

void ViewNodes::update() {
    if (_page == Page::Remote) {
        _remote.update();
        if (_remote.closed()) openPage(Page::Node);
        return;
    }
    if (_page != Page::Node) return;
    // The node can vanish while its page is open: the database evicts old ones when it is full.
    const uint32_t state = nodeState();
    if (!state) {
        openPage(Page::List);
        return;
    }
    if (_dialog == Dialog::Traceroute) {
        const auto& tr = MeshService::getInstance().getLastTraceroute();
        if (tr.startMillis != _tracerouteLastSeen) {
            _tracerouteLastSeen = tr.startMillis;
            UIEngine::getInstance().requestFullRefresh();
        } else if (tr.pending && _tracerouteStarted != 0 && (millis() - _tracerouteStarted > 45000)) {
            _tracerouteStarted = millis();
            UIEngine::getInstance().requestFullRefresh();
        }
    } else if (_dialog == Dialog::None && state != _drawnState) {
        UIEngine::getInstance().requestFullRefresh();
    }
}

// Physical buttons: -1 = previous page (up), +1 = next page (down).
bool ViewNodes::scrollPage(int8_t direction) {
    if (_page == Page::Remote) return _remote.scrollPage(direction);
    if (direction == 0 || _dialog != Dialog::None || _page != Page::List) return false;
    const size_t nodes = visibleNodes().size();
    clampListPage(nodes);
    const int next = _listPage + (direction > 0 ? 1 : -1);
    if (next < 1 || next > pageCount(nodes)) return true; // at the edge: consume the click, no redraw
    _listPage = next;
    UIEngine::getInstance().requestFullRefresh();
    return true;
}

// ---------------------------------------------------------------- drawing

// Small padlock glyph: closed = key known / authenticated, open = no public key exchanged yet
void ViewNodes::drawPadlock(M5GFX& gfx, int x, int y, bool locked) {
    // Shackle
    int shackleCx = locked ? x + 9 : x + 13;
    gfx.drawCircle(shackleCx, y + 7, 6, TFT_BLACK);
    gfx.drawCircle(shackleCx, y + 7, 5, TFT_BLACK);
    gfx.fillRect(shackleCx - 7, y + 7, 14, 8, TFT_WHITE);
    gfx.fillRect(shackleCx - 7, y + 4, 14, 3, TFT_WHITE);
    // Body
    gfx.fillRoundRect(x, y + 12, 18, 14, 3, TFT_BLACK);
    gfx.fillCircle(x + 9, y + 19, 2, TFT_WHITE);
    gfx.fillRect(x + 8, y + 19, 3, 5, TFT_WHITE);
}

void ViewNodes::drawTraceroutePanel(M5GFX& gfx) {
    const auto& tr = MeshService::getInstance().getLastTraceroute();

    gfx.fillRoundRect(20, 130, 440, 440, 8, TFT_WHITE);
    gfx.drawRoundRect(20, 130, 440, 440, 8, TFT_BLACK);
    gfx.drawRoundRect(21, 131, 438, 438, 7, TFT_BLACK);
    gfx.fillRect(22, 132, 436, 40, TFT_LIGHTGRAY);

    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.setTextSize(2);
    char title[48];
    snprintf(title, sizeof(title), "TRACEROUTE !%08x", (unsigned)tr.target);
    gfx.drawString(title, 240, 152);

    gfx.setTextDatum(textdatum_t::top_left);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextSize(2);

    const char* txt = (tr.text[0] != '\0') ? tr.text : (tr.pending ? "Traceroute in progress..." : "No results");
    // Simple word wrap at 34 chars per line, max 8 lines: the MAC/env block starts at y=416 and a
    // 9th line would land on top of it. The result text carries node names, so sanitize it first.
    int line = 0;
    int lineY = 190;
    char buf[200];
    sanitizeDisplayText(txt, buf, sizeof(buf));
    if (buf[0] == '\0') snprintf(buf, sizeof(buf), "%s", tr.pending ? "Traceroute in progress..." : "No results");
    char* p = buf;
    while (*p && line < 8) {
        char out[40];
        size_t take = 0;
        while (take < 34 && p[take] != '\0') take++;
        if (p[take] != '\0') {
            size_t cut = take;
            while (cut > 0 && p[cut] != ' ') cut--;
            if (cut > 0) take = cut;
        }
        size_t copyLen = take < sizeof(out) - 1 ? take : sizeof(out) - 1;
        memcpy(out, p, copyLen);
        out[copyLen] = '\0';
        gfx.drawString(out, 36, lineY + line * 28);
        p += take;
        while (*p == ' ') p++;
        line++;
    }

    if (!tr.pending) {
        char info[64];
        snprintf(info, sizeof(info), "Forward: %u hop | Return: %u hop",
                 (unsigned)tr.forward.size(), (unsigned)tr.back.size());
        gfx.setTextSize(1);
        gfx.drawString(info, 36, 450);
    }

    // Extra node details (MAC / environment metrics / peer status string)
    const MeshNode* infoNode = MeshService::getInstance().findNode(tr.target);
    if (infoNode) {
        gfx.setTextSize(1);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::top_left);
        char l1[80], power[16];
        batteryText(power, sizeof(power), infoNode->battery);
        if (infoNode->hasMac) {
            snprintf(l1, sizeof(l1), "MAC: %02x:%02x:%02x:%02x:%02x:%02x | Bat %s %.2fV",
                     infoNode->mac[0], infoNode->mac[1], infoNode->mac[2], infoNode->mac[3], infoNode->mac[4],
                     infoNode->mac[5], power, infoNode->voltage);
        } else {
            snprintf(l1, sizeof(l1), "MAC: -- | Bat %s %.2fV", power, infoNode->voltage);
        }
        drawStringEllipsized(gfx, l1, 36, 416, 400);

        char l2[80];
        if (infoNode->hasEnvMetrics) {
            char weather[40];
            Core::weatherText(weather, sizeof(weather), infoNode->temperature, infoNode->humidity, infoNode->pressure);
            int used = snprintf(l2, sizeof(l2), "Environment: %s", weather);
            if (infoNode->iaq > 0) used += snprintf(l2 + used, sizeof(l2) - used, " IAQ %.0f", infoNode->iaq);
            if (infoNode->pm25 > 0) snprintf(l2 + used, sizeof(l2) - used, " PM2.5 %.0f", infoNode->pm25);
        } else {
            snprintf(l2, sizeof(l2), "Environment: no telemetry data");
        }
        drawStringEllipsized(gfx, l2, 36, 432, 400);

        if (infoNode->statusText[0] != '\0') {
            char l3[64];
            snprintf(l3, sizeof(l3), "Status: %.44s", infoNode->statusText);
            drawStringEllipsized(gfx, l3, 36, 466, 400);
        }
    }

    gfx.drawRoundRect(40, 490, 180, 54, 6, TFT_BLACK);
    gfx.fillRoundRect(42, 492, 176, 50, 5, TFT_BLACK);
    gfx.setTextSize(2);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.setTextColor(TFT_WHITE, TFT_BLACK);
    gfx.drawString("AGAIN", 130, 517);

    // Close button
    gfx.drawRoundRect(260, 490, 180, 54, 6, TFT_BLACK);
    gfx.fillRoundRect(262, 492, 176, 50, 5, TFT_LIGHTGRAY);
    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.drawString("CLOSE", 350, 517);
}

static void toolButton(M5GFX& gfx, int index, const char* caption, const char* value) {
    const int x = CONTENT_X + index * (TOOL_W + TOOL_GAP), y = viewBodyTop();
    card(gfx, x, y, TOOL_W, TOOL_H);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::top_center);
    gfx.setTextSize(1);
    gfx.drawString(caption, x + TOOL_W / 2, y + 6);
    gfx.setTextSize(2);
    drawStringEllipsized(gfx, value, x + TOOL_W / 2, y + 20, TOOL_W - 12);
}

void ViewNodes::drawCard(M5GFX& gfx, const MeshNode& node, int cardY) {
    gfx.drawRoundRect(14, cardY, 452, NODE_CARD_H, 6, TFT_BLACK);
    gfx.fillRoundRect(16, cardY + 2, 448, NODE_CARD_H - 4, 4, TFT_WHITE);

    // Short name badge, black for favorites.
    const uint16_t fill = node.favorite ? TFT_BLACK : TFT_WHITE;
    const uint16_t ink = node.favorite ? TFT_WHITE : TFT_BLACK;
    gfx.fillRoundRect(22, cardY + 8, 70, 64, 4, fill);
    gfx.drawRoundRect(22, cardY + 8, 70, 64, 4, TFT_BLACK);
    gfx.drawRoundRect(23, cardY + 9, 68, 62, 3, TFT_BLACK);
    gfx.setTextColor(ink, fill);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.setTextSize(2);
    char badge[10];
    sanitizeDisplayText(node.shortName, badge, sizeof(badge));
    if (badge[0] == '\0') snprintf(badge, sizeof(badge), "--");
    drawStringEllipsized(gfx, badge, 57, cardY + 40, 62);

    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::top_left);
    drawStringEllipsized(gfx, node.longName, 100, cardY + 12, 350);

    gfx.setTextSize(1);
    char hops[12], battery[12], details[96], role[12], age[20], status[64];
    if (node.hopsKnown) snprintf(hops, sizeof(hops), "%uhop", (unsigned)node.hopsAway);
    else snprintf(hops, sizeof(hops), "?hop");
    if (node.battery > 100) snprintf(battery, sizeof(battery), "Plugged in");
    else if (node.battery) snprintf(battery, sizeof(battery), "Bat %u%%", (unsigned)node.battery);
    else snprintf(battery, sizeof(battery), "Bat --");
    int used = snprintf(details, sizeof(details), "%s | %.1fdB | %s | %s", node.idStr, node.snr, hops, battery);
    if (onMap(node) && node.nodeNum != MeshService::getInstance().getLocalNodeNum() && node.distanceKm > 0)
        snprintf(details + used, sizeof(details) - used, " | %.1fkm", node.distanceKm);
    drawStringEllipsized(gfx, details, 100, cardY + 42, 314);

    roleLabel(node.role, role, sizeof(role));
    MeshService::formatAgeLabel(MeshService::getInstance().getNodeAgeSeconds(node), age, sizeof(age));
    snprintf(status, sizeof(status), "%s | %s%s%s", role, age, node.keyVerified ? " | VERIFIED" : "",
             node.muted ? " | MUTED" : "");
    drawStringEllipsized(gfx, status, 100, cardY + 58, 314);

    // Closed when we hold a public key for this node
    drawPadlock(gfx, 426, cardY + 44, node.hasPublicKey);
}

void ViewNodes::drawList(M5GFX& gfx) {
    const auto nodes = visibleNodes();
    const size_t all = MeshService::getInstance().getNodes().size();
    clampListPage(nodes.size());

    char text[48];
    if (nodes.size() == all) snprintf(text, sizeof(text), "MESH NODES (%u)", (unsigned)all);
    else snprintf(text, sizeof(text), "MESH NODES (%u of %u)", (unsigned)nodes.size(), (unsigned)all);
    header(gfx, text);
    snprintf(text, sizeof(text), "[%d/%d]", _listPage, pageCount(nodes.size()));
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(text, 466, viewTop() + VIEW_HEADER_HEIGHT / 2);

    toolButton(gfx, 0, "SORT BY", SORT_LABELS[(int)_sort]);
    toolButton(gfx, 1, "SHOW", FILTER_LABELS[(int)_filter]);
    toolButton(gfx, 2, _search.empty() ? "SEARCH" : "TAP TO CLEAR", _search.empty() ? "FIND" : _search.c_str());

    _shown.clear();
    if (nodes.empty()) {
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextSize(2);
        gfx.drawString(_filter == Filter::Ignored ? "No ignored nodes" : "No matching nodes", 240, 320);
        return;
    }
    const size_t start = (size_t)(_listPage - 1) * nodePageSize();
    const size_t end = std::min(start + nodePageSize(), nodes.size());
    for (size_t i = start; i < end; ++i) {
        drawCard(gfx, *nodes[i], listTop() + (int)(i - start) * nodeCardStep());
        _shown.push_back(nodes[i]->nodeNum);
    }
}

std::vector<ViewNodes::Button> ViewNodes::buttons(const MeshNode& node) const {
    const auto& mesh = MeshService::getInstance();
    const bool radio = mesh.isRadioActive();
    std::vector<Button> out;
    const auto add = [&](Act act, const char* label, bool enabled = true) { out.push_back({act, label, enabled, 0, 0, 0}); };
    if (node.nodeNum == mesh.getLocalNodeNum()) {
        add(Act::Map, "VIEW ON MAP", onMap(node));
    } else if (node.ignored) {
        add(Act::Ignore, "STOP IGNORING");
        add(Act::Remove, "REMOVE");
    } else {
        add(Act::Message, "MESSAGE", radio && !node.isUnmessagable);
        add(Act::Map, "VIEW ON MAP", onMap(node));
        add(Act::Traceroute, "TRACEROUTE", radio);
        add(Act::Info, "ASK FOR INFO", radio);
        add(Act::Position, "ASK POSITION", radio);
        add(Act::Telemetry, "ASK BATTERY", radio);
        add(Act::Favorite, node.favorite ? "UNFAVORITE" : "FAVORITE");
        add(Act::Mute, node.muted ? "UNMUTE" : "MUTE");
        add(Act::Verify, node.keyVerified ? "VERIFY AGAIN" : "VERIFY KEY", radio);
        add(Act::Remote, "REMOTE CONTROL", radio && node.hasPublicKey);
        add(Act::Ignore, "IGNORE");
        add(Act::Remove, "REMOVE");
    }
    const int top = viewBodyTop() + INFO_LINES * INFO_LINE_H + 48;
    const int half = (CONTENT_W - NODE_BTN_GAP) / 2;
    for (size_t i = 0; i < out.size(); ++i) {
        out[i].x = CONTENT_X + (i & 1) * (half + NODE_BTN_GAP);
        out[i].y = top + (int)(i / 2) * (NODE_BTN_H + NODE_BTN_GAP);
        out[i].w = half;
    }
    out.push_back({Act::Back, "BACK TO THE LIST", true, CONTENT_X,
                   top + (int)((out.size() + 1) / 2) * (NODE_BTN_H + NODE_BTN_GAP), CONTENT_W});
    return out;
}

static const char* compassPoint(double degrees) {
    static const char* const points[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    return points[(int)((degrees + 22.5) / 45.0) & 7];
}

void ViewNodes::drawNodePage(M5GFX& gfx, const MeshNode& node) {
    const auto& mesh = MeshService::getInstance();
    const bool self = node.nodeNum == mesh.getLocalNodeNum();
    header(gfx, self ? "THIS DEVICE" : node.ignored ? "NODE (IGNORED)" : "NODE");

    char line[96], text[32];
    int y = viewBodyTop();
    const auto print = [&](const char* s) {
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::top_left);
        gfx.setTextSize(2);
        drawStringEllipsized(gfx, s, CONTENT_X + 4, y, CONTENT_W - 8);
        y += INFO_LINE_H;
    };
    snprintf(line, sizeof(line), "%s (%s)", node.longName, node.shortName);
    print(line);
    roleLabel(node.role, text, sizeof(text));
    snprintf(line, sizeof(line), "%s  %s%s%s", node.idStr, text, node.favorite ? "  FAVORITE" : "",
             node.muted ? "  MUTED" : "");
    print(line);
    MeshService::formatAgeLabel(mesh.getNodeAgeSeconds(node), text, sizeof(text));
    if (self) snprintf(line, sizeof(line), "Active now");
    else if (!node.hopsKnown) snprintf(line, sizeof(line), "Heard %s, distance unknown", text);
    else if (!node.hopsAway) snprintf(line, sizeof(line), "Heard %s, directly", text);
    else snprintf(line, sizeof(line), "Heard %s, %u hop%s away", text, node.hopsAway, node.hopsAway == 1 ? "" : "s");
    print(line);
    int used = snprintf(line, sizeof(line), "Signal %.1f dB", node.snr);
    if (node.battery) {
        char power[16];
        batteryText(power, sizeof(power), node.battery);
        used += snprintf(line + used, sizeof(line) - used, "  Battery %s", power);
    }
    if (node.voltage > 0) snprintf(line + used, sizeof(line) - used, " %.2fV", node.voltage);
    print(self ? strstr(line, "Battery") ? strstr(line, "Battery") : "Battery unknown" : line);
    if (!onMap(node)) snprintf(line, sizeof(line), "No position");
    else if (self || node.distanceKm <= 0) snprintf(line, sizeof(line), "At %.5f, %.5f", node.lat, node.lon);
    else snprintf(line, sizeof(line), "%.4f, %.4f  %.1f km %s", node.lat, node.lon, node.distanceKm, compassPoint(node.bearingDeg));
    print(line);
    print(node.keyVerified ? "Key verified in person" : node.hasPublicKey ? "Key known, not verified" : "Key not known yet");
    if (node.hasEnvMetrics) {
        Core::weatherText(line, sizeof(line), node.temperature, node.humidity, node.pressure, "  ");
        print(line);
    } else if (node.statusText[0]) {
        print(node.statusText);
    }

    // What the last request to this node came to.
    const auto& request = mesh.getNodeRequest();
    if (request.node == node.nodeNum && request.text[0]) {
        const int boxY = viewBodyTop() + INFO_LINES * INFO_LINE_H + 2;
        gfx.fillRoundRect(CONTENT_X, boxY, CONTENT_W, 38, 5, TFT_LIGHTGRAY);
        gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextSize(strlen(request.text) > 35 ? 1 : 2);
        drawStringEllipsized(gfx, request.text, CONTENT_X + CONTENT_W / 2, boxY + 19, CONTENT_W - 16);
    }

    for (const auto& b : buttons(node)) {
        const bool strong = b.act == Act::Back;
        const uint16_t fill = b.enabled && !strong ? TFT_WHITE : TFT_LIGHTGRAY;
        card(gfx, b.x, b.y, b.w, NODE_BTN_H, fill);
        gfx.setTextColor(TFT_BLACK, fill);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextSize(2);
        gfx.drawString(b.label, b.x + b.w / 2, b.y + NODE_BTN_H / 2);
        if (!b.enabled) gfx.drawFastHLine(b.x + 16, b.y + NODE_BTN_H / 2, b.w - 32, TFT_BLACK);
    }
    _drawnState = nodeState();
}

void ViewNodes::draw(M5GFX& gfx) {
    gfx.fillRect(0, viewTop(), 480, viewHeight(), TFT_WHITE);
    if (_page == Page::Remote) {
        _remote.draw(gfx);
        return;
    }
    const MeshNode* node = _page == Page::Node ? MeshService::getInstance().findNode(_node) : nullptr;
    if (node) drawNodePage(gfx, *node);
    else drawList(gfx);

    switch (_dialog) {
        case Dialog::Sort: selectModal(gfx, "SORT BY", SORT_LABELS, NUM_SORTS, (int)_sort); break;
        case Dialog::Filter: selectModal(gfx, "SHOW", FILTER_LABELS, NUM_FILTERS, (int)_filter); break;
        case Dialog::Ignore: confirmModal(gfx, "IGNORE NODE", "Drop everything it sends?\nYou can undo this later."); break;
        case Dialog::Remove: confirmModal(gfx, "REMOVE NODE", "Forget this node and its key?\nIt returns when heard again."); break;
        case Dialog::Traceroute: drawTraceroutePanel(gfx); break;
        default: break;
    }
}

// ---------------------------------------------------------------- actions

// Same rationale as in ViewChat: a DM that fails to leave the radio must not disappear silently.
// Keep the text in the keyboard and retry, instead of jumping to CHAT with an empty conversation.
static void sendNodeDm(uint32_t nodeNum, const std::string& text) {
    if (text.empty()) return;
    if (!MeshService::getInstance().sendDirectMessage(nodeNum, text.c_str())) {
        ESP_LOGW("ViewNodes", "DM to !%08x failed: text restored to keyboard", (unsigned)nodeNum);
        BSP::getInstance().click();
        UIEngine::getInstance().openKeyboard(text, [nodeNum](const std::string& retry) {
            sendNodeDm(nodeNum, retry);
        });
        return;
    }
    ViewChat::openDM(nodeNum);
    UIEngine::getInstance().setView(0); // Jump to CHAT view
}

void ViewNodes::run(Act act) {
    auto& mesh = MeshService::getInstance();
    const MeshNode* node = mesh.findNode(_node);
    if (!node) return;
    using Core::NodeAction;
    switch (act) {
        case Act::Message: {
            const uint32_t target = _node;
            UIEngine::getInstance().openKeyboard("", [target](const std::string& text) { sendNodeDm(target, text); });
            break;
        }
        case Act::Map: ViewMap::focusNodeOnMap(_node, 14); break;
        case Act::Traceroute:
            _tracerouteStarted = millis();
            mesh.sendTraceroute(_node);
            openDialog(Dialog::Traceroute);
            break;
        case Act::Info: mesh.nodeAction(_node, NodeAction::RequestInfo); break;
        case Act::Position: mesh.nodeAction(_node, NodeAction::RequestPosition); break;
        case Act::Telemetry: mesh.nodeAction(_node, NodeAction::RequestTelemetry); break;
        case Act::Favorite: mesh.nodeAction(_node, node->favorite ? NodeAction::Unfavorite : NodeAction::Favorite); break;
        case Act::Mute: mesh.nodeAction(_node, NodeAction::ToggleMute); break;
        case Act::Verify: Core::startVerification(_node); break; // the dialogs belong to the UI engine
        case Act::Remote: openPage(Page::Remote); break;
        case Act::Ignore:
            if (node->ignored) mesh.nodeAction(_node, NodeAction::Unignore);
            else openDialog(Dialog::Ignore);
            break;
        case Act::Remove: openDialog(Dialog::Remove); break;
        case Act::Back: openPage(Page::List); break;
    }
}

// ---------------------------------------------------------------- touch

bool ViewNodes::handleDialogTouch(const TouchEvent& ev) {
    if (ev.type != TouchEventType::Click && ev.type != TouchEventType::Up) return true;
    switch (_dialog) {
        case Dialog::Sort: {
            const int hit = selectModalHit(ev, NUM_SORTS);
            if (hit >= 0) _sort = (Sort)hit, _listPage = 1;
            break;
        }
        case Dialog::Filter: {
            const int hit = selectModalHit(ev, NUM_FILTERS);
            if (hit >= 0) _filter = (Filter)hit, _listPage = 1;
            break;
        }
        case Dialog::Ignore:
        case Dialog::Remove:
            if (confirmHitOk(ev)) {
                const bool remove = _dialog == Dialog::Remove;
                MeshService::getInstance().nodeAction(_node, remove ? Core::NodeAction::Remove : Core::NodeAction::Ignore);
                openPage(Page::List);
                return true;
            }
            if (!confirmHitCancel(ev) && inConfirmCard(ev)) return true;
            break;
        case Dialog::Traceroute:
            if (inRect(ev, 40, 490, 180, 54)) {
                MeshService::getInstance().sendTraceroute(_node);
                _tracerouteStarted = millis();
                UIEngine::getInstance().requestFullRefresh();
                return true;
            }
            if (!inRect(ev, 260, 490, 180, 54)) return true;
            break;
        default: break;
    }
    openDialog(Dialog::None);
    return true;
}

bool ViewNodes::handleTouch(const TouchEvent& ev) {
    if (_page == Page::Remote) {
        const bool handled = _remote.handleTouch(ev);
        if (_remote.closed()) openPage(Page::Node);
        return handled;
    }
    if (_dialog != Dialog::None) return handleDialogTouch(ev);

    if (_page == Page::Node) {
        if (isEdgeBackSwipe(ev)) {
            openPage(Page::List);
            return true;
        }
        if (ev.type != TouchEventType::Click) return false;
        const MeshNode* node = MeshService::getInstance().findNode(_node);
        if (!node) return false;
        for (const auto& b : buttons(*node)) {
            if (!inRect(ev, b.x, b.y, b.w, NODE_BTN_H)) continue;
            if (b.enabled) run(b.act);
            return true;
        }
        return false;
    }

    if (ev.type == TouchEventType::SwipeUp) return scrollPage(1);
    if (ev.type == TouchEventType::SwipeDown) return scrollPage(-1);
    if (ev.type != TouchEventType::Click) return false;

    if (inRect(ev, CONTENT_X, viewBodyTop(), CONTENT_W, TOOL_H)) {
        const int tool = (ev.x - CONTENT_X) / (TOOL_W + TOOL_GAP);
        if (tool == 0) {
            openDialog(Dialog::Sort);
        } else if (tool == 1) {
            openDialog(Dialog::Filter);
        } else if (!_search.empty()) {
            _search.clear();
            _listPage = 1;
            UIEngine::getInstance().requestFullRefresh();
        } else {
            UIEngine::getInstance().openKeyboard("", [this](const std::string& text) {
                _search = text;
                while (!_search.empty() && _search.back() == ' ') _search.pop_back();
                _listPage = 1;
                UIEngine::getInstance().requestFullRefresh();
            });
        }
        return true;
    }
    for (size_t i = 0; i < _shown.size(); ++i) {
        if (!inRect(ev, CONTENT_X, listTop() + (int)i * nodeCardStep(), CONTENT_W, NODE_CARD_H)) continue;
        if (!MeshService::getInstance().findNode(_shown[i])) return true;
        _node = _shown[i];
        openPage(Page::Node);
        return true;
    }
    return false;
}

} // namespace Orchid
