#include "mesh_service.h"
#include "bsp_papermono.h"
#include "epd_driver.h"
#include "ui_engine.h"
#include <Preferences.h>
#include <algorithm>
#include <cmath>
#include <esp_log.h>

namespace Orchid {

static constexpr const char* TAG = "Orchid-Mesh";
static constexpr uint8_t DEFAULT_KEY[16] = {0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
                                            0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01};
static constexpr uint32_t VALID_EPOCH = 1700000000UL;
static constexpr uint8_t REBROADCAST_ALL = 0, REBROADCAST_KNOWN_ONLY = 3, REBROADCAST_NONE = 4;

static void sanitizeChatText(char* text, bool keepNewlines = false) {
    if (!text) return;
    for (char* p = text; *p; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c == '\n' && keepNewlines) continue;
        if (c < 0x20 || c == 0x7F) *p = ' ';
    }
}

static void formatClockLabel(char* out, size_t outLen) {
    if (!BSP::getInstance().isRtcValid()) {
        snprintf(out, outLen, "--:--");
        return;
    }
    int h = 0, m = 0, s = 0;
    BSP::getInstance().getRtcTime(h, m, s);
    snprintf(out, outLen, "%02d:%02d", h, m);
}

template <size_t N> static void copyText(char (&dst)[N], const char* src) {
    strncpy(dst, src ? src : "", N - 1);
    dst[N - 1] = '\0';
}

static uint32_t newPacketId() { return esp_random() | 1u; }

// ---------------------------------------------------------------- lifecycle

bool MeshService::init() {
    Core::readSettings(_settings);
    Core::readStatus(_status);
    snprintf(_localIdStr, sizeof(_localIdStr), "!%08x", (unsigned)_status.nodeNum);

    _ui.frontlight = 30;
    _ui.powerBtnAction = 1;
    _ui.buzzerMode = (uint8_t)BSP::BuzzerMode::All;
    const bool hadSettings = StorageManager::getInstance().loadSettings(_ui);
    if (_ui.powerBtnAction > 3) _ui.powerBtnAction = 1;
    auto& bsp = BSP::getInstance();
    EPDDriver::getInstance().setAntiGhostingThreshold(_ui.antiGhostThreshold);
    bsp.setLedNotifications(_ui.ledNotifications);
    bsp.setBuzzerVolume(_ui.buzzerVolume);
    bsp.setBuzzerMode(_ui.buzzerMode <= 4 ? static_cast<BSP::BuzzerMode>(_ui.buzzerMode) : BSP::BuzzerMode::All);
    bsp.setTimezoneOffset(_ui.timezoneOffset);

    Preferences prefs;
    if (prefs.begin("lora", true)) _radioRequested = prefs.getBool("enabled", true);
    prefs.end();
    if (!_radioRequested) Core::setRadioAwake(false);
    if (bsp.isRtcValid()) Core::setClock(bsp.getRtcUnix(), false);

    if (prefs.begin("bridge", false)) {
        _autoStandbyMin = prefs.getUChar("autoStandby", _autoStandbyMin);
        _phoneInStandby = prefs.getBool("phoneStandby", _phoneInStandby);
        if (!prefs.getBool("imported", false)) {
            if (hadSettings) importOldSettings(_ui);
            prefs.putBool("imported", true);
        }
        prefs.end();
    }
    refreshChannels();
    refreshNodes();

    std::vector<SavedMessage> saved;
    if (StorageManager::getInstance().loadChatMessages(saved)) {
        for (const auto& sm : saved) {
            ChatMessage m = {};
            m.id = sm.id;
            m.fromNode = sm.fromNode;
            m.toNode = sm.toNode;
            copyText(m.senderShort, sm.senderShort);
            copyText(m.text, sm.text);
            m.timestamp = sm.timestamp;
            m.isOutgoing = sm.isOutgoing;
            m.isRead = true;
            m.isAcked = sm.isAcked;
            copyText(m.timeStr, sm.timeStr);
            // MonoMesh 1.x abbreviated these two preset names.
            const char* label = sm.channelPreset;
            if (!strcmp(label, "MedFast")) label = "MediumFast";
            else if (!strcmp(label, "MedSlow")) label = "MediumSlow";
            copyText(m.channelPreset, label);
            m.seq = ++_messageSeq;
            appendLiveMessage(m.toNode == NODENUM_BROADCAST ? _broadcastMessages : _directMessages, m);
        }
    }
    return _status.radioOk;
}

