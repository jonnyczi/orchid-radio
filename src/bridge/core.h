#pragma once
// The boundary between the Orchid Radio UI and the official Meshtastic firmware.
//
// The official code runs on the Arduino loop task, the UI on its own task. Nothing on this side of
// the header may touch official objects: the UI reads copies and posts commands. No official header
// is included here, because several of its type names (MeshService, Module, ...) clash with ours.
#include <cmath>
#include <cstdio>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace Orchid::Core {

#ifdef M5STACK_CARDPUTER_ADV
constexpr size_t MAX_UI_NODES = 8; // no PSRAM: only what fits on the screen is copied
#else
constexpr size_t MAX_UI_NODES = 250; // what the official firmware remembers on this chip
#endif
constexpr size_t MAX_CHANNELS = 8;
constexpr size_t MAX_TEXT = 233;
constexpr uint32_t NO_PIN = UINT32_MAX;

struct Node {
    uint32_t num;
    char longName[32];
    char shortName[8];
    float snr;
    float rssi;
    uint32_t lastHeardEpoch;
    uint8_t role;
    uint8_t hopsAway;
    uint8_t channel;
    uint8_t hwModel;
    bool licensed;
    bool unmessagable;
    bool keyVerified;
    bool favorite;
    bool ignored;
    bool muted;
    bool hopsKnown;
    bool hasKey;
    uint8_t key[32];
    bool hasPosition;
    int32_t latI;
    int32_t lonI;
    int32_t altitude;
    bool hasBattery;
    uint8_t battery;  // percent, over 100 = plugged in
    float voltage;
    bool hasEnvironment;
    float temperature; // NAN when the node has no such sensor, like the next two
    float humidity;
    float pressure;
    float iaq;        // 0 = unknown
    char status[41];
};

/// "21.4C 55% 1013hPa", leaving out what the node does not measure.
inline void weatherText(char* out, size_t size, float temperature, float humidity, float pressure, const char* gap = " ") {
    int used = 0;
    *out = '\0';
    const auto add = [&](const char* format, float value) {
        if (std::isnan(value) || used >= (int)size) return;
        if (used) used += snprintf(out + used, size - used, "%s", gap);
        if (used < (int)size) used += snprintf(out + used, size - used, format, value);
    };
    add("%.1fC", temperature);
    add("%.0f%%", humidity);
    add("%.0fhPa", pressure);
}

// Which nodes the UI wants copied, and in what order. The default suits a device that copies them all.
enum class NodeSort : uint8_t { Heard, Name, Signal, Distance };
struct NodeQuery {
    NodeSort sort = NodeSort::Heard;
    bool selfFirst = true;       // false leaves our own node out
    bool favoritesFirst = false;
    bool withPosition = false;   // only nodes whose position is known
    uint16_t first = 0;          // rows to skip
    uint32_t only = 0;           // just this node, ignoring everything else
    char find[20] = "";          // part of a name or of the "!1234abcd" id
};

struct Channel {
    bool enabled;
    bool primary;
    char name[16];    // as stored, empty on the default channel
    char label[16];   // what the official firmware displays
    uint8_t psk[32];  // expanded key
    uint8_t pskLen;   // 0, 16 or 32
    uint8_t positionBits; // how much of our position this channel gets: 0 = none, 32 = exact
};

// Every setting the UI can show or change, in official units and enum values.
struct Settings {
    char longName[32];
    char shortName[8];
    uint8_t region;
    uint8_t preset;
    bool usePreset;
    uint16_t slot;     // 1-based slot in use
    int8_t txPower;    // 0 = region maximum
    uint8_t hopLimit;
    bool txEnabled;
    bool overrideDutyCycle;
    uint8_t role;
    uint8_t rebroadcast;
    uint32_t nodeInfoSecs;
    uint32_t telemetrySecs;
    uint32_t positionSecs;
    uint32_t neighborSecs; // 0 = off
    bool bluetooth;
    int8_t utcOffset; // INT8_MIN until someone sets a time zone
    Channel channels[MAX_CHANNELS];
};

struct Status {
    uint32_t nodeNum;
    uint8_t publicKey[32];
    bool hasKey;
    float frequency;
    float channelUtilization;
    float airtimeTx;          // percent of the rolling hour
    uint8_t regionDutyCycle;  // percent, 100 = no limit
    bool txAllowed;
    bool radioOk;
    bool radioSleeping;
    bool bluetoothConnected;
    bool restarting;          // the official side is about to reboot
    uint32_t rxGood, rxBad, txGood, txRelay;
    uint32_t lastRxMillis, lastTxMillis;
    uint32_t nodeGeneration;
    uint32_t nodeQuery;       // sequence number of the query the copied nodes answer
    uint16_t nodeTotal;       // nodes that match it, copied or not
    bool hasPosition;         // our own
    int32_t latI, lonI;
    uint8_t satellites;
    uint32_t appliedCommand;  // sequence number of the last command applied
    uint32_t utc;             // 0 until the time is known
    bool utcFromMesh;         // true when only another node vouches for it
};

