#pragma once

#include <Arduino.h>
#include <deque>
#include <string>
#include <vector>
#include "bridge/core.h"
#include "bridge/firmware_version.h"
#include "storage_manager.h"

namespace Orchid {

constexpr uint32_t NODENUM_BROADCAST = 0xFFFFFFFF;
constexpr size_t MAX_MESSAGES = 50;

// Official Meshtastic numbers (RegionCode and ModemPreset).
using RadioRegion = uint8_t;
using ModemPreset = uint8_t;
constexpr RadioRegion REGION_UNSET = 0;

enum class NodeRole : uint8_t {
    Client = 0,
    ClientMute = 1,
    Router = 2
};

// Managed-flooding participation. ALL relays everything relayable (decodable and opaque),
// KNOWN_ONLY only packets whose sender is already in the NodeDB, OFF never relays other nodes.
enum class RebroadcastMode : uint8_t {
    All = 0,
    KnownOnly = 1,
    Off = 2
};

struct MeshNode {
    uint32_t nodeNum = 0;
    char idStr[12] = "";      // "!xxxxxxxx"
    char longName[32] = "";
    char shortName[8] = "";
    float snr = 0.0f;
    float rssi = 0.0f;
    uint8_t battery = 0;      // 0..100%, 0 = unknown, over 100 = plugged in
    float voltage = 0.0f;     // Battery voltage in Volts (e.g. 4.12V)
    uint8_t role = 0;         // NodeRole (0=Client, 1=ClientMute, 2=Router)
    uint32_t lastHeard = 0;   // millis()
    bool hasPosition = false;
    double lat = 0.0;
    double lon = 0.0;
    int32_t alt = 0;
    double distanceKm = 0.0;  // Relative to local node
    double bearingDeg = 0.0;
    uint8_t publicKey[32] = {0};
    bool hasPublicKey = false;
    uint8_t hwModel = 0;
    bool isLicensed = false;
    bool isUnmessagable = false;
    uint8_t hopsAway = 0;
    uint8_t channelIndex = 0;
    bool keyVerified = false;   // checked in person
    bool favorite = false;
    bool ignored = false;
    bool muted = false;
    bool hopsKnown = false;
    uint8_t mac[6] = {0};
    bool hasMac = false;
    bool hasEnvMetrics = false;
    float temperature = 0.0f;   // °C (EnvironmentMetrics); NAN when not measured, like the next two
    float humidity = 0.0f;      // % (EnvironmentMetrics)
    float pressure = 0.0f;      // hPa (EnvironmentMetrics)
    float iaq = 0.0f;           // IAQ index (EnvironmentMetrics.iaq)
    float pm25 = 0.0f;          // PM2.5 ug/m3 (AirQualityMetrics)
    char statusText[41] = "";   // NODE_STATUS_APP string set by the peer
    uint32_t lastNodeInfoReply = 0; // millis() of last unicast NodeInfo reply to this peer
    uint32_t lastHeardEpoch = 0;    // unix time of the last packet (0 = unknown, or millis-only)
};

// Waypoint received over the mesh (WAYPOINT_APP). Drawn on the map view.
struct MeshWaypoint {
    uint32_t id = 0;
    uint32_t fromNode = 0;
    double lat = 0.0;
    double lon = 0.0;
    char name[31] = "";
    uint32_t expire = 0;
    uint32_t receivedAt = 0;
};

struct TracerouteHop {
    uint32_t nodeNum = 0;
    float snr = 0.0f;
    bool snrKnown = false;
};

struct TracerouteResult {
    bool valid = false;
    bool pending = false;
    uint32_t target = 0;
    uint32_t startMillis = 0;
    std::vector<TracerouteHop> forward;
    std::vector<TracerouteHop> back;
    char text[192] = "";
};

// The last thing asked of a node from its page, and what came of it.
struct NodeRequest {
    uint32_t id = 0; // 0 = nothing is being waited for
    uint32_t node = 0;
    uint32_t startMillis = 0;
    char text[64] = "";
};

struct ChatMessage {
    uint32_t id = 0;
    uint32_t fromNode = 0;
    uint32_t toNode = NODENUM_BROADCAST;
    char senderShort[8] = "";
    // Holds the longest text the radio can carry (223 B); the old 160 B cut longer messages both in
    // the bubble and in the CSV/NVS history.
    char text[224] = "";
    uint32_t timestamp = 0;
    float snr = 0.0f;
    float rssi = 0.0f;
    bool isOutgoing = false;
    bool isRead = false;
    bool isAcked = false;
    bool isFailed = false;
    bool isSending = false;
    bool isRelayed = false; // direct message: a neighbor passed it on, the recipient has not answered yet
    char timeStr[8] = "";
    char channelPreset[16] = "";
    uint32_t seq = 0;
};

// What the screens see of the mesh. Lives entirely on the UI task: it holds copies of the official
// state, refreshed by update(), and turns UI actions into commands for the official firmware.
class MeshService {
public:
    static MeshService& getInstance() {
        static MeshService instance;
        return instance;
    }