void MeshService::update() {
    Core::Event event;
    while (Core::nextEvent(event)) {
        switch (event.type) {
            case Core::EventType::Text: handleText(event); break;
            case Core::EventType::Delivered:
            case Core::EventType::Failed: handleDelivery(event); break;
            case Core::EventType::Traceroute: handleTraceroute(event); break;
            case Core::EventType::Answer:
                if (event.id != _nodeRequest.id) break;
                _nodeRequest.id = 0;
                copyText(_nodeRequest.text, "Answer received");
                break;
            case Core::EventType::Notice:
                _nodeRequest.id = 0;
                copyText(_nodeRequest.text, event.text);
                break;
            case Core::EventType::Waypoint: {
                MeshWaypoint wp;
                wp.id = event.id;
                wp.fromNode = event.from;
                wp.lat = event.latI * 1e-7;
                wp.lon = event.lonI * 1e-7;
                copyText(wp.name, event.text);
                wp.expire = event.expire;
                wp.receivedAt = millis();
                _waypoints.erase(std::remove_if(_waypoints.begin(), _waypoints.end(),
                    [&](const MeshWaypoint& w) { return w.id == wp.id; }), _waypoints.end());
                if (_waypoints.size() >= 32) _waypoints.erase(_waypoints.begin());
                _waypoints.push_back(wp);
                UIEngine::getInstance().requestFullRefresh();
                break;
            }
        }
    }

    if (_nodeRequest.id && millis() - _nodeRequest.startMillis > 60000) {
        _nodeRequest.id = 0;
        copyText(_nodeRequest.text, "No answer");
    }

    // Safety net for callers that change a mesh setting without saving.
    if (_changed && millis() - _changedAt > 5000) saveConfig();

    if (millis() - _refreshAt < 250) return;
    _refreshAt = millis();
    Core::readStatus(_status);
    snprintf(_localIdStr, sizeof(_localIdStr), "!%08x", (unsigned)_status.nodeNum);
    // Keep showing an edit until the official side has applied it, then follow its state, which
    // also brings in changes made from the app.
    if (!_changed && (int32_t)(_status.appliedCommand - _waitForCommand) >= 0) {
        Core::Settings fresh;
        Core::readSettings(fresh);
        if (memcmp(&fresh, &_settings, sizeof(fresh))) {
            // The app sets the time zone of the phone.
            if (fresh.utcOffset != INT8_MIN && fresh.utcOffset != _ui.timezoneOffset) {
                const int8_t delta = fresh.utcOffset - _ui.timezoneOffset;
                _ui.timezoneOffset = fresh.utcOffset;
                BSP::getInstance().setTimezoneOffset(fresh.utcOffset);
                if (BSP::getInstance().isRtcValid()) BSP::getInstance().addRtcSeconds((int32_t)delta * 3600);
                StorageManager::getInstance().saveSettings(_ui);
            }
            _settings = fresh;
            refreshChannels();
            UIEngine::getInstance().requestFullRefresh();
        }
    }
    if (_status.nodeGeneration != _nodeGeneration) refreshNodes();
    syncClock();

    const BatteryState battery = BSP::getInstance().getBatteryState();
    Core::reportBattery(battery.voltageMv, battery.isCharging);
}

void MeshService::changed(uint32_t what) {
    _changed |= what;
    _changedAt = millis();
}

bool MeshService::saveConfig() {
    if (_changed) {
        if (const uint32_t seq = Core::applySettings(_settings, _changed)) {
            _waitForCommand = seq;
            _changed = 0;
        } else {
            _changedAt = millis(); // queue full, update() retries
        }
    }
    auto& bsp = BSP::getInstance();
    _ui.antiGhostThreshold = EPDDriver::getInstance().getAntiGhostingThreshold();
    _ui.buzzerMode = static_cast<uint8_t>(bsp.getBuzzerMode());
    _ui.buzzerVolume = bsp.getBuzzerVolume();
    _ui.ledNotifications = bsp.getLedNotifications();
    // Names and channels also go to the SD copy, which "restore from SD" reads.
    copyText(_ui.longName, _settings.longName);
    copyText(_ui.shortName, _settings.shortName);
    _ui.secondaryChannelCount = std::min<size_t>(_secondaryChannels.size(), 7);
    for (size_t i = 0; i < _ui.secondaryChannelCount; ++i) _ui.secondaryChannels[i] = _secondaryChannels[i];

    bool saved = StorageManager::getInstance().saveSettings(_ui);
    Preferences prefs;
    if (prefs.begin("bridge", false)) {
        if (prefs.getUChar("autoStandby", 2) != _autoStandbyMin)
            saved &= prefs.putUChar("autoStandby", _autoStandbyMin) == 1;
        if (prefs.getBool("phoneStandby", false) != _phoneInStandby)
            saved &= prefs.putBool("phoneStandby", _phoneInStandby) == 1;
        prefs.end();
    } else {
        saved = false;
    }
    if (_settingsSaveFailed == saved) {
        _settingsSaveFailed = !saved;
        UIEngine::getInstance().requestFullRefresh();
    }
    return saved;
}

