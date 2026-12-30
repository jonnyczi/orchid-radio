// Official-firmware side of the bridge. Everything here runs on the Arduino loop task unless noted.
#include "bridge/core.h"
#include "bridge/gps_sleep.h"
#include "bridge/naps.h"
#include "bridge/profile.h"
#include "bridge/settings_table.h"

#include "BluetoothStatus.h"
#include "Channels.h"
#include "DisplayFormatters.h"
#include "MeshRadio.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "PowerFSM.h"
#include "PowerFSMThread.h"
#include "RadioLibInterface.h"
#include "Router.h"
#include "airtime.h"
#include "concurrency/OSThread.h"
#include "gps/GeoCoord.h"
#include "gps/RTC.h"
#include "main.h"
#include "mesh/PositionPrecision.h"
#include "mesh/generated/meshtastic/admin.pb.h"
#include "mesh/Default.h"
#include "mesh/MeshModule.h"
#include "mesh/mesh-pb-constants.h"
#include "modules/NodeInfoModule.h"
#include "modules/PositionModule.h"
#include "power/PowerBank.h"
#include "sleep.h"
#include <algorithm>
#include <atomic>
#include <deque>
#ifdef ARCH_ESP32
#include "nimble/NimbleBluetooth.h"
#include <driver/gpio.h>
#endif
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <unordered_map>

// From patches/: ours to define or set, because no official hook covers them.
extern bool bluetoothPaused;                                      // main-esp32.cpp
extern void (*phonePacketObserver)(const meshtastic_MeshPacket &p); // MeshService.cpp
extern long (*loopDelayHook)(long);                               // main.cpp
extern void (*clientNotificationObserver)(const meshtastic_ClientNotification &n); // MeshService.cpp
#if defined(ARCH_ESP32) && !MESHTASTIC_EXCLUDE_GPS
#define REST_GPS 1
#include <esp_attr.h>
#include <esp_rtc_time.h>
extern void (*gpsPowerObserver)(bool searching, uint32_t sleepMs); // GPS.cpp, like the next one
extern uint32_t (*gpsStartDelay)();
extern uint32_t gpsLeastIntervalMs; // GPSUpdateScheduling.cpp
#ifndef GPS_SERIAL_PORT
#define GPS_SERIAL_PORT Serial1
#endif
#endif

namespace Orchid::Core {
#ifdef LCD_TEST_PORT
std::atomic<bool> sleepWithUsb{false};
std::atomic<uint32_t> sleeps{0}, sleptMs{0};
#endif
namespace {

#ifdef M5STACK_CARDPUTER_ADV
// The side button and the keyboard's interrupt line. There is no power chip; pins 1-3 belong to the LoRa cap.
constexpr uint8_t KEY1 = 0, KEY2 = 11, PMIC_IRQ = 0;
#else
constexpr uint8_t KEY1 = 2, KEY2 = 3, PMIC_IRQ = 1;
#endif

struct Lock {
    explicit Lock(SemaphoreHandle_t m) : mutex(m) { xSemaphoreTake(mutex, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex); }
    SemaphoreHandle_t mutex;
};

enum class Op : uint8_t {
    Settings, Text, Traceroute, Position, Announce, AnnouncePosition, ResetNodes, NewIdentity, Bluetooth, PauseBluetooth, Clock, RadioAwake, Save,
    NodeAction, VerifyStart, VerifyNumber, VerifyFinish, RemoteOpen, RemoteChannels, RemoteChange,
    ProfileSave, ProfileLoad, SectionOpen, FieldChange
};

struct Command {
    Op op;
    uint32_t seq;
    uint32_t id, to;
    uint32_t value;
    int32_t a, b, c;
    void *data; // heap block owned by the command
};

SemaphoreHandle_t stateMutex;
QueueHandle_t commands;
QueueHandle_t events; // holds Event*
std::atomic<uint32_t> nextSeq{1};
std::atomic<bool> started{false};
std::atomic<uint32_t> pin{NO_PIN};
std::atomic<bool> pocket{false};
std::atomic<bool> pocketPhone{false};
std::atomic<bool> napping{false}; // the processor sleeps between two Bluetooth checks: nobody may wake it often
std::atomic<bool> wifiActive{false};
std::atomic<bool> powerOffWanted{false};
std::atomic<uint32_t> keyWakes{0};
#ifdef POWER_TRACE
std::atomic<uint32_t> tracedAppPacket{0}; // port, whether it counts as a user action, counter
#endif
std::atomic<uint32_t> appUsedAt{0}; // millis() of the last thing the user did in the app
std::atomic<bool> tapped{false};
std::atomic<uint32_t> idleUntil{0}; // millis(), 0 = the UI is busy
std::atomic<uint16_t> batteryMv{0};
std::atomic<bool> usbPresent{false};
std::atomic<uint32_t> asleepMs{0}, awakeMs[(int)Awake::Count] = {};
std::atomic<uint32_t> powerPackets{0}, naps{0};
std::atomic<bool> napsWanted{true}, gpsRestWanted{false};
std::atomic<bool> gpsSearching{false}, gpsAsleep{false}, bluetoothOn{false};
std::atomic<uint8_t> gpsRest{0};

std::string profileOut; // under stateMutex, like the next one
bool profileReady = false;
bool profileLoading = false; // loop task only

Settings settingsCopy;
Status statusCopy;
std::vector<Node> nodesCopy;
NodeQuery wantedNodes;      // under stateMutex, like the next one
uint32_t wantedNodesSeq = 0;
std::atomic<bool> nodesWanted{false};

constexpr size_t PACKET_LOG = 16;
Packet packetLog[PACKET_LOG]; // under stateMutex
size_t packetCount = 0;

std::unordered_map<uint32_t, float> lastRssi;
std::atomic<uint32_t> lastRx{0};
uint32_t lastTx = 0;
uint32_t lastOwnSend = 0;
uint32_t applied = 0;
bool radioAwake = true;

template <size_t N> void copyText(char (&dst)[N], const char *src)
{
    strncpy(dst, src ? src : "", N - 1);
    dst[N - 1] = '\0';
}

void fillChannel(Channel &to, const meshtastic_Channel &from, const char *label)
{
    memset(&to, 0, sizeof(to));
    to.enabled = from.role != meshtastic_Channel_Role_DISABLED;
    to.primary = from.role == meshtastic_Channel_Role_PRIMARY;
    copyText(to.name, from.settings.name);
    copyText(to.label, label);
    to.positionBits = from.settings.has_module_settings ? from.settings.module_settings.position_precision : 0;
    const auto &psk = from.settings.psk;
    if (psk.size == 1 && psk.bytes[0]) {
        memcpy(to.psk, defaultpsk, sizeof(defaultpsk));
        to.psk[sizeof(defaultpsk) - 1] += psk.bytes[0] - 1;
        to.pskLen = sizeof(defaultpsk);
    } else if (psk.size > 1) {
        to.pskLen = psk.size <= 16 ? 16 : 32;
        memcpy(to.psk, psk.bytes, std::min<size_t>(psk.size, sizeof(to.psk)));
    }
}

/// Writes our form of a channel over `to`, which keeps its MQTT and mute flags.
void storeChannel(meshtastic_Channel &to, const Channel &from, size_t index)
{
    to.index = index;
    to.has_settings = true;
    to.role = !from.enabled  ? meshtastic_Channel_Role_DISABLED
              : from.primary ? meshtastic_Channel_Role_PRIMARY
                             : meshtastic_Channel_Role_SECONDARY;
    copyText(to.settings.name, from.name);
    to.settings.has_module_settings = true;
    to.settings.module_settings.position_precision = from.positionBits;
    to.settings.psk.size = from.pskLen;
    memcpy(to.settings.psk.bytes, from.psk, from.pskLen);
    if (from.pskLen == sizeof(defaultpsk) && !memcmp(from.psk, defaultpsk, sizeof(defaultpsk))) {
        to.settings.psk.size = 1; // the short form other nodes and the app recognise
        to.settings.psk.bytes[0] = 1;
    }
}

void logPacket(const Packet &packet)
{
    Lock lock(stateMutex);
    packetLog[packetCount++ % PACKET_LOG] = packet;
}

void fillPeer(Event &e)
{
    const bool ours = e.from == nodeDB->getNodeNum();
    const auto *node = nodeDB->getMeshNode(ours && !isBroadcast(e.to) ? e.to : e.from);
    if (node && nodeInfoLiteHasUser(node)) {
        copyText(e.peerShort, node->short_name);
        copyText(e.peerLong, node->long_name);
    }
}

bool pushEvent(const Event &event)
{
    auto *copy = new (std::nothrow) Event(event);
    if (copy && xQueueSend(events, &copy, 0) == pdTRUE) {
        Naps::notify();
        return true;
    }
    delete copy;
    LOG_WARN("UI event queue full, event dropped");
    return false;
}

// ---------------------------------------------------------------- incoming

const char *errorText(meshtastic_Routing_Error error)
{
    switch (error) {
    case meshtastic_Routing_Error_MAX_RETRANSMIT:
        return "no reply";
    case meshtastic_Routing_Error_NO_CHANNEL:
        return "no common channel";
    case meshtastic_Routing_Error_DUTY_CYCLE_LIMIT:
        return "duty cycle limit";
    case meshtastic_Routing_Error_RATE_LIMIT_EXCEEDED:
        return "sent too fast";
    case meshtastic_Routing_Error_TOO_LARGE:
        return "too long";
    case meshtastic_Routing_Error_NO_INTERFACE:
        return "radio off";
    case meshtastic_Routing_Error_PKI_FAILED:
    case meshtastic_Routing_Error_PKI_UNKNOWN_PUBKEY:
    case meshtastic_Routing_Error_PKI_SEND_FAIL_PUBLIC_KEY:
        return "key problem";
    case meshtastic_Routing_Error_NOT_AUTHORIZED:
    case meshtastic_Routing_Error_ADMIN_PUBLIC_KEY_UNAUTHORIZED:
        return "this device is not an admin there";
    case meshtastic_Routing_Error_ADMIN_BAD_SESSION_KEY:
        return "session expired, try again";
    case meshtastic_Routing_Error_NO_RESPONSE:
        return "it does not share this";
    default:
        return "not delivered";
    }
}

/// The latest packets sent for our own screens, to tell their replies from those the phone asked for.
uint32_t ownRequests[8] = {}, ownRequestCount = 0;
void rememberRequest(uint32_t id) { ownRequests[ownRequestCount++ % 8] = id; }
bool wasAskedHere(uint32_t id) { return std::find(std::begin(ownRequests), std::end(ownRequests), id) != std::end(ownRequests); }

void remoteAnswered(const meshtastic_MeshPacket &mp);
void remoteOutcome(uint32_t id, uint32_t from, meshtastic_Routing_Error error);

/// Sees broadcasts, everything addressed to us, and our own local traffic.
class Listener : public MeshModule
{
  public:
    Listener() : MeshModule("Orchid") { loopbackOk = true; }