    bool init();
    void update();

    // Identity
    uint32_t getLocalNodeNum() const { return _status.nodeNum; }
    const char* getLocalIdStr() const { return _localIdStr; }
    const char* getLocalLongName() const { return _settings.longName; }
    const char* getLocalShortName() const { return _settings.shortName; }
    void setLocalName(const char* longName, const char* shortName);
    bool hasPkiKeys() const { return _status.hasKey; }
    uint32_t getPkiKeyFingerprint() const;
    const uint8_t* getPublicKey() const { return _status.hasKey ? _status.publicKey : nullptr; } // 32 bytes
    void regenerateIdentity() { Core::newIdentity(); }

    // Messaging
    bool sendBroadcastMessage(const char* text, const char* channelName = nullptr);
    bool sendDirectMessage(uint32_t toNode, const char* text);
    const std::deque<ChatMessage>& getBroadcastMessages() const { return _broadcastMessages; }
    const std::deque<ChatMessage>& getDirectMessages() const { return _directMessages; }
    std::vector<ChatMessage> getBroadcastMessagesForPreset(const char* preset) const;
    std::vector<ChatMessage> getDirectMessages(uint32_t nodeNum) const;
    uint32_t getDirectMessageCount(uint32_t nodeNum) const;
    uint32_t getBroadcastMessageCountForPreset(const char* preset) const;
    uint32_t getConversationMessageCount() const;
    uint32_t getUnreadCount() const { return _unreadCount; }
    uint32_t getUnreadCountForChannel(const char* preset) const;
    uint32_t getUnreadCountForNode(uint32_t nodeNum) const;
    void markChannelMessagesRead(const char* preset);
    void markDirectMessagesRead(uint32_t nodeNum);
    void clearChatHistory();

    // Nodes, local node first, then most recently heard
    const std::vector<MeshNode>& getNodes() const { return _nodes; } // without ignored ones
    const std::vector<MeshNode>& getIgnoredNodes() const { return _ignoredNodes; }
    bool nodeAction(uint32_t node, Core::NodeAction action);
    const NodeRequest& getNodeRequest() const { return _nodeRequest; }
    const MeshNode* findNode(uint32_t nodeNum) const;
    uint32_t getNodeAgeSeconds(const MeshNode& node) const;
    static void formatAgeLabel(uint32_t seconds, char* out, size_t outLen);
    void clearDiscoveredNodes();
    void updateLocalPosition(double lat, double lon, int32_t alt);
    const std::vector<MeshWaypoint>& getWaypoints() const { return _waypoints; }
    bool sendTraceroute(uint32_t dest);
    const TracerouteResult& getLastTraceroute() const { return _lastTraceroute; }
    void broadcastNodeInfo() { Core::announce(); }
    void broadcastPosition() { Core::announcePosition(); }

    // Channels. Index 0 is the primary one, whose label follows the modem preset.
    const char* getPrimaryChannelName() const { return _settings.channels[0].label; }
    const char* getPrimaryChannelNameRaw() const { return _settings.channels[0].name; }
    uint8_t getPrimaryChannelPskLen() const { return _settings.channels[0].pskLen; }
    const uint8_t* getPrimaryChannelPsk() const { return _settings.channels[0].psk; }
    void setPrimaryChannelName(const char* name);
    void setPrimaryChannelPsk(const uint8_t* psk, uint8_t len);
    bool isPrimaryChannelDefaultPsk() const;
    const std::vector<ChannelConfig>& getSecondaryChannels() const { return _secondaryChannels; }
    bool saveSecondaryChannel(size_t index, ChannelConfig channel);
    void removeSecondaryChannel(size_t index);
    bool restoreSecondaryChannels();
    uint8_t getChannelHash() const;