// Carries name, radio, role and channels of MonoMesh 1.x over to the official settings, once.
void MeshService::importOldSettings(const SettingsConfig& old) {
    static constexpr uint8_t REGIONS[] = {0, 3, 1, 2, 5, 6, 26, 21, 7}; // indexed by legacy::RadioRegion
    static constexpr uint8_t PRESETS[] = {0, 7, 1, 3, 4, 6, 5};         // indexed by legacy::ModemPreset
    const auto region = static_cast<size_t>(old.radioRegion);
    if (old.longName[0]) copyText(_settings.longName, old.longName);
    if (old.shortName[0]) copyText(_settings.shortName, old.shortName);
    if (region < sizeof(REGIONS) && REGIONS[region]) _settings.region = REGIONS[region];
    if (old.modemPreset < sizeof(PRESETS)) _settings.preset = PRESETS[old.modemPreset];
    _settings.usePreset = true;
    if (old.hopLimit >= 1 && old.hopLimit <= 7) _settings.hopLimit = old.hopLimit;
    if (old.nodeRole <= 2) _settings.role = old.nodeRole;
    _settings.utcOffset = old.timezoneOffset;

    auto& primary = _settings.channels[0];
    copyText(primary.name, old.primaryChannelName);
    primary.enabled = primary.primary = true;
    primary.pskLen = old.primaryPskLen;
    memcpy(primary.psk, old.primaryPsk, sizeof(primary.psk));
    for (size_t i = 0; i < 7; ++i) {
        auto& channel = _settings.channels[i + 1];
        channel = {};
        if (i >= old.secondaryChannelCount || !old.secondaryChannels[i].enabled) continue;
        channel.enabled = true;
        copyText(channel.name, old.secondaryChannels[i].name);
        copyText(channel.label, channel.name);
        channel.pskLen = old.secondaryChannels[i].pskLen;
        memcpy(channel.psk, old.secondaryChannels[i].psk, sizeof(channel.psk));
    }
    // The transmit power is left at the official maximum for the region.
    _waitForCommand = Core::applySettings(_settings, Core::ChangedOwner | Core::ChangedLora | Core::ChangedDevice | Core::ChangedChannels);
    // The old frequency slot can only be set once the region is in place.
    if (old.frequencySlot) {
        _settings.slot = old.frequencySlot;
        if (Core::slotFrequency(_settings.region, _settings.preset, _settings.slot) > 0)
            _waitForCommand = Core::applySettings(_settings, Core::ChangedLora);
    }
    ESP_LOGI(TAG, "MonoMesh 1.x settings imported");
}

// ---------------------------------------------------------------- nodes

void MeshService::refreshNodes() {
    std::vector<Core::Node> nodes;
    Core::readNodes(nodes);
    _nodeGeneration = _status.nodeGeneration;
    _nodes.clear();
    _nodes.reserve(nodes.size());
    _ignoredNodes.clear();
    const uint32_t now = millis();
    const uint32_t epoch = BSP::getInstance().isRtcValid() ? BSP::getInstance().getRtcUnix() : 0;
    for (const auto& n : nodes) {
        MeshNode m;
        m.nodeNum = n.num;
        snprintf(m.idStr, sizeof(m.idStr), "!%08x", (unsigned)n.num);
        copyText(m.longName, n.longName);
        copyText(m.shortName, n.shortName);
        if (!m.longName[0]) copyText(m.longName, m.idStr);
        if (!m.shortName[0]) snprintf(m.shortName, sizeof(m.shortName), "%04x", (unsigned)(n.num & 0xFFFF));
        m.snr = n.snr;
        m.rssi = n.rssi;
        m.battery = n.hasBattery ? n.battery : 0;
        m.voltage = n.voltage;
        m.role = n.role;
        m.lastHeardEpoch = n.lastHeardEpoch;
        if (n.lastHeardEpoch > VALID_EPOCH && epoch >= n.lastHeardEpoch && (epoch - n.lastHeardEpoch) < now / 1000)
            m.lastHeard = now - (epoch - n.lastHeardEpoch) * 1000;
        m.hasPosition = n.hasPosition;
        m.lat = n.latI * 1e-7;
        m.lon = n.lonI * 1e-7;
        m.alt = n.altitude;
        m.hasPublicKey = n.hasKey;
        memcpy(m.publicKey, n.key, sizeof(m.publicKey));
        m.hwModel = n.hwModel;
        m.isLicensed = n.licensed;
        m.isUnmessagable = n.unmessagable;
        m.hopsAway = n.hopsAway;
        m.channelIndex = n.channel;
        m.keyVerified = n.keyVerified;
        m.favorite = n.favorite;
        m.ignored = n.ignored;
        m.muted = n.muted;
        m.hopsKnown = n.hopsKnown;
        m.hasEnvMetrics = n.hasEnvironment;
        m.temperature = n.temperature;
        m.humidity = n.humidity;
        m.pressure = n.pressure;
        m.iaq = n.iaq;
        copyText(m.statusText, n.status);
        if (n.num == _status.nodeNum) {
            const BatteryState battery = BSP::getInstance().getBatteryState();
            m.battery = battery.percentage;
            m.voltage = battery.voltageMv / 1000.0f;
            m.lastHeard = now;
        }
        (n.ignored ? _ignoredNodes : _nodes).push_back(m);
    }
    if (!_nodes.empty() && _nodes[0].hasPosition) {
        const double lat = _nodes[0].lat, lon = _nodes[0].lon;
        for (size_t i = 1; i < _nodes.size(); ++i) {
            auto& node = _nodes[i];
            if (!node.hasPosition) continue;
            const double dlat = (node.lat - lat) * 111.0;
            const double dlon = (node.lon - lon) * 111.0 * cos(lat * 0.0174532925);
            node.distanceKm = sqrt(dlat * dlat + dlon * dlon);
            node.bearingDeg = atan2(dlon, dlat) * 57.2957795;
            if (node.bearingDeg < 0) node.bearingDeg += 360.0;
        }
    }
}

const MeshNode* MeshService::findNode(uint32_t nodeNum) const {
    for (const auto* list : {&_nodes, &_ignoredNodes})
        for (const auto& node : *list)
            if (node.nodeNum == nodeNum) return &node;
    return nullptr;
}

bool MeshService::nodeAction(uint32_t node, Core::NodeAction action) {
    const bool request = action >= Core::NodeAction::RequestInfo;
    if (request && !isRadioActive()) return false;
    const uint32_t id = newPacketId();
    const bool sent = Core::nodeAction(id, node, action);
    _nodeRequest = NodeRequest();
    _nodeRequest.node = node;
    // The flags on the page show the outcome of the other actions.
    if (!sent) copyText(_nodeRequest.text, "Busy, try again");
    else if (request) {
        _nodeRequest.id = id;
        _nodeRequest.startMillis = millis();
        copyText(_nodeRequest.text, "Asking...");
    }
    return sent;
}