// Answer: a node replied to one of the NodeAction requests. Notice: a warning meant for the user.
enum class EventType : uint8_t { Text, Delivered, Failed, Traceroute, Waypoint, Answer, Notice };

struct Event {
    EventType type;
    uint32_t id;       // packet, or the request a reply belongs to
    uint32_t from;
    uint32_t to;
    uint8_t channel;
    bool noReply;      // Failed only: it was sent, but nobody confirmed it
    bool asked;        // the reply is to a request made on this device, not in the phone app
    bool muted;        // the sender or channel is muted: show it, but stay quiet
    bool emoji;        // the text is a reaction to replyTo
    uint32_t replyTo;  // packet this message answers, 0 = none
    float snr;
    float rssi;
    char text[MAX_TEXT + 1]; // message, failure reason or waypoint name
    char peerShort[8];       // the other person's names, empty when unknown: the sender's,
    char peerLong[32];       // or for our own direct message the one it goes to
    int32_t latI, lonI;
    uint32_t expire;
    uint8_t routeCount, snrCount, backCount, backSnrCount;
    uint32_t route[8], back[8];
    int8_t snrTowards[8], snrBack[8]; // dB * 4, INT8_MIN = unknown
};

// One line of the radio monitor.
enum class PacketKind : uint8_t { Received, Sent, Relayed };
struct Packet {
    uint32_t at;   // millis()
    uint32_t from; // 0 for Relayed: the official code only counts those
    uint32_t to;
    PacketKind kind;
    uint8_t port;  // official PortNum
    int8_t snr;
    int8_t hops;   // -1 = unknown
    char name[8];
};

struct RegionOption {
    uint8_t code;
    const char* name;
    uint8_t dutyCycle;
    uint8_t maxPower; // 0 = hardware maximum
};

// ---- Reads, safe from the UI task ----
bool ready();
void readSettings(Settings& out);
void readStatus(Status& out);
void readNodes(std::vector<Node>& out);
// Takes effect at the next copy, a few tens of milliseconds later. Returns what Status::nodeQuery will become.
uint32_t queryNodes(const NodeQuery& query);
size_t readPackets(Packet* out, size_t max); // newest first
const char* packetName(uint8_t port);
bool nextEvent(Event& out);
uint32_t pairingPin(); // NO_PIN when nothing is pairing

const char* coreVersion(); // of the official firmware inside

// ---- Region tables: official constants, safe from any task ----
const std::vector<RegionOption>& regions(); // those this board's radio covers
const char* regionName(uint8_t region);
bool presetAllowed(uint8_t region, uint8_t preset);
const char* presetName(uint8_t preset, bool shortName);
float presetBandwidthKHz(uint8_t region, uint8_t preset);
uint16_t slotCount(uint8_t region, uint8_t preset);
float slotFrequency(uint8_t region, uint8_t preset, uint16_t slot);

// ---- Commands, queued to the loop task. They return the sequence number, 0 = queue full ----
enum Changed : uint32_t {
    ChangedOwner = 1, ChangedLora = 2, ChangedDevice = 4, ChangedPosition = 8,
    ChangedTelemetry = 16, ChangedNeighbor = 32, ChangedChannels = 64,
};
uint32_t applySettings(const Settings& settings, uint32_t changed);
uint32_t sendText(uint32_t id, uint32_t to, uint8_t channel, const char* text, uint32_t replyTo = 0, bool emoji = false);
uint32_t sendTraceroute(uint32_t id, uint32_t to);
uint32_t setPosition(int32_t latI, int32_t lonI, int32_t altitude);
uint32_t announce();         // send our node info
uint32_t announcePosition();
uint32_t resetNodes();
uint32_t newIdentity();      // new key pair and node number, then reboots
uint32_t setBluetooth(bool enabled);
uint32_t pauseBluetooth(bool pause); // while Wi-Fi needs the radio and memory
uint32_t setClock(uint32_t utc, bool byUser);
uint32_t setRadioAwake(bool awake);
uint32_t saveAll();

// ---- One node ----
enum class NodeAction : uint8_t {
    Favorite, Unfavorite, Ignore, Unignore, ToggleMute, Remove,
    RequestInfo, RequestPosition, RequestTelemetry, // answered by an Answer or Failed event with this id
};
uint32_t nodeAction(uint32_t id, uint32_t node, NodeAction action);

// ---- Checking a contact's key in person ----
// Both people hold their device. One starts; the other device shows a number to be read out loud and
// typed in here; then both compare a short code and accept.
enum class VerifyStage : uint8_t { None, Waiting, EnterNumber, Checking, ShowNumber, Compare };
struct Verification {
    VerifyStage stage;
    bool wrongNumber;
    char name[40];
    uint32_t number;
    char code[10];
};
void readVerification(Verification& out);
uint32_t startVerification(uint32_t node);
uint32_t enterVerificationNumber(uint32_t number);
uint32_t finishVerification(bool accept); // false also cancels at any earlier stage