    static bool isMuted(const meshtastic_MeshPacket &mp)
    {
        const auto &channel = channels.getByIndex(mp.channel);
        return nodeInfoLiteIsMuted(nodeDB->getMeshNode(getFrom(&mp))) ||
               (isBroadcast(mp.to) && channel.settings.has_module_settings && channel.settings.module_settings.is_muted);
    }

  protected:
    bool wantPacket(const meshtastic_MeshPacket *) override { return true; }

    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override
    {
        if (mp.which_payload_variant != meshtastic_MeshPacket_decoded_tag)
            return ProcessMessage::CONTINUE;
        const uint32_t from = getFrom(&mp);
        if (!isFromUs(&mp)) {
            lastRx = millis();
            ++powerPackets;
            if (mp.rx_rssi && lastRssi.size() < 2 * MAX_UI_NODES)
                lastRssi[from] = mp.rx_rssi;
        }

        Event e = {};
        e.id = mp.id;
        e.from = from;
        e.to = mp.to;
        fillPeer(e);
        Packet seen = {millis(), from, mp.to, isFromUs(&mp) ? PacketKind::Sent : PacketKind::Received, (uint8_t)std::min<int>(mp.decoded.portnum, 255),
                       (int8_t)mp.rx_snr, getHopsAway(mp), ""};
        copyText(seen.name, e.peerShort);
        logPacket(seen);
        e.channel = mp.channel;
        e.snr = mp.rx_snr;
        e.rssi = mp.rx_rssi;
        const auto &payload = mp.decoded.payload;
        switch (mp.decoded.portnum) {
        case meshtastic_PortNum_TEXT_MESSAGE_APP:
        case meshtastic_PortNum_ALERT_APP:
            if (!payload.size)
                break;
            e.type = EventType::Text;
            e.emoji = mp.decoded.emoji;
            e.replyTo = mp.decoded.reply_id;
            e.muted = !isFromUs(&mp) && isMuted(mp);
            memcpy(e.text, payload.bytes, std::min<size_t>(payload.size, MAX_TEXT));
            pushEvent(e);
            break;
        case meshtastic_PortNum_ROUTING_APP: {
            if (!mp.decoded.request_id || !isToUs(&mp))
                break;
            meshtastic_Routing routing = meshtastic_Routing_init_default;
            if (!pb_decode_from_bytes(payload.bytes, payload.size, &meshtastic_Routing_msg, &routing) ||
                routing.which_variant != meshtastic_Routing_error_reason_tag)
                break;
            e.id = mp.decoded.request_id;
            e.asked = wasAskedHere(e.id);
            const bool ok = routing.error_reason == meshtastic_Routing_Error_NONE;
            remoteOutcome(e.id, from, routing.error_reason);
            e.type = ok ? EventType::Delivered : EventType::Failed;
            e.noReply = routing.error_reason == meshtastic_Routing_Error_MAX_RETRANSMIT;
            if (!ok)
                copyText(e.text, errorText(routing.error_reason));
            pushEvent(e);
            break;
        }
        case meshtastic_PortNum_TRACEROUTE_APP: {
            if (!mp.decoded.request_id || !isToUs(&mp))
                break;
            meshtastic_RouteDiscovery route = meshtastic_RouteDiscovery_init_default;
            if (!pb_decode_from_bytes(payload.bytes, payload.size, &meshtastic_RouteDiscovery_msg, &route))
                break;
            e.type = EventType::Traceroute;
            e.id = mp.decoded.request_id;
            e.asked = wasAskedHere(e.id);
            e.routeCount = route.route_count;
            e.snrCount = route.snr_towards_count;
            e.backCount = route.route_back_count;
            e.backSnrCount = route.snr_back_count;
            memcpy(e.route, route.route, sizeof(e.route));
            memcpy(e.back, route.route_back, sizeof(e.back));
            memcpy(e.snrTowards, route.snr_towards, sizeof(e.snrTowards));
            memcpy(e.snrBack, route.snr_back, sizeof(e.snrBack));
            pushEvent(e);
            break;
        }
        case meshtastic_PortNum_WAYPOINT_APP: {
            meshtastic_Waypoint waypoint = meshtastic_Waypoint_init_default;
            if (!pb_decode_from_bytes(payload.bytes, payload.size, &meshtastic_Waypoint_msg, &waypoint))
                break;
            e.type = EventType::Waypoint;
            e.id = waypoint.id;
            e.latI = waypoint.latitude_i;
            e.lonI = waypoint.longitude_i;
            e.expire = waypoint.expire;
            copyText(e.text, waypoint.name);
            pushEvent(e);
            break;
        }
        case meshtastic_PortNum_ADMIN_APP:
            remoteAnswered(mp);
            break;
        case meshtastic_PortNum_TELEMETRY_APP: {
            // The official code keeps other nodes' weather only while this node sends weather of its own.
            static meshtastic_Telemetry t;
            t = meshtastic_Telemetry_init_default;
            if (!isFromUs(&mp) && pb_decode_from_bytes(payload.bytes, payload.size, &meshtastic_Telemetry_msg, &t) &&
                t.which_variant == meshtastic_Telemetry_environment_metrics_tag) {
                const auto &env = t.variant.environment_metrics;
                if (env.has_temperature || env.has_relative_humidity || env.has_barometric_pressure) // else a request
                    nodeDB->updateTelemetry(from, t, RX_SRC_RADIO);
            }
        }
            [[fallthrough]];
        case meshtastic_PortNum_NODEINFO_APP:
        case meshtastic_PortNum_POSITION_APP:
            if (!mp.decoded.request_id || !isToUs(&mp) || isFromUs(&mp))
                break;
            e.type = EventType::Answer;
            e.id = mp.decoded.request_id;
            e.asked = wasAskedHere(e.id);
            pushEvent(e);
            break;
        default:
            break;
        }
        return ProcessMessage::CONTINUE;
    }
};

// ---------------------------------------------------------------- snapshots

int8_t utcOffsetFromTz()
{
    // We write "<+08>-8". Anything else (a zone with daylight saving set by the app) is evaluated now.
    time_t now = getValidTime(RTCQualityDevice);
    if (!now || !*config.device.tzdef)
        return INT8_MIN;
    // The official code applies a new zone only at boot; until then localtime() would use the old one.
    static char inUse[sizeof(config.device.tzdef)] = "";
    if (strcmp(inUse, config.device.tzdef)) {
        copyText(inUse, config.device.tzdef);
        setenv("TZ", inUse, 1);
        tzset();
    }
    struct tm local;
    localtime_r(&now, &local);
    const int64_t asUtc = (int64_t)gm_mktime(&local);
    return (int8_t)((asUtc - (int64_t)now) / 3600);
}

void snapshotSettings()
{
    Settings s;
    memset(&s, 0, sizeof(s)); // padding too: the UI compares whole structs
    copyText(s.longName, owner.long_name);
    copyText(s.shortName, owner.short_name);
    s.region = config.lora.region;
    s.preset = config.lora.modem_preset;
    s.usePreset = config.lora.use_preset;
    s.slot = RadioInterface::resolveFrequencySlot(config.lora, channels.getPrimary().name);
    s.txPower = config.lora.tx_power;
    s.hopLimit = Default::getConfiguredOrDefaultHopLimit(config.lora.hop_limit);
    s.txEnabled = config.lora.tx_enabled;
    s.overrideDutyCycle = config.lora.override_duty_cycle;
    s.role = config.device.role;
    s.rebroadcast = config.device.rebroadcast_mode;
    s.nodeInfoSecs = Default::getConfiguredOrDefault(config.device.node_info_broadcast_secs, default_node_info_broadcast_secs);
    s.telemetrySecs = Default::getConfiguredOrDefault(moduleConfig.telemetry.device_update_interval, default_telemetry_broadcast_interval_secs);
    s.positionSecs = Default::getConfiguredOrDefault(config.position.position_broadcast_secs, default_broadcast_interval_secs);
    s.neighborSecs = moduleConfig.neighbor_info.enabled
                         ? Default::getConfiguredOrDefault(moduleConfig.neighbor_info.update_interval, default_neighbor_info_broadcast_secs)
                         : 0;
    s.bluetooth = config.bluetooth.enabled;
    s.utcOffset = utcOffsetFromTz();
    for (size_t i = 0; i < MAX_CHANNELS && i < channels.getNumChannels(); ++i) {
        fillChannel(s.channels[i], channels.getByIndex(i), channels.getName(i));
    }
    Lock lock(stateMutex);
    settingsCopy = s;
    statusCopy.appliedCommand = applied;
}

void snapshotStatus()
{
    Status s = {};
    s.nodeNum = nodeDB->getNodeNum();
    s.hasKey = config.security.public_key.size == 32;
    if (s.hasKey)
        memcpy(s.publicKey, config.security.public_key.bytes, 32);
    auto *radio = RadioLibInterface::instance;
    s.radioOk = radio != nullptr;
    s.radioSleeping = !radioAwake;
    if (radio) {
        s.frequency = radio->getFreq();
        s.rxGood = radio->rxGood;
        s.rxBad = radio->rxBad;
        s.txGood = radio->txGood;
        s.txRelay = radio->txRelay;
        static uint32_t seenRelays = 0;
        if (radio->txRelay != seenRelays) {
            seenRelays = radio->txRelay;
            logPacket({millis(), 0, 0, PacketKind::Relayed, 0, 0, -1, ""});
        }
        static uint32_t seenTx = 0;
        if (radio->txGood != seenTx || radio->isSending()) {
            seenTx = radio->txGood;
            lastTx = millis();
        }
    }
    if (airTime) {
        s.channelUtilization = airTime->channelUtilizationPercent();
        s.airtimeTx = airTime->utilizationTXPercent();
    }
    s.regionDutyCycle = (uint8_t)std::min(100.0f, getEffectiveDutyCycle());
    s.txAllowed = airTime && airTime->isTxAllowedAirUtil() && config.lora.region != meshtastic_Config_LoRaConfig_RegionCode_UNSET;
    s.bluetoothConnected = bluetoothStatus->getConnectionState() == meshtastic::BluetoothStatus::ConnectionState::CONNECTED;
#ifdef ARCH_ESP32 // without a PIN the official code never reports the connection
    if (config.bluetooth.mode == meshtastic_Config_BluetoothConfig_PairingMode_NO_PIN)
        s.bluetoothConnected = nimbleBluetooth && nimbleBluetooth->isConnected();
#endif
    s.restarting = rebootAtMsec != 0;
    s.lastRxMillis = lastRx;
    s.lastTxMillis = lastTx;
    s.utc = getValidTime(RTCQualityFromNet);
    s.utcFromMesh = getRTCQuality() == RTCQualityFromNet;
    s.appliedCommand = applied;
    s.hasPosition = localPosition.latitude_i || localPosition.longitude_i;
    s.latI = localPosition.latitude_i;
    s.lonI = localPosition.longitude_i;
    s.satellites = localPosition.sats_in_view;
    Lock lock(stateMutex);
    s.nodeGeneration = statusCopy.nodeGeneration;
    s.nodeQuery = statusCopy.nodeQuery;
    s.nodeTotal = statusCopy.nodeTotal;
    statusCopy = s;
}

void fillNode(Node &out, const meshtastic_NodeInfoLite &in)
{
    out.num = in.num;
    if (nodeInfoLiteHasUser(&in)) {
        copyText(out.longName, in.long_name);
        copyText(out.shortName, in.short_name);
    }
    out.snr = in.snr;
    const auto rssi = lastRssi.find(in.num);
    out.rssi = rssi == lastRssi.end() ? 0 : rssi->second;
    out.lastHeardEpoch = in.last_heard;
    out.role = in.role;
    out.hopsAway = in.has_hops_away ? in.hops_away : 0;
    out.channel = in.channel;
    out.hwModel = in.hw_model;
    out.licensed = nodeInfoLiteIsLicensed(&in);
    out.unmessagable = nodeInfoLiteHasIsUnmessagable(&in) && nodeInfoLiteIsUnmessagable(&in);
    out.hopsKnown = in.has_hops_away;
    out.keyVerified = nodeInfoLiteIsKeyManuallyVerified(&in);
    out.favorite = nodeInfoLiteIsFavorite(&in);
    out.ignored = nodeInfoLiteIsIgnored(&in);
    out.muted = nodeInfoLiteIsMuted(&in);
    out.hasKey = in.public_key.size == 32;
    if (out.hasKey)
        memcpy(out.key, in.public_key.bytes, 32);

    meshtastic_PositionLite position;
    if (nodeDB->copyNodePosition(in.num, position) && (position.latitude_i || position.longitude_i)) {
        out.hasPosition = true;
        out.latI = position.latitude_i;
        out.lonI = position.longitude_i;
        out.altitude = position.altitude;
    }
    meshtastic_DeviceMetrics metrics;
    if (nodeDB->copyNodeTelemetry(in.num, metrics)) {
        out.hasBattery = metrics.has_battery_level;
        out.battery = std::min<uint32_t>(metrics.battery_level, 101);
        out.voltage = metrics.has_voltage ? metrics.voltage : 0;
    }
    meshtastic_EnvironmentMetrics env;
    if (nodeDB->copyNodeEnvironment(in.num, env)) {
        out.temperature = env.has_temperature ? env.temperature : NAN;
        out.humidity = env.has_relative_humidity ? env.relative_humidity : NAN;
        out.pressure = env.has_barometric_pressure ? env.barometric_pressure : NAN;
        out.iaq = env.has_iaq ? env.iaq : 0;
        out.hasEnvironment = env.has_temperature || env.has_relative_humidity || env.has_barometric_pressure;
    }
    meshtastic_StatusMessage status;
    if (nodeDB->copyNodeStatus(in.num, status))
        copyText(out.status, status.status);
}

bool matches(const meshtastic_NodeInfoLite &node, const char *find)
{
    if (!*find)
        return true;
    char id[12];
    snprintf(id, sizeof(id), "!%08x", (unsigned)node.num);
    return strcasestr(id, find) ||
           (nodeInfoLiteHasUser(&node) && (strcasestr(node.long_name, find) || strcasestr(node.short_name, find)));
}

void snapshotNodes()
{
    NodeQuery query;
    uint32_t querySeq;
    {
        Lock lock(stateMutex);
        query = wantedNodes;
        querySeq = wantedNodesSeq;
        nodesWanted = false;
    }
    struct Item {
        const meshtastic_NodeInfoLite *node;
        float key; // smaller comes first
    };
    std::vector<Item> order;
    const size_t count = nodeDB->getNumMeshNodes();
    order.reserve(query.only ? 1 : count);
    const uint32_t self = nodeDB->getNodeNum();
    for (size_t i = 0; i < count; ++i) {
        const auto *node = nodeDB->getMeshNodeByIndex(i);
        if (!node || !node->num)
            continue;
        if (query.only) {
            if (node->num == query.only)
                order.push_back({node, 0});
            continue;
        }
        if ((node->num == self && !query.selfFirst) || !matches(*node, query.find))
            continue;
        float key = 0;
        if (query.withPosition || query.sort == NodeSort::Distance) {
            meshtastic_PositionLite p;
            if (nodeDB->copyNodePosition(node->num, p) && (p.latitude_i || p.longitude_i)) {
                key = GeoCoord::latLongToMeter(localPosition.latitude_i * 1e-7, localPosition.longitude_i * 1e-7,
                                               p.latitude_i * 1e-7, p.longitude_i * 1e-7);
            } else if (query.withPosition) {
                continue;
            } else {
                key = INFINITY;
            }
        }
        if (query.sort == NodeSort::Signal)
            // Only a direct node's signal says something about that node.
            key = (node->has_hops_away ? node->hops_away * 100.0f : 1000.0f) - node->snr;
        else if (query.sort != NodeSort::Distance)
            key = 0;
        order.push_back({node, key});
    }
    std::sort(order.begin(), order.end(), [self, &query](const Item &a, const Item &b) {
        if ((a.node->num == self) != (b.node->num == self))
            return a.node->num == self;
        if (query.favoritesFirst && nodeInfoLiteIsFavorite(a.node) != nodeInfoLiteIsFavorite(b.node))
            return nodeInfoLiteIsFavorite(a.node);
        if (a.key != b.key)
            return a.key < b.key;
        if (query.sort == NodeSort::Name) {
            if (const int by = strcasecmp(a.node->long_name, b.node->long_name))
                return by < 0;
        }
        return a.node->last_heard != b.node->last_heard ? a.node->last_heard > b.node->last_heard : a.node->num < b.node->num;
    });
    const size_t total = order.size();
    order.erase(order.begin(), order.begin() + std::min<size_t>(query.only ? 0 : query.first, total));
    if (order.size() > MAX_UI_NODES)
        order.resize(MAX_UI_NODES);

    std::vector<Node> fresh(order.size());
    for (size_t i = 0; i < order.size(); ++i)
        fillNode(fresh[i], *order[i].node);

    Lock lock(stateMutex);
    statusCopy.nodeTotal = total;
    statusCopy.nodeQuery = querySeq;
    if (fresh.size() == nodesCopy.size() && !memcmp(fresh.data(), nodesCopy.data(), fresh.size() * sizeof(Node)))
        return;
    nodesCopy.swap(fresh);
    ++statusCopy.nodeGeneration;
}

// ---------------------------------------------------------------- commands

/// Same path as a settings change from the app.
void admin(meshtastic_AdminMessage &message)
{
    static meshtastic_MeshPacket p;
    p = meshtastic_MeshPacket_init_default;
    p.to = nodeDB->getNodeNum();
    p.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p.decoded.portnum = meshtastic_PortNum_ADMIN_APP;
    p.decoded.payload.size =
        pb_encode_to_bytes(p.decoded.payload.bytes, sizeof(p.decoded.payload.bytes), &meshtastic_AdminMessage_msg, &message);
    service->handleToRadio(p);
}

void setConfig(pb_size_t which, const meshtastic_LocalConfig &want)
{
    static meshtastic_AdminMessage m;
    m = meshtastic_AdminMessage_init_default;
    m.which_payload_variant = meshtastic_AdminMessage_set_config_tag;
    auto &c = m.set_config;
    c.which_payload_variant = which;
    if (which == meshtastic_Config_lora_tag)
        c.payload_variant.lora = want.lora;
    else if (which == meshtastic_Config_device_tag)
        c.payload_variant.device = want.device;
    else if (which == meshtastic_Config_position_tag)
        c.payload_variant.position = want.position;
    admin(m);
}

void applySettingsNow(const Settings &s, uint32_t changed)
{
    static meshtastic_AdminMessage m;
    // Not wrapped in an edit transaction: committing one always reboots, while a single change
    // reboots only when the official code needs it to.
    static meshtastic_LocalConfig want;
    want = config;
    if (changed & ChangedOwner) {
        m = meshtastic_AdminMessage_init_default;
        m.which_payload_variant = meshtastic_AdminMessage_set_owner_tag;
        m.set_owner = owner;
        copyText(m.set_owner.long_name, s.longName);
        copyText(m.set_owner.short_name, s.shortName);
        admin(m);
    }
    if (changed & ChangedChannels) {
        for (size_t i = 0; i < MAX_CHANNELS; ++i) {
            const Channel &from = s.channels[i];
            const meshtastic_Channel &old = channels.getByIndex(i);
            m = meshtastic_AdminMessage_init_default;
            m.which_payload_variant = meshtastic_AdminMessage_set_channel_tag;
            meshtastic_Channel &to = m.set_channel;
            to = old;
            storeChannel(to, from, i);
            if (!from.enabled && old.role == meshtastic_Channel_Role_DISABLED)
                continue;
            admin(m);
        }
    }
    if (changed & ChangedLora) {
        const bool moved = want.lora.region != s.region || want.lora.modem_preset != s.preset;
        const uint16_t current = RadioInterface::resolveFrequencySlot(config.lora, channels.getPrimary().name);
        want.lora.region = (meshtastic_Config_LoRaConfig_RegionCode)s.region;
        want.lora.modem_preset = (meshtastic_Config_LoRaConfig_ModemPreset)s.preset;
        want.lora.use_preset = s.usePreset;
        want.lora.tx_power = s.txPower;
        want.lora.hop_limit = s.hopLimit;
        want.lora.override_duty_cycle = s.overrideDutyCycle;
        if (moved) { // a slot that somebody chose stays with another preset, if it exists there; 0 = official default
            if (want.lora.region != config.lora.region || !slotFrequency(s.region, s.preset, want.lora.channel_num))
                want.lora.channel_num = 0;
        } else if (s.slot != current)
            want.lora.channel_num = s.slot;
        setConfig(meshtastic_Config_lora_tag, want);
    }
    if (changed & ChangedDevice) {
        want.device.role = (meshtastic_Config_DeviceConfig_Role)s.role;
        want.device.rebroadcast_mode = (meshtastic_Config_DeviceConfig_RebroadcastMode)s.rebroadcast;
        want.device.node_info_broadcast_secs = s.nodeInfoSecs;
        if (s.utcOffset != INT8_MIN && s.utcOffset != utcOffsetFromTz())
            snprintf(want.device.tzdef, sizeof(want.device.tzdef), "<%+03d>%+d", s.utcOffset, -s.utcOffset);
        setConfig(meshtastic_Config_device_tag, want);
    }
    if (changed & ChangedPosition) {
        want.position.position_broadcast_secs = s.positionSecs;
        setConfig(meshtastic_Config_position_tag, want);
    }
    if (changed & ChangedTelemetry) {
        m = meshtastic_AdminMessage_init_default;
        m.which_payload_variant = meshtastic_AdminMessage_set_module_config_tag;
        m.set_module_config.which_payload_variant = meshtastic_ModuleConfig_telemetry_tag;
        m.set_module_config.payload_variant.telemetry = moduleConfig.telemetry;
        m.set_module_config.payload_variant.telemetry.device_update_interval = s.telemetrySecs;
        admin(m);
    }
    if (changed & ChangedNeighbor) {
        m = meshtastic_AdminMessage_init_default;
        m.which_payload_variant = meshtastic_AdminMessage_set_module_config_tag;
        m.set_module_config.which_payload_variant = meshtastic_ModuleConfig_neighbor_info_tag;
        m.set_module_config.payload_variant.neighbor_info = moduleConfig.neighbor_info;
        m.set_module_config.payload_variant.neighbor_info.enabled = s.neighborSecs != 0;
        if (s.neighborSecs)
            m.set_module_config.payload_variant.neighbor_info.update_interval = s.neighborSecs;
        admin(m);
    }
}

void fail(uint32_t id, const char *reason)
{
    Event e = {};
    e.type = EventType::Failed;
    e.id = id;
    e.asked = true;
    copyText(e.text, reason);
    pushEvent(e);
}

void sendPacket(const Command &c, meshtastic_PortNum port, const char *text)
{
    meshtastic_MeshPacket *p = router->allocForSending();
    if (!p) {
        fail(c.id, "out of memory");
        return;
    }
    lastOwnSend = millis();
    rememberRequest(c.id);
    p->id = c.id;
    p->to = c.to;
    p->channel = c.value;
    p->decoded.portnum = port;
    p->want_ack = true;
    p->decoded.reply_id = c.a;
    p->decoded.emoji = c.b;
    if (text) {
        p->decoded.payload.size = std::min(strlen(text), sizeof(p->decoded.payload.bytes));
        memcpy(p->decoded.payload.bytes, text, p->decoded.payload.size);
    } else {
        p->decoded.want_response = true; // an empty RouteDiscovery encodes to nothing
    }
    // ccToPhone: the message shows up in the app as well.
    const ErrorCode res = service->sendToMesh(p, RX_SRC_LOCAL, true);
    if (res != ERRNO_OK && res != ERRNO_SHOULD_RELEASE)
        fail(c.id, "not sent");
}

void requestFrom(const Command &c, NodeAction what)
{
    const auto *node = nodeDB->getMeshNode(c.to);
    meshtastic_MeshPacket *p = router->allocForSending();
    if (!p) {
        fail(c.id, "out of memory");
        return;
    }
    lastOwnSend = millis();
    rememberRequest(c.id);
    p->id = c.id;
    p->to = c.to;
    p->channel = node ? node->channel : 0;
    p->want_ack = true;
    p->decoded.want_response = true;
    auto &payload = p->decoded.payload;
    if (what == NodeAction::RequestInfo) {
        p->decoded.portnum = meshtastic_PortNum_NODEINFO_APP;
        meshtastic_User user = owner;
        payload.size = pb_encode_to_bytes(payload.bytes, sizeof(payload.bytes), &meshtastic_User_msg, &user);
    } else if (what == NodeAction::RequestPosition) {
        // Carries our position only if this channel already gets it. Asking must not give it away.
        p->decoded.portnum = meshtastic_PortNum_POSITION_APP;
        const uint32_t bits = getPositionPrecisionForChannel(p->channel);
        if (bits && (localPosition.latitude_i || localPosition.longitude_i)) {
            meshtastic_Position position = localPosition;
            applyPositionPrecision(position, bits);
            payload.size = pb_encode_to_bytes(payload.bytes, sizeof(payload.bytes), &meshtastic_Position_msg, &position);
        }
    } else {
        p->decoded.portnum = meshtastic_PortNum_TELEMETRY_APP;
        meshtastic_Telemetry telemetry = meshtastic_Telemetry_init_zero;
        telemetry.which_variant = meshtastic_Telemetry_device_metrics_tag;
        payload.size = pb_encode_to_bytes(payload.bytes, sizeof(payload.bytes), &meshtastic_Telemetry_msg, &telemetry);
    }
    const ErrorCode res = service->sendToMesh(p, RX_SRC_LOCAL, false);
    if (res != ERRNO_OK && res != ERRNO_SHOULD_RELEASE)
        fail(c.id, "not sent");
}

void nodeActionNow(const Command &c)
{
    static meshtastic_AdminMessage m;
    m = meshtastic_AdminMessage_init_default;
    const auto action = (NodeAction)c.value;
    switch (action) {
    case NodeAction::Favorite:
        m.which_payload_variant = meshtastic_AdminMessage_set_favorite_node_tag;
        break;
    case NodeAction::Unfavorite:
        m.which_payload_variant = meshtastic_AdminMessage_remove_favorite_node_tag;
        break;
    case NodeAction::Ignore:
        m.which_payload_variant = meshtastic_AdminMessage_set_ignored_node_tag;
        break;
    case NodeAction::Unignore:
        m.which_payload_variant = meshtastic_AdminMessage_remove_ignored_node_tag;
        break;
    case NodeAction::ToggleMute:
        m.which_payload_variant = meshtastic_AdminMessage_toggle_muted_node_tag;
        break;
    case NodeAction::Remove:
        m.which_payload_variant = meshtastic_AdminMessage_remove_by_nodenum_tag;
        break;
    default:
        requestFrom(c, action);
        return;
    }
    m.set_favorite_node = c.to; // the same union member type for all of them
    admin(m);
}

// ---------------------------------------------------------------- key verification

Verification verification;   // under stateMutex
uint64_t verifyNonce = 0;    // loop task only
uint32_t verifyStageAt = 0;

void setVerification(VerifyStage stage, const char *name = nullptr, uint32_t number = 0, const char *code = nullptr)
{
    Lock lock(stateMutex);
    verification.stage = stage;
    verification.wrongNumber = false;
    if (name)
        copyText(verification.name, name);
    verification.number = number;
    copyText(verification.code, code);
    verifyStageAt = millis();
}

void verifyAdmin(meshtastic_KeyVerificationAdmin_MessageType type, uint32_t node, uint32_t number)
{
    static meshtastic_AdminMessage m;
    m = meshtastic_AdminMessage_init_default;
    m.which_payload_variant = meshtastic_AdminMessage_key_verification_tag;
    m.key_verification.message_type = type;
    m.key_verification.remote_nodenum = node;
    m.key_verification.nonce = verifyNonce;
    m.key_verification.has_security_number = type == meshtastic_KeyVerificationAdmin_MessageType_PROVIDE_SECURITY_NUMBER;
    m.key_verification.security_number = number;
    admin(m);
}

void onClientNotification(const meshtastic_ClientNotification &n)
{
    switch (n.which_payload_variant) {
    case meshtastic_ClientNotification_key_verification_number_request_tag:
        verifyNonce = n.payload_variant.key_verification_number_request.nonce;
        setVerification(VerifyStage::EnterNumber, n.payload_variant.key_verification_number_request.remote_longname);
        break;
    case meshtastic_ClientNotification_key_verification_number_inform_tag: {
        const auto &inform = n.payload_variant.key_verification_number_inform;
        verifyNonce = inform.nonce;
        setVerification(VerifyStage::ShowNumber, inform.remote_longname, inform.security_number);
        break;
    }
    case meshtastic_ClientNotification_key_verification_final_tag: {
        const auto &final = n.payload_variant.key_verification_final;
        verifyNonce = final.nonce;
        setVerification(VerifyStage::Compare, final.remote_longname, 0, final.verification_characters);
        break;
    }
    default:
        if (n.type == meshtastic_ClientNotification_NotificationType_PROTECTED_NODE_LIMIT_REACHED ||
            n.type == meshtastic_ClientNotification_NotificationType_KEY_VERIFICATION_LICENSED_UNAVAILABLE) {
            Event e = {};
            e.type = EventType::Notice;
            copyText(e.text, n.message);
            pushEvent(e);
        }
    }
}

void updateVerification()
{
    const uint32_t age = millis() - verifyStageAt;
    if (verification.stage == VerifyStage::None)
        return;
    if (verification.stage == VerifyStage::Checking && age > 3000) {
        // The official code says nothing when the number was wrong: it just keeps waiting.
        setVerification(VerifyStage::EnterNumber);
        Lock lock(stateMutex);
        verification.wrongNumber = true;
    } else if (age > 60000) { // it gives up at the same moment, also silently
        setVerification(VerifyStage::None);
    }
}

// ---------------------------------------------------------------- remote administration

/// Sends one request at a time and waits for its answer: the mesh is slow, and the other node only
/// accepts a change that carries the session key from a recent answer.
class RemoteAdmin
{
    struct Step {
        meshtastic_AdminMessage message;
        const char *done; // set for a change, null for a read
    };
    std::deque<Step> steps;
    uint32_t pendingId = 0, sentAt = 0, keyAt = 0;
    bool retried = false; // the current change already got a second session key
    meshtastic_AdminMessage_session_passkey_t key = {};
    // Whole sections, because a change has to send all of one back.
    meshtastic_User user = {};
    meshtastic_Config_DeviceConfig device = {};
    meshtastic_Config_LoRaConfig lora = {};
    meshtastic_Channel channel[MAX_CHANNELS] = {};
    Remote state = {}; // loop task's copy
    int section = -1;  // of the detailed settings