uint32_t MeshService::getNodeAgeSeconds(const MeshNode& node) const {
    const uint32_t nowEpoch = BSP::getInstance().isRtcValid() ? BSP::getInstance().getRtcUnix() : 0;
    if (node.lastHeardEpoch > 1700000000UL && nowEpoch > 1700000000UL) {
        return (node.lastHeardEpoch >= nowEpoch) ? 0 : (nowEpoch - node.lastHeardEpoch);
    }
    // No wall clock for this entry: trust the session counter only if it is in the past
    uint32_t nowMs = millis();
    if (node.lastHeard == 0 || node.lastHeard > nowMs) return UINT32_MAX;
    return (nowMs - node.lastHeard) / 1000;
}

void MeshService::formatAgeLabel(uint32_t seconds, char* out, size_t outLen) {
    if (!out || outLen == 0) return;
    if (seconds == UINT32_MAX) {
        snprintf(out, outLen, "--");
    } else if (seconds < 60) {
        snprintf(out, outLen, "now");
    } else if (seconds < 3600) {
        snprintf(out, outLen, "%um ago", (unsigned)(seconds / 60));
    } else if (seconds < 86400) {
        snprintf(out, outLen, "%uh ago", (unsigned)(seconds / 3600));
    } else {
        uint32_t days = seconds / 86400;
        if (days < 7) snprintf(out, outLen, "%u D ago", (unsigned)days);
        else if (days < 30) snprintf(out, outLen, "%u W ago", (unsigned)(days / 7));
        else if (days < 365) snprintf(out, outLen, "%u M ago", (unsigned)(days / 30));
        else snprintf(out, outLen, "%u Y ago", (unsigned)(days / 365));
    }
}

void MeshService::clearDiscoveredNodes() {
    Core::resetNodes();
    UIEngine::getInstance().requestFullRefresh();
}

void MeshService::updateLocalPosition(double lat, double lon, int32_t alt) {
    if (!_nodes.empty() && _nodes[0].nodeNum == _status.nodeNum) {
        _nodes[0].hasPosition = true;
        _nodes[0].lat = lat;
        _nodes[0].lon = lon;
        _nodes[0].alt = alt;
    }
    Core::setPosition((int32_t)lround(lat * 1e7), (int32_t)lround(lon * 1e7), alt);
}

uint32_t MeshService::getPkiKeyFingerprint() const {
    if (!_status.hasKey) return 0;
    uint32_t h = 2166136261u;
    for (const uint8_t byte : _status.publicKey) h = (h ^ byte) * 16777619u;
    return h;
}

// ---------------------------------------------------------------- messages

const char* MeshService::channelLabel(uint8_t index) const {
    for (size_t i = 0; i < _secondaryIndex.size(); ++i)
        if (_secondaryIndex[i] == index) return _secondaryChannels[i].name;
    return getPresetName(_settings.preset);
}

void MeshService::appendLiveMessage(std::deque<ChatMessage>& history, const ChatMessage& message) {
    history.push_back(message);
    if (!message.isRead && !message.isOutgoing) ++_unreadCount;
    if (history.size() > MAX_MESSAGES) {
        if (!history.front().isRead && !history.front().isOutgoing) --_unreadCount;
        history.pop_front();
    }
}

void MeshService::addMessage(const ChatMessage& message) {
    appendLiveMessage(message.toNode == NODENUM_BROADCAST ? _broadcastMessages : _directMessages, message);
    SavedMessage sm = {};
    sm.id = message.id;
    sm.fromNode = message.fromNode;
    sm.toNode = message.toNode;
    copyText(sm.senderShort, message.senderShort);
    copyText(sm.text, message.text);
    sm.timestamp = message.timestamp;
    sm.isOutgoing = message.isOutgoing;
    copyText(sm.timeStr, message.timeStr);
    copyText(sm.channelPreset, message.channelPreset);
    StorageManager::getInstance().appendChatMessage(sm);
}

ChatMessage MeshService::newOutgoing(uint32_t id, uint32_t to, uint8_t channel, const char* text) const {
    ChatMessage m = {};
    m.id = id;
    m.fromNode = _status.nodeNum;
    m.toNode = to;
    copyText(m.senderShort, _settings.shortName);
    copyText(m.text, text);
    const uint32_t epoch = BSP::getInstance().getRtcUnix();
    m.timestamp = epoch > VALID_EPOCH ? epoch : millis();
    m.isOutgoing = true;
    m.isRead = true;
    m.isSending = to != NODENUM_BROADCAST;
    formatClockLabel(m.timeStr, sizeof(m.timeStr));
    copyText(m.channelPreset, channelLabel(channel));
    return m;
}

bool MeshService::sendMessage(uint32_t to, uint8_t channel, const char* text) {
    if (!text || !text[0] || !isRadioActive() || _settings.region == REGION_UNSET) return false;
    char clipped[sizeof(ChatMessage::text)];
    copyText(clipped, text);
    // Do not cut a UTF-8 character in half.
    size_t len = strlen(clipped);
    if (len < strlen(text)) {
        while (len && ((uint8_t)text[len] & 0xC0) == 0x80) --len;
        clipped[len] = '\0';
    }
    const uint32_t id = newPacketId();
    if (!Core::sendText(id, to, channel, clipped)) return false;
    ChatMessage message = newOutgoing(id, to, channel, clipped);
    message.seq = ++_messageSeq;
    addMessage(message);
    return true;
}