    // Radio settings
    RadioRegion getRadioRegion() const { return _settings.region; }
    void setRadioRegion(RadioRegion region);
    ModemPreset getModemPreset() const { return _settings.preset; }
    void setModemPreset(ModemPreset preset);
    static const char* getPresetName(ModemPreset preset) { return Core::presetName(preset, false); }
    uint16_t getFrequencySlot() const { return _settings.slot; }
    void setFrequencySlot(uint16_t slot);
    float getFrequency() const {
        return _changed || _status.frequency <= 0
            ? Core::slotFrequency(_settings.region, _settings.preset, _settings.slot) : _status.frequency;
    }
    int8_t getTxPower() const;
    void setTxPower(int8_t powerDbm);
    uint8_t getHopLimit() const { return _settings.hopLimit; }
    void setHopLimit(uint8_t hops);
    bool overridesDutyCycle() const { return _settings.overrideDutyCycle; }
    void setOverrideDutyCycle(bool on);
    uint8_t getRegionDutyCyclePct() const { return _status.regionDutyCycle; }
    uint8_t getEffectiveDutyCyclePct() const { return _settings.overrideDutyCycle ? 100 : _status.regionDutyCycle; }
    float getHourlyAirtimePct() const { return _status.airtimeTx; }
    float getChannelUtilization() const { return _status.channelUtilization; }
    bool isTxLimited() const { return !_status.txAllowed; }

    // Node behaviour
    NodeRole getNodeRole() const { return static_cast<NodeRole>(_settings.role); }
    void setNodeRole(NodeRole role);
    RebroadcastMode getRebroadcastMode() const;
    void setRebroadcastMode(RebroadcastMode mode);
    uint32_t getNodeInfoIntervalSec() const { return _settings.nodeInfoSecs; }
    void setNodeInfoIntervalSec(uint32_t sec);
    uint32_t getTelemetryIntervalSec() const { return _settings.telemetrySecs; }
    void setTelemetryIntervalSec(uint32_t sec);
    uint32_t getPositionIntervalSec() const { return _settings.positionSecs == UINT32_MAX ? 0 : _settings.positionSecs; }
    void setPositionIntervalSec(uint32_t sec);
    uint32_t getNeighborInfoIntervalSec() const { return _settings.neighborSecs; }
    void setNeighborInfoIntervalSec(uint32_t sec);
    bool bluetoothEnabled() const { return _settings.bluetooth; }
    void setBluetooth(bool enabled);
    bool restarting() const { return _status.restarting; }
    bool bluetoothConnected() const { return _status.bluetoothConnected; }

    // Radio state
    void requestRadioEnabled(bool enabled);
    bool radioRequested() const { return _radioRequested; }
    bool isRadioActive() const { return _status.radioOk && !_status.radioSleeping; }
    bool radioOperational() const { return isRadioActive(); }
    void suspendRadio() { Core::setRadioAwake(false); }
    void resumeRadio() { Core::setRadioAwake(_radioRequested); }
    bool isRxActive() const { return recent(_status.lastRxMillis); }
    bool isTxActive() const { return recent(_status.lastTxMillis); }

    // Diagnostics
    uint32_t getRxGood() const { return _status.rxGood; }
    uint32_t getRxBad() const { return _status.rxBad; }
    uint32_t getTxTotal() const { return _status.txGood; }
    uint32_t getRelayCount() const { return _status.txRelay; }
    uint32_t getLastRxMillis() const { return _status.lastRxMillis; }
    uint32_t getLastTxMillis() const { return _status.lastTxMillis; }

    // Clock
    int8_t getTimezoneOffset() const { return _ui.timezoneOffset; }
    void setTimezoneOffset(int8_t hours);
    bool getMeshTimeSync() const { return _ui.meshTimeSync; }
    void setMeshTimeSync(bool en);
    uint32_t getPendingMeshTime() const { return _pendingMeshTime; }
    void resolveMeshTime(bool accept);
    void clockSetByUser(); // the RTC was changed on the device: tell the mesh side