    void publish()
    {
        state.busy = pendingId || !steps.empty();
        Lock lock(stateMutex);
        shared = state;
        if (sectionState.node) {
            sectionState.busy = state.busy;
            copyText(sectionState.error, state.error);
            copyText(sectionState.done, state.done);
        }
    }

    void read(pb_size_t which, uint32_t value)
    {
        steps.emplace_back();
        Step &step = steps.back();
        step.message = meshtastic_AdminMessage_init_default;
        step.message.which_payload_variant = which;
        step.done = nullptr;
        if (which == meshtastic_AdminMessage_get_config_request_tag)
            step.message.get_config_request = (meshtastic_AdminMessage_ConfigType)value;
        else if (which == meshtastic_AdminMessage_get_module_config_request_tag)
            step.message.get_module_config_request = (meshtastic_AdminMessage_ModuleConfigType)value;
        else if (which == meshtastic_AdminMessage_get_channel_request_tag)
            step.message.get_channel_request = value;
        else
            step.message.get_owner_request = true; // same type for the other reads
    }

    void send()
    {
        Step &step = steps.front();
        if (step.done && (!keyAt || millis() - keyAt > 120000)) { // keys last 5 minutes on the other side
            keyAt = 0;
            read(meshtastic_AdminMessage_get_owner_request_tag, 0);
            std::rotate(steps.begin(), steps.end() - 1, steps.end());
            return send();
        }
        if (step.done)
            step.message.session_passkey = key;
        static meshtastic_MeshPacket p;
        p = meshtastic_MeshPacket_init_default;
        p.id = pendingId = generatePacketId();
        p.to = state.node;
        p.which_payload_variant = meshtastic_MeshPacket_decoded_tag;
        p.pki_encrypted = true;
        p.want_ack = true;
        p.decoded.portnum = meshtastic_PortNum_ADMIN_APP;
        p.decoded.want_response = !step.done;
        p.decoded.payload.size = pb_encode_to_bytes(p.decoded.payload.bytes, sizeof(p.decoded.payload.bytes),
                                                    &meshtastic_AdminMessage_msg, &step.message);
        sentAt = lastOwnSend = millis();
        service->handleToRadio(p); // also tells the official code to expect the answer
    }