bool MeshService::sendBroadcastMessage(const char* text, const char* channelName) {
    uint8_t channel = 0;
    if (channelName && channelName[0] && strcmp(channelName, getPresetName(_settings.preset)) &&
        strcmp(channelName, getPrimaryChannelName())) {
        for (size_t i = 0; i < _secondaryChannels.size(); ++i)
            if (!strcmp(_secondaryChannels[i].name, channelName)) channel = _secondaryIndex[i];
        if (!channel) return false;
    }
    return sendMessage(NODENUM_BROADCAST, channel, text);
}

bool MeshService::sendDirectMessage(uint32_t toNode, const char* text) {
    if (toNode == 0 || toNode == NODENUM_BROADCAST || toNode == _status.nodeNum) return false;
    // Channel 0 lets the official code pick public-key encryption or the peer's channel.
    return sendMessage(toNode, 0, text);
}

void MeshService::handleText(const Core::Event& event) {
    if (event.emoji) return;
    const bool broadcast = event.to == NODENUM_BROADCAST;
    const bool outgoing = event.from == _status.nodeNum;
    auto& history = broadcast ? _broadcastMessages : _directMessages;
    for (const auto& m : history)
        if (m.id == event.id && m.fromNode == event.from) return; // our own message coming back

    ChatMessage m = newOutgoing(event.id, event.to, event.channel, event.text); // sent from the app
    if (!outgoing) {
        m.fromNode = event.from;
        m.isOutgoing = m.isRead = m.isSending = false;
        m.snr = event.snr;
        m.rssi = event.rssi;
        const MeshNode* node = findNode(event.from);
        if (node) copyText(m.senderShort, node->shortName);
        else snprintf(m.senderShort, sizeof(m.senderShort), "%04x", (unsigned)(event.from & 0xFFFF));
    }
    sanitizeChatText(m.text, true);
    m.seq = ++_messageSeq;
    addMessage(m);
    if (!outgoing && !event.muted) {
        BSP::getInstance().beep(BSP::NOTIFY_TONE_HZ, 80,
                                broadcast ? BSP::BuzzerEvent::Message : BSP::BuzzerEvent::DirectMessage);
        BSP::getInstance().setLedRxActivity(100);
    }
    UIEngine::getInstance().requestFullRefresh();
}

void MeshService::handleDelivery(const Core::Event& event) {
    const bool delivered = event.type == Core::EventType::Delivered;
    if (event.id && event.id == _nodeRequest.id) {
        if (delivered) {
            if (event.from == _nodeRequest.node) copyText(_nodeRequest.text, "It got the request...");
        } else {
            _nodeRequest.id = 0;
            snprintf(_nodeRequest.text, sizeof(_nodeRequest.text), "Failed: %s", event.text);
        }
        return;
    }
    if (event.id == _tracerouteId && !delivered) {
        _tracerouteId = 0;
        _lastTraceroute.pending = false;
        snprintf(_lastTraceroute.text, sizeof(_lastTraceroute.text), "Traceroute failed (%s)", event.text);
        UIEngine::getInstance().requestFullRefresh();
        return;
    }
    for (auto* history : {&_directMessages, &_broadcastMessages}) {
        for (auto& m : *history) {
            if (m.id != event.id || !m.isOutgoing || m.isAcked) continue;
            // For a direct message our own node also reports "a neighbour relayed it". That is not
            // delivery: only the recipient's answer is.
            if (delivered && m.toNode != NODENUM_BROADCAST && event.from != m.toNode) {
                if (!m.isRelayed) UIEngine::getInstance().requestFullRefresh();
                m.isSending = false;
                m.isRelayed = true;
                continue;
            }
            // A channel message is confirmed by hearing someone relay it. With nobody to relay, it was
            // still sent, and nodes in range may well have it.
            if (event.noReply && m.toNode == NODENUM_BROADCAST) continue;
            m.isSending = false;
            m.isAcked = delivered;
            m.isFailed = !delivered;
            if (delivered) StorageManager::getInstance().updateChatMessageAck(m.id, m.toNode == NODENUM_BROADCAST ? 0 : m.toNode);
            UIEngine::getInstance().requestFullRefresh();
        }
    }
}

std::vector<ChatMessage> MeshService::getDirectMessages(uint32_t nodeNum) const {
    std::vector<ChatMessage> res;
    for (const auto& msg : _directMessages) {
        if (msg.fromNode == nodeNum || msg.toNode == nodeNum) {
            res.push_back(msg);
        }
    }
    return res;
}

uint32_t MeshService::getDirectMessageCount(uint32_t nodeNum) const {
    uint32_t n = 0;
    for (const auto& msg : _directMessages) {
        if (msg.fromNode == nodeNum || msg.toNode == nodeNum) ++n;
    }
    return n;
}

uint32_t MeshService::getBroadcastMessageCountForPreset(const char* preset) const {
    uint32_t n = 0;
    const char* current = getPresetName(_settings.preset);
    for (const auto& msg : _broadcastMessages) {
        const char* label = (msg.channelPreset[0] != '\0') ? msg.channelPreset : current;
        if (preset && strcmp(label, preset) == 0) ++n;
    }
    return n;
}