// ---- Remote administration ----
// Only answered by nodes that list this device's public key as an administrator.
enum RemoteHave : uint8_t { HaveOwner = 1, HaveDevice = 2, HaveLora = 4, HaveMetadata = 8 };
struct Remote {
    uint32_t node; // 0 = nothing open
    bool busy;
    uint8_t have;         // RemoteHave
    uint8_t channelsHave; // one bit per channel
    char error[40];       // empty when the last request worked
    char done[40];        // what the last change did
    char longName[40];
    char shortName[8];
    char firmware[20];
    uint8_t role;
    uint8_t region;
    uint8_t preset;
    uint8_t hopLimit;
    int8_t txPower;
    bool usePreset;
    Channel channels[MAX_CHANNELS];
};
enum class RemoteSet : uint8_t { Name, Role, Region, Preset, HopLimit, TxPower, Channel, Reboot };
void readRemote(Remote& out);
uint32_t openRemote(uint32_t node); // reads its settings; 0 closes
uint32_t readRemoteChannels();
// Sends the field named by `what` from `wanted`; `index` selects the channel.
uint32_t changeRemote(const Remote& wanted, RemoteSet what, uint8_t index = 0);

// ---- Detailed settings, the same for this node and for others ----
// Menus are drawn from these lists; settings_table.cpp has one line per setting.
enum class FieldKind : uint8_t { Toggle, Choice, Number, Text, Key };
enum FieldFlags : uint8_t {
    FieldRisky = 1,  // another node may become unreachable
    FieldSecret = 2, // do not show the value
    FieldOthers = 4, // not for this device
};
struct FieldOption { int32_t value; const char* label; };
struct Field {
    const char* label;
    FieldKind kind;
    uint8_t flags;
    int32_t min, max; // for a Text, max is the longest length
    const FieldOption* options;
    uint8_t optionCount;
};
struct FieldValue {
    int32_t number;
    char text[84]; // a Key is base64, empty to remove it
};
struct Section { const char* label; bool othersOnly; };
struct SectionState {
    uint32_t node;
    uint8_t section;
    bool ready, busy;
    char error[40];
    char done[40];
};
uint8_t sectionCount();
const Section& section(uint8_t index);
const Field* field(uint8_t section, uint8_t index);     // null past the end
uint32_t openSection(uint32_t node, uint8_t section);   // 0 = this node; another one must be open with openRemote()
void readSection(SectionState& out);
bool readField(uint8_t index, FieldValue& out);         // of the open section, once it is ready
uint32_t changeField(uint8_t section, uint8_t index, const FieldValue& value);

// ---- All settings and channels, as a file the Meshtastic app can read ----
// The identity is the private key: only one device at a time may use it.
struct ProfileInfo {
    char longName[40];
    uint8_t region;   // 0 = not in the file
    uint8_t channels;
    bool hasIdentity;
};
uint32_t requestProfile(bool withIdentity); // then ask takeProfile() until it answers
bool takeProfile(std::string& out);         // true once; empty when it failed
bool describeProfile(const std::string& data, ProfileInfo& out); // false when it is no such file
enum class LoadPart : uint8_t { Settings, Identity, Channels }; // Identity: everything, with the private key
uint32_t applyProfile(const std::string& data, LoadPart part); // replaces what it names, then restarts

// ---- Battery, reported by the UI because it owns the I2C bus ----
void reportBattery(uint16_t millivolts, bool usb);

/// What kept the processor from sleeping.
enum class Awake : uint8_t { Screen, Phone, Computer, Packets, Gps, Other, Count };
/// Whether the GPS chip rests between positions. Unknown: not tried yet, or not a chip that could.
enum class GpsRest : uint8_t { Unknown, Works, Ignored };

struct PowerUse {
    uint32_t asleepMs;                   // since the start or the last resetPowerUse()
    uint32_t awakeMs[(int)Awake::Count];
    uint32_t naps;                       // how often it fell asleep
    uint32_t packets;
    uint16_t millivolts;
    GpsRest gps;
    bool gpsSearching, gpsAsleep, bluetoothOn; // now
    uint16_t phoneEveryMs; // how often a connected phone and we listen for each other, 0 = unknown
};
void readPowerUse(PowerUse& out);
void resetPowerUse();

// ---- Power ----
bool powerOffRequested();    // from the app or low battery: the UI owns the power chip and does it
bool flush(uint32_t waitMs); // saves everything and waits for it

// keepPhone leaves Bluetooth running: the processor can then only nap between two Bluetooth checks.
void setPocket(bool on, bool keepPhone = false);
void allowNaps(bool on); // default: yes
void restGpsInPocket(bool on); // look for a position at most every 15 minutes meanwhile; default: no
// The UI has nothing to do for this long: allow light sleep. Returns early on a key, event or pin.
void idle(uint32_t ms);
bool takeTap(); // the side button was pressed during idle(), perhaps too briefly to still be down

// Loop-task entry point, called once from lateInitVariant().
void begin();

} // namespace Orchid::Core