    void finish(const char *error)
    {
        pendingId = 0;
        if (error) {
            copyText(state.error, error);
            if (steps.front().done) { // what we hold is not what that node has: it must be read again
                Lock lock(stateMutex);
                if (sectionState.node)
                    sectionState.ready = false;
            }
            steps.clear();
        } else {
            if (steps.front().done)
                copyText(state.done, steps.front().done);
            steps.pop_front();
        }
        publish();
    }

    void change(meshtastic_AdminMessage &message, const char *done)
    {
        steps.push_back({message, done});
        retried = false;
        state.error[0] = state.done[0] = '\0';
    }

  public:
    Remote shared = {}; // under stateMutex, like the next two
    SectionState sectionState = {};
    Table::Data sectionData = {};

    void openSection(uint32_t node, uint8_t which)
    {
        if (which >= sectionCount() || (node && node != state.node))
            return;
        section = which;
        state.error[0] = state.done[0] = '\0';
        {
            Lock lock(stateMutex);
            sectionState = {};
            sectionState.node = node;
            sectionState.section = which;
            if (!node) {
                Table::fromOwn(which, sectionData);
                sectionState.ready = true;
                return;
            }
        }
        read(Table::isModule(which) ? meshtastic_AdminMessage_get_module_config_request_tag : meshtastic_AdminMessage_get_config_request_tag,
             Table::requestType(which));
        publish();
    }