uint32_t MeshService::getConversationMessageCount() const {
    return (uint32_t)(_broadcastMessages.size() + _nodes.size());
}

std::vector<ChatMessage> MeshService::getBroadcastMessagesForPreset(const char* preset) const {
    std::vector<ChatMessage> res;
    for (const auto& msg : _broadcastMessages) {
        if (msg.channelPreset[0] != '\0') {
            if (strcmp(msg.channelPreset, preset) == 0) res.push_back(msg);
        } else {
            if (strcmp(getPresetName(_settings.preset), preset) == 0) res.push_back(msg);
        }
    }
    return res;
}

uint32_t MeshService::getUnreadCountForChannel(const char* preset) const {
    uint32_t cnt = 0;
    for (const auto& msg : _broadcastMessages) {
        if (!msg.isRead && !msg.isOutgoing) {
            if (msg.channelPreset[0] != '\0') {
                if (strcmp(msg.channelPreset, preset) == 0) cnt++;
            } else {
                if (strcmp(getPresetName(_settings.preset), preset) == 0) cnt++;
            }
        }
    }
    return cnt;
}

uint32_t MeshService::getUnreadCountForNode(uint32_t nodeNum) const {
    uint32_t cnt = 0;
    for (const auto& msg : _directMessages) {
        if (msg.fromNode == nodeNum && !msg.isRead && !msg.isOutgoing) {
            cnt++;
        }
    }
    return cnt;
}

void MeshService::recountUnread() {
    _unreadCount = 0;
    for (const auto* history : {&_broadcastMessages, &_directMessages})
        for (const auto& m : *history) if (!m.isRead && !m.isOutgoing) ++_unreadCount;
}

void MeshService::markChannelMessagesRead(const char* preset) {
    for (auto& m : _broadcastMessages) {
        const char* label = m.channelPreset[0] ? m.channelPreset : getPresetName(_settings.preset);
        if (!strcmp(label, preset)) m.isRead = true;
    }
    recountUnread();
}

void MeshService::markDirectMessagesRead(uint32_t nodeNum) {
    for (auto& m : _directMessages) if (m.fromNode == nodeNum) m.isRead = true;
    recountUnread();
}

void MeshService::clearChatHistory() {
    _broadcastMessages.clear();
    _directMessages.clear();
    _unreadCount = 0;
    StorageManager::getInstance().clearChatHistory();
    UIEngine::getInstance().requestFullRefresh();
}

// ---------------------------------------------------------------- traceroute

bool MeshService::sendTraceroute(uint32_t dest) {
    if (dest == 0 || dest == NODENUM_BROADCAST || dest == _status.nodeNum || !isRadioActive()) return false;
    const uint32_t id = newPacketId();
    if (!Core::sendTraceroute(id, dest)) return false;
    _tracerouteId = id;
    _lastTraceroute = TracerouteResult();
    _lastTraceroute.pending = true;
    _lastTraceroute.target = dest;
    _lastTraceroute.startMillis = millis();
    return true;
}

void MeshService::handleTraceroute(const Core::Event& event) {
    if (event.id != _tracerouteId) return;
    _tracerouteId = 0;
    TracerouteResult result;
    result.valid = true;
    result.target = event.from;
    result.startMillis = _lastTraceroute.startMillis;
    const auto addHops = [](std::vector<TracerouteHop>& out, const uint32_t* route, uint8_t count,
                            const int8_t* snr, uint8_t snrCount) {
        for (uint8_t i = 0; i < count; ++i) {
            TracerouteHop hop;
            hop.nodeNum = route[i];
            hop.snrKnown = i < snrCount && snr[i] != INT8_MIN;
            if (hop.snrKnown) hop.snr = snr[i] / 4.0f;
            out.push_back(hop);
        }
    };
    addHops(result.forward, event.route, event.routeCount, event.snrTowards, event.snrCount);
    addHops(result.back, event.back, event.backCount, event.snrBack, event.backSnrCount);

    size_t used = snprintf(result.text, sizeof(result.text), "Route (%u hops) to !%08x:",
                           (unsigned)event.routeCount + 1, (unsigned)event.from);
    const auto append = [&](const std::vector<TracerouteHop>& hops) {
        for (const auto& hop : hops) {
            if (used >= sizeof(result.text)) return;
            const MeshNode* node = findNode(hop.nodeNum);
            used += snprintf(result.text + used, sizeof(result.text) - used, " %s >", node ? node->shortName : "?");
        }
    };
    append(result.forward);
    if (!result.back.empty() && used < sizeof(result.text)) {
        used += snprintf(result.text + used, sizeof(result.text) - used, " | back:");
        append(result.back);
    }
    _lastTraceroute = result;
    UIEngine::getInstance().requestFullRefresh();
}

// ---------------------------------------------------------------- channels

static uint8_t channelHash(const char* name, const uint8_t* psk, uint8_t len) {
    uint8_t hash = 0;
    while (*name) hash ^= (uint8_t)*name++;
    while (len) hash ^= psk[--len];
    return hash;
}