    // Device-only settings
    uint8_t getFrontlight() const { return _ui.frontlight; }
    void setFrontlight(uint8_t fl) { _ui.frontlight = (fl > 100) ? 100 : fl; }
    uint8_t getPowerBtnAction() const { return _ui.powerBtnAction; }
    void setPowerBtnAction(uint8_t act) { _ui.powerBtnAction = (act <= 3) ? act : 1; }
    // Minutes without touch or buttons before Standby, 0 = never
    uint8_t getAutoStandbyMin() const { return _autoStandbyMin; }
    void setAutoStandbyMin(uint8_t minutes) { _autoStandbyMin = minutes; }
    bool getPhoneInStandby() const { return _phoneInStandby; }
    void setPhoneInStandby(bool on) { _phoneInStandby = on; }
    bool getClockLandscape() const { return _ui.clockLandscape; }
    void setClockLandscape(bool en) { _ui.clockLandscape = en; }
    bool getClockFlip180() const { return _ui.clockFlip180; }
    void setClockFlip180(bool en) { _ui.clockFlip180 = en; }
    bool getMapDarkTheme() const { return _ui.mapDarkTheme; }
    void setMapDarkTheme(bool en) { _ui.mapDarkTheme = en; }
    bool showStatusBar() const { return _ui.showStatusBar; }
    void setShowStatusBar(bool visible) { _ui.showStatusBar = visible; }
    bool showNavBar() const { return _ui.showNavBar; }
    void setShowNavBar(bool visible) { _ui.showNavBar = visible; }
    bool showDrawerHandle() const { return _ui.showDrawerHandle; }
    void setShowDrawerHandle(bool visible) { _ui.showDrawerHandle = visible; }

    // Saves the device settings and sends pending mesh settings to the official firmware.
    bool saveConfig();
    bool settingsSaveFailed() const { return _settingsSaveFailed; }

private:
    MeshService() = default;

    static bool recent(uint32_t at) { return at && millis() - at < 2000; }
    void changed(uint32_t what);
    void refreshNodes();
    void refreshChannels();
    void syncClock();
    void importOldSettings(const SettingsConfig& old);
    void handleText(const Core::Event& event);
    void handleDelivery(const Core::Event& event);
    void handleTraceroute(const Core::Event& event);
    void appendLiveMessage(std::deque<ChatMessage>& history, const ChatMessage& message);
    void addMessage(const ChatMessage& message);
    ChatMessage newOutgoing(uint32_t id, uint32_t to, uint8_t channel, const char* text) const;
    bool sendMessage(uint32_t to, uint8_t channel, const char* text);
    const char* channelLabel(uint8_t index) const;
    void recountUnread();

    Core::Settings _settings = {};
    Core::Status _status = {};
    uint32_t _changed = 0;        // sections edited but not sent yet
    uint32_t _changedAt = 0;
    uint32_t _waitForCommand = 0; // ignore settings snapshots older than this command
    uint32_t _nodeGeneration = 0;
    uint32_t _refreshAt = 0;
    char _localIdStr[12] = "";

    SettingsConfig _ui = {};      // device settings; its mesh fields keep the values of MonoMesh 1.x
    // Kept outside SettingsConfig, whose stored layout must not change.
    uint8_t _autoStandbyMin = 2;
    bool _phoneInStandby = false;
    bool _settingsSaveFailed = false;
    bool _radioRequested = true;

    std::vector<MeshNode> _nodes;
    std::vector<MeshNode> _ignoredNodes;
    NodeRequest _nodeRequest;
    std::vector<ChannelConfig> _secondaryChannels;
    std::vector<uint8_t> _secondaryIndex; // official channel index of each entry above
    std::vector<MeshWaypoint> _waypoints;
    std::deque<ChatMessage> _broadcastMessages;
    std::deque<ChatMessage> _directMessages;
    uint32_t _unreadCount = 0;
    uint32_t _messageSeq = 0;
    TracerouteResult _lastTraceroute;
    uint32_t _tracerouteId = 0;

    uint32_t _pendingMeshTime = 0;
    uint32_t _meshTimeOfferedAt = 0;
    uint32_t _meshTimeDecisionAt = 0;
    uint32_t _clockCheckAt = 0;
};

} // namespace Orchid