    void changeField(uint8_t which, uint8_t index, const FieldValue &value)
    {
        const auto *entry = Table::entry(which, index);
        static meshtastic_AdminMessage m;
        {
            Lock lock(stateMutex);
            if (!entry || which != section || !sectionState.ready)
                return;
            sectionState.error[0] = sectionState.done[0] = '\0';
            if (!Table::store(*entry, value, sectionData)) {
                copyText(sectionState.error, "that value is not possible");
                return;
            }
            Table::toChange(which, sectionData, m);
            if (!sectionState.node)
                copyText(sectionState.done, "Saved");
        }
        if (!sectionState.node) {
            admin(m);
            return;
        }
        // The short list shows some of the same settings.
        if (m.which_payload_variant == meshtastic_AdminMessage_set_config_tag) {
            if (m.set_config.which_payload_variant == meshtastic_Config_lora_tag)
                lora = m.set_config.payload_variant.lora;
            else if (m.set_config.which_payload_variant == meshtastic_Config_device_tag)
                device = m.set_config.payload_variant.device;
        }
        change(m, "Saved");
        refresh();
        publish();
    }

    void open(uint32_t node)
    {
        steps.clear();
        pendingId = keyAt = 0;
        state = {};
        state.node = node;
        section = -1;
        {
            Lock lock(stateMutex);
            sectionState = {};
        }
        if (node) {
            meshtastic_NodeInfoLite_public_key_t known;
            if (!nodeDB->copyPublicKey(node, known)) {
                copyText(state.error, "its key is not known yet");
            } else {
                read(meshtastic_AdminMessage_get_owner_request_tag, 0);
                read(meshtastic_AdminMessage_get_config_request_tag, meshtastic_AdminMessage_ConfigType_DEVICE_CONFIG);
                read(meshtastic_AdminMessage_get_config_request_tag, meshtastic_AdminMessage_ConfigType_LORA_CONFIG);
                read(meshtastic_AdminMessage_get_device_metadata_request_tag, 0);
            }
        }
        publish();
    }

    void readChannels()
    {
        if (!state.node)
            return;
        state.error[0] = '\0';
        state.channelsHave = 0;
        for (size_t i = 0; i < MAX_CHANNELS; ++i)
            read(meshtastic_AdminMessage_get_channel_request_tag, i + 1); // 1-based on the wire
        publish();
    }

    void apply(const Remote &wanted, RemoteSet what, uint8_t index)
    {
        if (!state.node || wanted.node != state.node || index >= MAX_CHANNELS)
            return;
        static meshtastic_AdminMessage m;
        m = meshtastic_AdminMessage_init_default;
        const uint8_t needs = what == RemoteSet::Name ? HaveOwner : what == RemoteSet::Role ? HaveDevice
                              : what == RemoteSet::Channel || what == RemoteSet::Reboot ? 0 : HaveLora;
        if ((state.have & needs) != needs || (what == RemoteSet::Channel && !(state.channelsHave & (1 << index)))) {
            // Sending a section we never read would overwrite the rest of it with defaults.
            copyText(state.error, "read its settings first");
            publish();
            return;
        }
        switch (what) {
        case RemoteSet::Name:
            copyText(user.long_name, wanted.longName);
            copyText(user.short_name, wanted.shortName);
            m.which_payload_variant = meshtastic_AdminMessage_set_owner_tag;
            m.set_owner = user;
            change(m, "Name changed");
            break;
        case RemoteSet::Role:
            device.role = (meshtastic_Config_DeviceConfig_Role)wanted.role;
            m.which_payload_variant = meshtastic_AdminMessage_set_config_tag;
            m.set_config.which_payload_variant = meshtastic_Config_device_tag;
            m.set_config.payload_variant.device = device;
            change(m, "Role changed");
            break;
        case RemoteSet::Region:
        case RemoteSet::Preset:
        case RemoteSet::HopLimit:
        case RemoteSet::TxPower:
            if (what == RemoteSet::Region) {
                lora.region = (meshtastic_Config_LoRaConfig_RegionCode)wanted.region;
                lora.channel_num = 0;
            } else if (what == RemoteSet::Preset) {
                lora.modem_preset = (meshtastic_Config_LoRaConfig_ModemPreset)wanted.preset;
                lora.use_preset = true;
                if (!slotFrequency(lora.region, lora.modem_preset, lora.channel_num))
                    lora.channel_num = 0;
            } else if (what == RemoteSet::HopLimit) {
                lora.hop_limit = wanted.hopLimit;
            } else {
                lora.tx_power = wanted.txPower;
            }
            m.which_payload_variant = meshtastic_AdminMessage_set_config_tag;
            m.set_config.which_payload_variant = meshtastic_Config_lora_tag;
            m.set_config.payload_variant.lora = lora;
            change(m, "Radio settings changed");
            break;
        case RemoteSet::Channel:
            storeChannel(channel[index], wanted.channels[index], index);
            m.which_payload_variant = meshtastic_AdminMessage_set_channel_tag;
            m.set_channel = channel[index];
            change(m, "Channel changed");
            break;
        case RemoteSet::Reboot:
            m.which_payload_variant = meshtastic_AdminMessage_reboot_seconds_tag;
            m.reboot_seconds = 5;
            change(m, "Restarting in 5 seconds");
            break;
        }
        // Show the wanted values right away; a failure is reported and "refresh" reads them again.
        refresh();
        publish();
    }

    void refresh()
    {
        if (state.have & HaveOwner) {
            copyText(state.longName, user.long_name);
            copyText(state.shortName, user.short_name);
        }
        if (state.have & HaveDevice)
            state.role = device.role;
        if (state.have & HaveLora) {
            state.region = lora.region;
            state.preset = lora.modem_preset;
            state.usePreset = lora.use_preset;
            state.hopLimit = lora.hop_limit;
            state.txPower = lora.tx_power;
        }
        for (size_t i = 0; i < MAX_CHANNELS; ++i) {
            if (!(state.channelsHave & (1 << i)))
                continue;
            const char *name = channel[i].settings.name;
            fillChannel(state.channels[i], channel[i], *name ? name : presetName(state.preset, false));
        }
    }

    void answered(const meshtastic_MeshPacket &mp)
    {
        // Encrypted with the other node's key, from the node we asked, and naming our request.
        if (!pendingId || mp.decoded.request_id != pendingId || getFrom(&mp) != state.node || !mp.pki_encrypted)
            return;
        static meshtastic_AdminMessage m;
        m = meshtastic_AdminMessage_init_default;
        if (!pb_decode_from_bytes(mp.decoded.payload.bytes, mp.decoded.payload.size, &meshtastic_AdminMessage_msg, &m))
            return;
        if (m.session_passkey.size) {
            key = m.session_passkey;
            keyAt = millis() | 1;
        }
        if (section >= 0) {
            Lock lock(stateMutex);
            if (sectionState.node && Table::fromAnswer(section, m, sectionData))
                sectionState.ready = true;
        }
        switch (m.which_payload_variant) {
        case meshtastic_AdminMessage_get_module_config_response_tag:
            break;
        case meshtastic_AdminMessage_get_owner_response_tag:
            user = m.get_owner_response;
            state.have |= HaveOwner;
            break;
        case meshtastic_AdminMessage_get_config_response_tag:
            if (m.get_config_response.which_payload_variant == meshtastic_Config_device_tag) {
                device = m.get_config_response.payload_variant.device;
                state.have |= HaveDevice;
            } else if (m.get_config_response.which_payload_variant == meshtastic_Config_lora_tag) {
                lora = m.get_config_response.payload_variant.lora;
                state.have |= HaveLora;
            }
            break;
        case meshtastic_AdminMessage_get_channel_response_tag: {
            const uint8_t i = m.get_channel_response.index;
            if (i < MAX_CHANNELS) {
                channel[i] = m.get_channel_response;
                state.channelsHave |= 1 << i;
            }
            break;
        }
        case meshtastic_AdminMessage_get_device_metadata_response_tag:
            copyText(state.firmware, m.get_device_metadata_response.firmware_version);
            state.have |= HaveMetadata;
            break;
        default:
            return;
        }
        refresh();
        finish(nullptr);
    }

    void outcome(uint32_t id, uint32_t from, meshtastic_Routing_Error error)
    {
        if (!pendingId || id != pendingId)
            return;
        if (error == meshtastic_Routing_Error_ADMIN_BAD_SESSION_KEY && steps.front().done && keyAt && !retried) {
            // It restarted since, for example to apply the previous change: get a new key and repeat.
            retried = true;
            keyAt = pendingId = 0;
        } else if (error != meshtastic_Routing_Error_NONE)
            finish(errorText(error));
        else if (from == state.node && steps.front().done) // for a read, the answer itself is the confirmation
            finish(nullptr);
    }