void MeshService::refreshChannels() {
    _secondaryChannels.clear();
    _secondaryIndex.clear();
    for (uint8_t i = 1; i < Core::MAX_CHANNELS; ++i) {
        const auto& from = _settings.channels[i];
        if (!from.enabled) continue;
        ChannelConfig to = {};
        copyText(to.name, from.name);
        if (!to.name[0]) snprintf(to.name, sizeof(to.name), "Channel %u", i);
        memcpy(to.psk, from.psk, sizeof(to.psk));
        to.pskLen = from.pskLen;
        to.channelHash = channelHash(to.name, to.psk, to.pskLen);
        to.enabled = true;
        _secondaryChannels.push_back(to);
        _secondaryIndex.push_back(i);
    }
}

uint8_t MeshService::getChannelHash() const {
    const auto& primary = _settings.channels[0];
    return channelHash(primary.label, primary.psk, primary.pskLen);
}

bool MeshService::isPrimaryChannelDefaultPsk() const {
    const auto& primary = _settings.channels[0];
    return primary.pskLen == 16 && !memcmp(primary.psk, DEFAULT_KEY, 16);
}

void MeshService::setPrimaryChannelName(const char* name) {
    for (const auto& channel : _secondaryChannels)
        if (name && name[0] && !strcmp(name, channel.name)) return;
    auto& primary = _settings.channels[0];
    copyText(primary.name, name);
    copyText(primary.label, primary.name[0] ? primary.name : getPresetName(_settings.preset));
    changed(Core::ChangedChannels);
}

void MeshService::setPrimaryChannelPsk(const uint8_t* psk, uint8_t len) {
    if (len != 0 && len != 16 && len != 32) return;
    auto& primary = _settings.channels[0];
    memset(primary.psk, 0, sizeof(primary.psk));
    if (len) memcpy(primary.psk, psk, len);
    primary.pskLen = len;
    changed(Core::ChangedChannels);
}

bool MeshService::saveSecondaryChannel(size_t index, ChannelConfig channel) {
    channel.name[sizeof(channel.name) - 1] = '\0';
    channel.name[11] = '\0'; // official limit: 11 characters
    if (index > _secondaryChannels.size() || !channel.name[0] ||
        (channel.pskLen != 0 && channel.pskLen != 16 && channel.pskLen != 32)) return false;
    for (const char* ch = channel.name; *ch; ++ch)
        if (*ch == ',' || (unsigned char)*ch < 32) return false;
    // The chat view tells conversations apart by name.
    if (!strcmp(channel.name, getPrimaryChannelName()) || !strcmp(channel.name, getPresetName(_settings.preset))) return false;
    for (size_t i = 0; i < _secondaryChannels.size(); ++i)
        if (i != index && !strcmp(_secondaryChannels[i].name, channel.name)) return false;

    uint8_t slot = 0;
    if (index < _secondaryIndex.size()) {
        slot = _secondaryIndex[index];
    } else {
        for (uint8_t i = 1; i < Core::MAX_CHANNELS && !slot; ++i)
            if (!_settings.channels[i].enabled) slot = i;
    }
    if (!slot) return false;
    auto& to = _settings.channels[slot];
    to.enabled = true;
    to.primary = false;
    copyText(to.name, channel.name);
    copyText(to.label, channel.name);
    memcpy(to.psk, channel.psk, sizeof(to.psk));
    to.pskLen = channel.pskLen;
    refreshChannels();
    changed(Core::ChangedChannels);
    saveConfig();
    return true;
}

void MeshService::removeSecondaryChannel(size_t index) {
    if (index >= _secondaryIndex.size()) return;
    // Close the gap: official clients expect the enabled channels to be consecutive.
    for (uint8_t i = _secondaryIndex[index]; i + 1 < Core::MAX_CHANNELS; ++i) _settings.channels[i] = _settings.channels[i + 1];
    _settings.channels[Core::MAX_CHANNELS - 1] = {};
    refreshChannels();
    changed(Core::ChangedChannels);
    saveConfig();
}

bool MeshService::restoreSecondaryChannels() {
    std::vector<ChannelConfig> channels;
    if (!StorageManager::getInstance().loadSecondaryChannelBackup(channels)) return false;
    for (uint8_t i = 1; i < Core::MAX_CHANNELS; ++i) {
        auto& to = _settings.channels[i];
        to = {};
        if (i > channels.size()) continue;
        const auto& from = channels[i - 1];
        to.enabled = true;
        copyText(to.name, from.name);
        copyText(to.label, from.name);
        memcpy(to.psk, from.psk, sizeof(to.psk));
        to.pskLen = from.pskLen;
    }
    refreshChannels();
    changed(Core::ChangedChannels);
    saveConfig();
    return true;
}

// ---------------------------------------------------------------- settings

void MeshService::setLocalName(const char* longName, const char* shortName) {
    if (longName && longName[0]) copyText(_settings.longName, longName);
    if (shortName && shortName[0]) copyText(_settings.shortName, shortName);
    changed(Core::ChangedOwner);
}

void MeshService::setRadioRegion(RadioRegion region) {
    if (region == _settings.region) return;
    _settings.region = region;
    if (!Core::presetAllowed(region, _settings.preset)) {
        for (uint8_t preset = 0; preset < 32; ++preset)
            if (Core::presetAllowed(region, preset)) { _settings.preset = preset; break; }
    }
    changed(Core::ChangedLora);
}

void MeshService::setModemPreset(ModemPreset preset) {
    _settings.preset = preset;
    _settings.usePreset = true;
    if (!_settings.channels[0].name[0]) copyText(_settings.channels[0].label, getPresetName(preset));
    changed(Core::ChangedLora);
}

void MeshService::setFrequencySlot(uint16_t slot) {
    if (Core::slotFrequency(_settings.region, _settings.preset, slot) <= 0) return;
    _settings.slot = slot;
    changed(Core::ChangedLora);
}

int8_t MeshService::getTxPower() const {
    int8_t limit = 22; // SX1262 maximum
    for (const auto& region : Core::regions())
        if (region.code == _settings.region && region.maxPower && region.maxPower < limit) limit = region.maxPower;
    return _settings.txPower > 0 && _settings.txPower < limit ? _settings.txPower : limit;
}

void MeshService::setTxPower(int8_t powerDbm) { _settings.txPower = powerDbm; changed(Core::ChangedLora); }
void MeshService::setHopLimit(uint8_t hops) {
    _settings.hopLimit = std::min<uint8_t>(std::max<uint8_t>(hops, 1), 7);
    changed(Core::ChangedLora);
}
void MeshService::setOverrideDutyCycle(bool on) { _settings.overrideDutyCycle = on; changed(Core::ChangedLora); }
void MeshService::setNodeRole(NodeRole role) { _settings.role = (uint8_t)role; changed(Core::ChangedDevice); }

RebroadcastMode MeshService::getRebroadcastMode() const {
    if (_settings.rebroadcast == REBROADCAST_NONE) return RebroadcastMode::Off;
    return _settings.rebroadcast == REBROADCAST_KNOWN_ONLY ? RebroadcastMode::KnownOnly : RebroadcastMode::All;
}

void MeshService::setRebroadcastMode(RebroadcastMode mode) {
    _settings.rebroadcast = mode == RebroadcastMode::Off ? REBROADCAST_NONE
                          : mode == RebroadcastMode::KnownOnly ? REBROADCAST_KNOWN_ONLY : REBROADCAST_ALL;
    changed(Core::ChangedDevice);
}

void MeshService::setNodeInfoIntervalSec(uint32_t sec) { _settings.nodeInfoSecs = sec; changed(Core::ChangedDevice); }
void MeshService::setTelemetryIntervalSec(uint32_t sec) { _settings.telemetrySecs = sec; changed(Core::ChangedTelemetry); }
// The official default is used for 0, so "off" is the longest interval.
void MeshService::setPositionIntervalSec(uint32_t sec) { _settings.positionSecs = sec ? sec : UINT32_MAX; changed(Core::ChangedPosition); }
void MeshService::setNeighborInfoIntervalSec(uint32_t sec) { _settings.neighborSecs = sec; changed(Core::ChangedNeighbor); }

void MeshService::setBluetooth(bool enabled) {
    _settings.bluetooth = enabled;
    if (const uint32_t seq = Core::setBluetooth(enabled)) _waitForCommand = seq;
}

void MeshService::requestRadioEnabled(bool enabled) {
    _radioRequested = enabled;
    Core::setRadioAwake(enabled);
    Preferences prefs;
    if (prefs.begin("lora", false)) prefs.putBool("enabled", enabled);
}

// ---------------------------------------------------------------- clock

void MeshService::setTimezoneOffset(int8_t hours) {
    hours = std::min<int8_t>(std::max<int8_t>(hours, -12), 14);
    const int8_t delta = hours - _ui.timezoneOffset;
    _ui.timezoneOffset = hours;
    BSP::getInstance().setTimezoneOffset(hours);
    // The RTC holds local time: shift it so that UTC stays put.
    if (delta && BSP::getInstance().isRtcValid()) BSP::getInstance().addRtcSeconds((int32_t)delta * 3600);
    _settings.utcOffset = hours;
    changed(Core::ChangedDevice);
}

void MeshService::setMeshTimeSync(bool en) {
    if (!en) _pendingMeshTime = 0;
    _ui.meshTimeSync = en;
}

void MeshService::clockSetByUser() {
    if (BSP::getInstance().isRtcValid()) Core::setClock(BSP::getInstance().getRtcUnix(), true);
}

void MeshService::resolveMeshTime(bool accept) {
    if (!_pendingMeshTime) return;
    if (accept)
        BSP::getInstance().syncRtcFromUnix(_pendingMeshTime + (millis() - _meshTimeOfferedAt) / 1000, _ui.timezoneOffset);
    _pendingMeshTime = 0;
    _meshTimeDecisionAt = millis() | 1;
}

// Keeps the hardware clock in step with the official one. Time from the phone is trusted; time that
// only another node vouches for asks first if it disagrees with a clock that is already set.
void MeshService::syncClock() {
    const uint32_t now = millis();
    if (now - _clockCheckAt < 5000) return;
    _clockCheckAt = now;
    const uint32_t utc = _status.utc;
    if (utc < VALID_EPOCH || _pendingMeshTime) return;
    auto& bsp = BSP::getInstance();
    const bool valid = bsp.isRtcValid();
    if (valid && std::abs((int64_t)utc - bsp.getRtcUnix()) <= 2) return;
    if (_status.utcFromMesh) {
        if (!_ui.meshTimeSync) return;
        if (valid) {
            if (!_meshTimeDecisionAt || now - _meshTimeDecisionAt >= 600000) {
                _pendingMeshTime = utc;
                _meshTimeOfferedAt = now;
            }
            return;
        }
    }
    bsp.syncRtcFromUnix(utc, _ui.timezoneOffset);
}

} // namespace Orchid