    void run()
    {
        if (pendingId && millis() - sentAt > 45000)
            finish("no answer");
        if (!pendingId && !steps.empty())
            send();
    }
};
RemoteAdmin remote;

void remoteAnswered(const meshtastic_MeshPacket &mp) { remote.answered(mp); }
void remoteOutcome(uint32_t id, uint32_t from, meshtastic_Routing_Error error) { remote.outcome(id, from, error); }

void sleepRadio(bool awake)
{
    auto *radio = RadioLibInterface::instance;
    if (!radio || awake == radioAwake)
        return;
    radioAwake = awake;
    if (awake)
        radio->reconfigure();
    else
        radio->sleep();
}

void execute(const Command &c)
{
    static meshtastic_AdminMessage m;
    switch (c.op) {
    case Op::Settings:
        applySettingsNow(*static_cast<Settings *>(c.data), c.value);
        break;
    case Op::Text:
        sendPacket(c, meshtastic_PortNum_TEXT_MESSAGE_APP, static_cast<const char *>(c.data));
        break;
    case Op::Traceroute:
        sendPacket(c, meshtastic_PortNum_TRACEROUTE_APP, nullptr);
        break;
    case Op::Position:
        m = meshtastic_AdminMessage_init_default;
        m.which_payload_variant = meshtastic_AdminMessage_set_fixed_position_tag;
        m.set_fixed_position.has_latitude_i = m.set_fixed_position.has_longitude_i = m.set_fixed_position.has_altitude = true;
        m.set_fixed_position.latitude_i = c.a;
        m.set_fixed_position.longitude_i = c.b;
        m.set_fixed_position.altitude = c.c;
        admin(m);
        break;
    case Op::ProfileSave: {
        std::string data = Profile::save(c.value);
        Lock lock(stateMutex);
        profileOut.swap(data);
        profileReady = true;
        break;
    }
    case Op::ProfileLoad:
        profileLoading = Profile::load(std::string(static_cast<const char *>(c.data), c.value), (LoadPart)c.a);
        break;
    case Op::Announce:
        if (nodeInfoModule)
            nodeInfoModule->sendOurNodeInfo();
        break;
    case Op::AnnouncePosition:
        if (positionModule)
            positionModule->sendOurPosition();
        break;
    case Op::ResetNodes:
        m = meshtastic_AdminMessage_init_default;
        m.which_payload_variant = meshtastic_AdminMessage_nodedb_reset_tag;
        m.nodedb_reset = true;
        admin(m);
        break;
    case Op::NewIdentity:
        if (nodeDB->generateCryptoKeyPair()) {
            nodeDB->saveToDisk(SEGMENT_CONFIG | SEGMENT_DEVICESTATE | SEGMENT_NODEDATABASE);
            rebootAtMsec = millis() + 2000;
        }
        break;
    case Op::Bluetooth:
        if (config.bluetooth.enabled == (bool)c.value)
            break;
        config.bluetooth.enabled = c.value; // syncBluetooth() does the rest
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        break;
    case Op::PauseBluetooth:
        wifiActive = c.value;
        break;
    case Op::Clock: {
        struct timeval tv = {.tv_sec = (time_t)c.value, .tv_usec = 0};
        perhapsSetRTC(c.a ? RTCQualityNTP : RTCQualityDevice, &tv, c.a != 0);
        break;
    }
    case Op::RadioAwake:
        sleepRadio(c.value);
        break;
    case Op::Save:
        nodeDB->saveToDisk();
        break;
    case Op::NodeAction:
        nodeActionNow(c);
        break;
    case Op::VerifyStart: {
        const auto *node = nodeDB->getMeshNode(c.to);
        setVerification(VerifyStage::Waiting, node && nodeInfoLiteHasUser(node) ? node->long_name : "?");
        verifyAdmin(meshtastic_KeyVerificationAdmin_MessageType_INITIATE_VERIFICATION, c.to, 0);
        break;
    }
    case Op::VerifyNumber:
        setVerification(VerifyStage::Checking);
        verifyAdmin(meshtastic_KeyVerificationAdmin_MessageType_PROVIDE_SECURITY_NUMBER, 0, c.value);
        break;
    case Op::VerifyFinish:
        verifyAdmin(c.value ? meshtastic_KeyVerificationAdmin_MessageType_DO_VERIFY
                            : meshtastic_KeyVerificationAdmin_MessageType_DO_NOT_VERIFY, 0, 0);
        setVerification(VerifyStage::None);
        break;
    case Op::RemoteOpen:
        remote.open(c.to);
        break;
    case Op::SectionOpen:
        remote.openSection(c.to, c.a);
        break;
    case Op::FieldChange:
        remote.changeField(c.a, c.value, *static_cast<const FieldValue *>(c.data));
        break;
    case Op::RemoteChannels:
        remote.readChannels();
        break;
    case Op::RemoteChange:
        remote.apply(*static_cast<Remote *>(c.data), (RemoteSet)c.value, c.a);
        break;
    }
}

uint32_t post(Command c)
{
    c.seq = nextSeq++;
    if (started && xQueueSend(commands, &c, 0) == pdTRUE)
        return c.seq;
    free(c.data);
    return 0;
}

// ---------------------------------------------------------------- loop-task thread

class PairingObserver
{
    CallbackObserver<PairingObserver, const meshtastic::Status *> observer{this, &PairingObserver::onStatus};

    // Runs on the Bluetooth stack's small task: store the PIN and leave.
    int onStatus(const meshtastic::Status *)
    {
        const bool pairing = bluetoothStatus->getConnectionState() == meshtastic::BluetoothStatus::ConnectionState::PAIRING;
        pin = pairing ? (uint32_t)atoi(bluetoothStatus->getPasskey().c_str()) : NO_PIN;
        Naps::notify();
        return 0;
    }

  public:
    void begin() { observer.observe(&bluetoothStatus->onNewStatus); }
};

#if REST_GPS
GpsSleep gpsSleep;

// Survives a restart, but not a loss of power, which wakes the chip too.
RTC_NOINIT_ATTR struct {
    uint32_t magic;
    uint64_t wakesAt; // esp_rtc_get_time_us()
} gpsNap;
constexpr uint32_t GPS_NAP = 0x47505331;

void beginGpsSleep()
{
    gpsSleep.send = [](const std::string &line) {
        GPS_SERIAL_PORT.write((const uint8_t *)line.data(), line.size());
        GPS_SERIAL_PORT.flush();
    };
    gpsPowerObserver = [](bool searching, uint32_t ms) { gpsSleep.power(searching, ms, millis()); };
    gpsStartDelay = []() -> uint32_t {
        if (gpsNap.magic != GPS_NAP)
            return 0;
        const uint64_t now = esp_rtc_get_time_us();
        if (now < gpsNap.wakesAt && gpsNap.wakesAt - now < (GpsSleep::CHUNK_MS + 10000) * 1000ULL)
            return (gpsNap.wakesAt - now) / 1000 + 500;
        gpsNap.magic = 0;
        return 0;
    };
}

void runGpsSleep(bool inPocket)
{
    const uint32_t now = millis();
    const auto role = config.device.role; // those that are there to be found
    const bool tracker = IS_ONE_OF(role, meshtastic_Config_DeviceConfig_Role_TRACKER, meshtastic_Config_DeviceConfig_Role_TAK_TRACKER,
                                   meshtastic_Config_DeviceConfig_Role_LOST_AND_FOUND);
    gpsLeastIntervalMs = inPocket && gpsRestWanted && !tracker ? GpsSleep::CHUNK_MS : 0;
    // Nobody can wake the chip early: when the screen comes on, it has to be back about as soon as usual.
    const uint32_t usual = Default::getConfiguredOrDefaultMs(config.position.gps_update_interval, default_gps_update_interval);
    gpsSleep.chunk = gpsLeastIntervalMs ? std::min(std::max<uint32_t>(usual, 60000), GpsSleep::CHUNK_MS + 0) : GpsSleep::CHUNK_MS + 0;
    static int waiting = 0; // the official code empties the buffer, but not at once
    const int before = waiting;
    waiting = GPS_SERIAL_PORT.available();
    gpsSleep.run(waiting > before, now);
    gpsRest = (uint8_t)gpsSleep.state();
    gpsSearching = gpsSleep.searching();
    gpsAsleep = gpsSleep.asleep(now);
    static bool napping = false;
    const bool asleep = gpsSleep.asleep(now);
    if (asleep)
        gpsNap.wakesAt = esp_rtc_get_time_us() + gpsSleep.remaining(now) * 1000ULL;
    if (asleep != napping) {
        napping = asleep;
        gpsNap.magic = asleep ? GPS_NAP : 0;
    }
}
#endif

#ifdef ARCH_ESP32
/// Many official threads run once a second, each at its own moment, and each wakes the processor. While napping they wait
/// for each other. Whatever is due at once, or while the radio or the GPS is busy, stays on time.
long loopDelay(long ms)
{
    constexpr long TOGETHER = 1000;
    constexpr uint32_t QUIET = 3000;
    if (!napping || ms < 20 || ms >= TOGETHER)
        return ms;
    const uint32_t now = millis();
    if ((lastRx && now - lastRx < QUIET) || (lastTx && now - lastTx < QUIET) || (lastOwnSend && now - lastOwnSend < 20000))
        return ms;
    auto *radio = RadioLibInterface::instance;
    if (radio && (radio->isSending() || radio->isActivelyReceiving()))
        return ms;
    const auto queue = router->getQueueStatus();
    if (queue.free < queue.maxlen)
        return ms;
#if REST_GPS
    if (gpsSleep.searching())
        return ms;
#endif
    return TOGETHER;
}
#endif

class BridgeThread : public concurrency::OSThread
{
    uint32_t countedAt = 0;
    Awake awakeFor = Awake::Screen;

    /// Books the time since the last call.
    void count(bool slept = false)
    {
        const uint32_t now = millis();
        uint32_t past = now - countedAt, times = 0;
        const uint32_t napped = std::min(Naps::takeSlept(times), past);
        asleepMs += napped;
        naps += times;
        (slept ? asleepMs : awakeMs[(int)awakeFor]) += past - napped;
        countedAt = now;
    }

    uint32_t settingsAt = 0, statusAt = 0, nodesAt = 0, stayOnAt = 0, awakeSince = 0;
    bool inPocket = false;

    static bool due(uint32_t &last, uint32_t interval)
    {
        const uint32_t now = millis();
        if (last && now - last < interval)
            return false;
        last = now ? now : 1;
        return true;
    }

    void setPocketNow(bool on)
    {
        inPocket = on;
        awakeSince = millis();
    }

    /// Light sleep stops the Bluetooth controller, so Pocket mode shuts it down properly instead of
    /// leaving the phone on a dead link. Also restores it if official code turned it off and stayed up.
    void syncBluetooth()
    {
#ifdef ARCH_ESP32 // the Linux test build has neither Bluetooth nor sleep
        bluetoothPaused = (inPocket && !pocketPhone) || wifiActive;
        const bool active = nimbleBluetooth && nimbleBluetooth->isActive();
        bluetoothOn = active;
        if (rebootAtMsec || shutdownAtMsec)
            return;
        const bool wanted = config.bluetooth.enabled && !bluetoothPaused;
        if (active && !wanted) {
            nimbleBluetooth->deinit();
            bluetoothOn = false;
            pin = NO_PIN;
        } else if (!active && wanted && millis() > 5000) { // the official code starts it during boot
            setBluetoothEnable(true);
        }
#endif
    }

    /// Time to sleep now, or 0. Leaves the radio time to acknowledge and relay what it just received.
    /// Short waits are for a dim hint that is lit: sleep would make it flicker.
    uint32_t sleepBudget()
    {
        const uint32_t until = idleUntil;
        const uint32_t now = millis();
        awakeFor = Awake::Other;
        if (!until || (int32_t)(until - now) < 150 || rebootAtMsec || shutdownAtMsec)
            return 0;
        if (pocketPhone && config.bluetooth.enabled) { // light sleep would drop the phone
            awakeFor = Awake::Phone;
            return 0;
        }
        if (uxQueueMessagesWaiting(events) || uxQueueMessagesWaiting(commands) || pin != NO_PIN)
            return 0;
#ifdef LCD_TEST_PORT
        if (usbConsoleHostAttached() && !sleepWithUsb) {
#elif defined(ARCH_ESP32)
        if (usbConsoleHostAttached()) { // sleeping would drop the USB connection
#else
        if (false) {
#endif
            awakeFor = Awake::Computer;
            return 0;
        }
        if (radioAwake) {
            awakeFor = Awake::Packets;
            constexpr uint32_t RELAY_WINDOW_MS = 1500;
            constexpr uint32_t RETRY_WINDOW_MS = 20000; // our own message may need retransmissions
            if (lastOwnSend && now - lastOwnSend < RETRY_WINDOW_MS)
                return 0;
            if (lastRx && now - lastRx < RELAY_WINDOW_MS)
                return 0;
            if (lastTx && now - lastTx < RELAY_WINDOW_MS)
                return 0;
            auto *radio = RadioLibInterface::instance;
            if (radio && (radio->isSending() || radio->isActivelyReceiving()))
                return 0;
            const auto queue = router->getQueueStatus();
            if (queue.free < queue.maxlen)
                return 0;
        }
        awakeFor = Awake::Other;
#if REST_GPS
        if (gpsSleep.busy(now)) {
            awakeFor = Awake::Gps;
            return 0;
        }
#endif
        if (now - awakeSince < 100) // let the other official threads run between two sleeps
            return 0;
        return std::min<uint32_t>(until - now, 30000);
    }

    /// With a phone connected: short naps between two Bluetooth checks.
    void updateNaps()
    {
#ifdef ARCH_ESP32
        const uint32_t now = millis(), until = idleUntil;
        const bool resting = until && (int32_t)(until - now) > 150; // shorter while a dim hint is lit: naps would make it flicker
        bool on = inPocket && pocketPhone && napsWanted && config.bluetooth.enabled && resting && !rebootAtMsec &&
                  !shutdownAtMsec && pin == NO_PIN && !wifiActive && !usbConsoleHostAttached();
#if REST_GPS
        on = on && !gpsSleep.busy(now); // what the GPS says is lost during a nap
#endif
        Naps::wakeOn(KEY1, KEY2);
        Naps::allow(on);
        napping = on && Naps::available();
        concurrency::powerFSMIntervalMs = napping ? 1000 : 100;
        if (Naps::available()) // asked afresh: it may have been switched off since the last look
        {
            if (appUsedAt && now - appUsedAt > 30000)
                appUsedAt = 0;
            Naps::updatePhone(nimbleBluetooth && nimbleBluetooth->isActive(), inPocket && napsWanted && !appUsedAt, now);
        }
#endif
    }

    void sleepNow(uint32_t ms)
    {
#ifdef ARCH_ESP32
        if (!doPreflightSleep())
            return;
        // KEY1 and the radio are armed by the official code. The PMIC line is only armed while high:
        // a pending event would end the sleep at once.
        const bool pmic = digitalRead(PMIC_IRQ) == HIGH;
        gpio_wakeup_enable((gpio_num_t)KEY2, GPIO_INTR_LOW_LEVEL);
        if (pmic)
            gpio_wakeup_enable((gpio_num_t)PMIC_IRQ, GPIO_INTR_LOW_LEVEL);
#ifdef LCD_TEST_PORT
        const uint32_t before = millis();
#endif
        count();
        const auto cause = doLightSleep(ms);
        count(true);
        ++naps;
#ifdef LCD_TEST_PORT
        ++sleeps;
        sleptMs += millis() - before;
#endif
        gpio_wakeup_disable((gpio_num_t)KEY2);
        if (pmic)
            gpio_wakeup_disable((gpio_num_t)PMIC_IRQ);
        awakeSince = millis();
        // A radio wake: keep the CPU up for the receive window even if nothing decodes.
        if (cause == ESP_SLEEP_WAKEUP_GPIO) {
            if (!digitalRead(KEY1))
                tapped = true; // it may be up again before the UI looks
            if (!digitalRead(KEY1) || !digitalRead(KEY2) || (pmic && !digitalRead(PMIC_IRQ)))
                ++keyWakes;
            else
                lastRx = awakeSince;
        }
#endif
    }

  public:
    BridgeThread() : concurrency::OSThread("Orchid") {}

  protected:
    int32_t runOnce() override
    {
        count();
#if REST_GPS
        runGpsSleep(inPocket);
#endif
        bool changed = false;
        Command c;
        while (xQueueReceive(commands, &c, 0) == pdTRUE) {
            execute(c);
            applied = c.seq;
            free(c.data);
            changed = true;
        }
        if (pocket != inPocket)
            setPocketNow(pocket);
        syncBluetooth();
        if (profileLoading) {
            static meshtastic_AdminMessage message;
            profileLoading = Profile::next(message);
            if (profileLoading)
                admin(message);
        }
        updateVerification();
        remote.run();
        // The UI decides when the device rests: keep the official state machine in its ON state, even
        // if power saving is enabled from the app. 15 s is the shortest timeout the app offers.
        if (due(stayOnAt, 5000))
            powerFSM.trigger(EVENT_INPUT);

        if (due(statusAt, inPocket ? 1000 : 250) || changed)
            snapshotStatus();
        if (due(settingsAt, 1000) || changed)
            snapshotSettings();
        if (due(nodesAt, inPocket ? 60000 : 2000) || changed || nodesWanted)
            snapshotNodes();

        if (inPocket) {
            if (const uint32_t ms = sleepBudget())
                sleepNow(ms);
            updateNaps();
            return napping ? 1000 : 10;
        }
        updateNaps();
        awakeFor = Awake::Screen;
        return 50;
    }
};

/// Battery as last reported by the UI task.
class UiBattery : public PowerBank
{
  public:
    bool getStatus(PowerBankStatus &out) override
    {
        out.batteryMv = batteryMv;
        out.batteryPercent = -1;
        out.inputPresent = out.charging = usbPresent;
        return out.batteryMv != 0;
    }
};

meshtastic_Config_LoRaConfig loraFor(uint8_t region, uint8_t preset)
{
    meshtastic_Config_LoRaConfig lora = meshtastic_Config_LoRaConfig_init_default;
    lora.region = (meshtastic_Config_LoRaConfig_RegionCode)region;
    lora.modem_preset = (meshtastic_Config_LoRaConfig_ModemPreset)preset;
    lora.use_preset = true;
    return lora;
}

} // namespace

// ---------------------------------------------------------------- UI-task side

bool ready() { return started; }

void readSettings(Settings &out)
{
    Lock lock(stateMutex);
    out = settingsCopy;
}

void readStatus(Status &out)
{
    Lock lock(stateMutex);
    out = statusCopy;
}

void readNodes(std::vector<Node> &out)
{
    Lock lock(stateMutex);
    out = nodesCopy;
}

uint32_t queryNodes(const NodeQuery &query)
{
    Lock lock(stateMutex);
    wantedNodes = query;
    nodesWanted = true;
    return ++wantedNodesSeq;
}

size_t readPackets(Packet *out, size_t max)
{
    Lock lock(stateMutex);
    size_t n = 0;
    for (; n < max && n < packetCount && n < PACKET_LOG; ++n)
        out[n] = packetLog[(packetCount - 1 - n) % PACKET_LOG];
    return n;
}

const char *packetName(uint8_t port)
{
    switch (port) {
    case meshtastic_PortNum_TEXT_MESSAGE_APP:
        return "Message";
    case meshtastic_PortNum_POSITION_APP:
        return "Position";
    case meshtastic_PortNum_NODEINFO_APP:
        return "Name";
    case meshtastic_PortNum_ROUTING_APP:
        return "Confirmation";
    case meshtastic_PortNum_ADMIN_APP:
        return "Settings";
    case meshtastic_PortNum_WAYPOINT_APP:
        return "Waypoint";
    case meshtastic_PortNum_TELEMETRY_APP:
        return "Telemetry";
    case meshtastic_PortNum_TRACEROUTE_APP:
        return "Traceroute";
    case meshtastic_PortNum_NEIGHBORINFO_APP:
        return "Neighbors";
    case meshtastic_PortNum_ALERT_APP:
        return "Alert";
    default:
        return "Other";
    }
}

bool nextEvent(Event &out)
{
    Event *event = nullptr;
    if (xQueueReceive(events, &event, 0) != pdTRUE)
        return false;
    out = *event;
    delete event;
    return true;
}

uint32_t pairingPin() { return pin; }

const std::vector<RegionOption> &regions()
{
    static const std::vector<RegionOption> list = [] {
        std::vector<RegionOption> result;
        for (const RegionInfo *r = ::regions; r->code != meshtastic_Config_LoRaConfig_RegionCode_UNSET; ++r) {
            // The PaperMono's antenna path covers 868-923 MHz; the US and ANZ bands start inside it.
            if (r->wideLora || r->freqStart < 863 || r->freqEnd > 928)
                continue;
            result.push_back({(uint8_t)r->code, r->name, (uint8_t)std::min(100.0f, r->dutyCycle), r->powerLimit});
        }
        return result;
    }();
    return list;
}

const char *regionName(uint8_t region) { return getRegion((meshtastic_Config_LoRaConfig_RegionCode)region)->name; }

bool presetAllowed(uint8_t region, uint8_t preset)
{
    return getRegion((meshtastic_Config_LoRaConfig_RegionCode)region)
        ->supportsPreset((meshtastic_Config_LoRaConfig_ModemPreset)preset);
}

const char *presetName(uint8_t preset, bool shortName)
{
    return DisplayFormatters::getModemPresetDisplayName((meshtastic_Config_LoRaConfig_ModemPreset)preset, shortName, true);
}

float presetBandwidthKHz(uint8_t region, uint8_t preset)
{
    return modemPresetToBwKHz((meshtastic_Config_LoRaConfig_ModemPreset)preset,
                              getRegion((meshtastic_Config_LoRaConfig_RegionCode)region)->wideLora);
}

uint16_t slotCount(uint8_t region, uint8_t preset) { return RadioInterface::frequencySlotCount(loraFor(region, preset)); }

float slotFrequency(uint8_t region, uint8_t preset, uint16_t slot)
{
    if (!slot || slot > slotCount(region, preset))
        return 0;
    const RegionInfo *r = getRegion((meshtastic_Config_LoRaConfig_RegionCode)region);
    const float bw = presetBandwidthKHz(region, preset) / 1000;
    const float width = r->profile->spacing + 2 * r->profile->padding + bw;
    return r->freqStart + bw / 2 + r->profile->padding + (slot - 1) * width;
}

uint32_t applySettings(const Settings &settings, uint32_t changed)
{
    auto *copy = static_cast<Settings *>(malloc(sizeof(Settings)));
    if (!copy)
        return 0;
    *copy = settings;
    return post({.op = Op::Settings, .value = changed, .data = copy});
}

uint32_t sendText(uint32_t id, uint32_t to, uint8_t channel, const char *text, uint32_t replyTo, bool emoji)
{
    char *copy = strdup(text);
    return copy ? post({.op = Op::Text, .id = id, .to = to, .value = channel, .a = (int32_t)replyTo, .b = emoji, .data = copy}) : 0;
}

uint32_t nodeAction(uint32_t id, uint32_t node, NodeAction action)
{
    return post({.op = Op::NodeAction, .id = id, .to = node, .value = (uint32_t)action});
}

void readVerification(Verification &out)
{
    Lock lock(stateMutex);
    out = verification;
}
uint32_t startVerification(uint32_t node) { return post({.op = Op::VerifyStart, .to = node}); }
uint32_t enterVerificationNumber(uint32_t number) { return post({.op = Op::VerifyNumber, .value = number}); }
uint32_t finishVerification(bool accept) { return post({.op = Op::VerifyFinish, .value = accept}); }

void readRemote(Remote &out)
{
    Lock lock(stateMutex);
    out = remote.shared;
}
uint32_t openRemote(uint32_t node) { return post({.op = Op::RemoteOpen, .to = node}); }
uint32_t openSection(uint32_t node, uint8_t which)
{
    {
        Lock lock(stateMutex); // so that nobody takes the previous section for this one
        remote.sectionState.ready = false;
    }
    return post({.op = Op::SectionOpen, .to = node, .a = which});
}

void readSection(SectionState &out)
{
    Lock lock(stateMutex);
    out = remote.sectionState;
}

bool readField(uint8_t index, FieldValue &out)
{
    Lock lock(stateMutex);
    const auto &s = remote.sectionState;
    const auto *entry = Table::entry(s.section, index);
    if (!s.ready || !entry)
        return false;
    Table::show(*entry, remote.sectionData, out);
    return true;
}

uint32_t changeField(uint8_t which, uint8_t index, const FieldValue &value)
{
    auto *copy = static_cast<FieldValue *>(malloc(sizeof(FieldValue)));
    if (!copy)
        return 0;
    *copy = value;
    {
        Lock lock(stateMutex); // so that nobody takes the previous outcome for this one
        remote.sectionState.error[0] = remote.sectionState.done[0] = '\0';
    }
    return post({.op = Op::FieldChange, .value = index, .a = which, .data = copy});
}

uint32_t readRemoteChannels() { return post({.op = Op::RemoteChannels}); }
uint32_t changeRemote(const Remote &wanted, RemoteSet what, uint8_t index)
{
    auto *copy = static_cast<Remote *>(malloc(sizeof(Remote)));
    if (!copy)
        return 0;
    *copy = wanted;
    return post({.op = Op::RemoteChange, .value = (uint32_t)what, .a = index, .data = copy});
}

uint32_t sendTraceroute(uint32_t id, uint32_t to) { return post({.op = Op::Traceroute, .id = id, .to = to}); }
uint32_t setPosition(int32_t latI, int32_t lonI, int32_t altitude)
{
    return post({.op = Op::Position, .a = latI, .b = lonI, .c = altitude});
}
uint32_t announce() { return post({.op = Op::Announce}); }
uint32_t announcePosition() { return post({.op = Op::AnnouncePosition}); }
uint32_t resetNodes() { return post({.op = Op::ResetNodes}); }
uint32_t newIdentity() { return post({.op = Op::NewIdentity}); }
uint32_t requestProfile(bool withIdentity)
{
    {
        Lock lock(stateMutex);
        profileReady = false;
    }
    return post({.op = Op::ProfileSave, .value = withIdentity});
}

bool takeProfile(std::string &out)
{
    Lock lock(stateMutex);
    if (!profileReady)
        return false;
    profileReady = false;
    out = std::move(profileOut);
    profileOut.clear();
    return true;
}

uint32_t applyProfile(const std::string &data, LoadPart part)
{
    void *copy = malloc(data.size());
    if (!copy)
        return 0;
    memcpy(copy, data.data(), data.size());
    return post({.op = Op::ProfileLoad, .value = (uint32_t)data.size(), .a = (uint8_t)part, .data = copy});
}

uint32_t setBluetooth(bool enabled) { return post({.op = Op::Bluetooth, .value = enabled}); }
uint32_t pauseBluetooth(bool pause) { return post({.op = Op::PauseBluetooth, .value = pause}); }
uint32_t setClock(uint32_t utc, bool byUser) { return post({.op = Op::Clock, .value = utc, .a = byUser}); }
uint32_t setRadioAwake(bool awake) { return post({.op = Op::RadioAwake, .value = awake}); }
uint32_t saveAll() { return post({.op = Op::Save}); }

void reportBattery(uint16_t millivolts, bool usb)
{
    batteryMv = millivolts;
    usbPresent = usb;
}

void readPowerUse(PowerUse &out)
{
    out.asleepMs = asleepMs;
    out.naps = naps;
    for (int i = 0; i < (int)Awake::Count; ++i)
        out.awakeMs[i] = awakeMs[i];
    out.packets = powerPackets;
    out.millivolts = batteryMv;
    out.gps = (GpsRest)gpsRest.load();
    out.gpsSearching = gpsSearching;
    out.gpsAsleep = gpsAsleep;
    out.bluetoothOn = bluetoothOn;
    out.phoneEveryMs = bluetoothOn ? Naps::phoneEveryMs() : 0;
}

void resetPowerUse()
{
    asleepMs = 0;
    for (auto &ms : awakeMs)
        ms = 0;
    powerPackets = naps = 0;
}

void setPocket(bool on, bool keepPhone)
{
    pocketPhone = keepPhone;
    if (pocket.exchange(on) && !on) { // the screen is on: do not finish the long wait between naps first
        napping = false;
        concurrency::mainDelay.interrupt();
    }
}

#ifdef POWER_TRACE
uint32_t lastAppPacket() { return tracedAppPacket; }
#endif
void allowNaps(bool on) { napsWanted = on; }
void restGpsInPocket(bool on) { gpsRestWanted = on; }

const char *coreVersion() { return optstr(APP_VERSION_SHORT); }

void idle(uint32_t ms)
{
    const uint32_t until = millis() + ms;
    idleUntil = until ? until : 1;
    Naps::hold(ms <= 150); // a dim hint is lit
    const uint32_t wakes = keyWakes;
    const bool pmicIdle = digitalRead(PMIC_IRQ); // a line that is stuck low must not end every wait
    while ((int32_t)(until - millis()) > 0) {
        if (napping)
            Naps::wait(std::min<uint32_t>(until - millis(), 5000));
        else
            vTaskDelay(pdMS_TO_TICKS(10));
        const uint8_t pressed = Naps::takePressed();
        if (pressed & 1)
            tapped = true;
        if (pressed || uxQueueMessagesWaiting(events) || pin != NO_PIN || keyWakes != wakes || powerOffWanted || !digitalRead(KEY1) ||
            !digitalRead(KEY2) || (pmicIdle && !digitalRead(PMIC_IRQ)))
            break;
    }
    idleUntil = 0;
    Naps::hold(true);
}

bool takeTap() { return tapped.exchange(false); }

bool powerOffRequested() { return powerOffWanted; }

bool flush(uint32_t waitMs)
{
    const uint32_t seq = saveAll();
    const uint32_t start = millis();
    while (seq && millis() - start < waitMs) {
        {
            Lock lock(stateMutex);
            if ((int32_t)(statusCopy.appliedCommand - seq) >= 0)
                return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

void begin()
{
    stateMutex = xSemaphoreCreateMutex();
    commands = xQueueCreate(16, sizeof(Command));
    events = xQueueCreate(32, sizeof(Event *));
    static PairingObserver pairing;
    pairing.begin();
    new Listener();
    // Direct messages typed in the app go straight to the router: this is the only place to see them.
    phonePacketObserver = [](const meshtastic_MeshPacket &p) {
#ifdef POWER_TRACE
        tracedAppPacket = (uint32_t)p.decoded.portnum << 16 | (Naps::isUserAction(p) ? 0x8000 : 0) | ((tracedAppPacket + 1) & 0x7fff);
#endif
        if (Naps::isUserAction(p)) {
            const uint32_t now = millis();
            appUsedAt = now ? now : 1;
            if (Naps::available() && pocket)
                Naps::updatePhone(true, false, now); // the next steps in the app should not wait
        }
        if (p.decoded.portnum != meshtastic_PortNum_TEXT_MESSAGE_APP || !p.decoded.payload.size || isBroadcast(p.to) || !p.to)
            return;
        Event e = {};
        e.type = EventType::Text;
        e.id = p.id;
        e.from = nodeDB->getNodeNum();
        e.to = p.to;
        e.channel = p.channel;
        e.emoji = p.decoded.emoji;
        e.replyTo = p.decoded.reply_id;
        fillPeer(e);
        memcpy(e.text, p.decoded.payload.bytes, std::min<size_t>(p.decoded.payload.size, MAX_TEXT));
        pushEvent(e);
    };
    clientNotificationObserver = onClientNotification;
#if REST_GPS
    beginGpsSleep();
#endif
#ifdef ARCH_ESP32
    loopDelayHook = loopDelay;
#endif
    // Runs on the loop task, after the official code has saved its state.
    variantPowerOff = [] {
        powerOffWanted = true;
        Naps::notify();
        delay(20000); // the UI cuts the power long before this
    };
    static BridgeThread thread;
    snapshotStatus();
    snapshotSettings();
    snapshotNodes();
    started = true;
}

} // namespace Orchid::Core

PowerBank *powerBankSetup()
{
    static Orchid::Core::UiBattery battery;
    return &battery;
}
