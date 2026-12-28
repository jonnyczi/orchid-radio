#include "bridge/settings_table.h"
#include "bridge/base64.h"
#include "mesh/NodeDB.h"
#include <algorithm>
#include <cstring>

namespace Orchid::Core {
namespace Table {
namespace {

enum SectionId : uint8_t { Radio, Node, Place, Security, Phone, Telemetry, Mqtt, Traffic, Neighbors, Status, Network, Power, Store, SECTIONS };

struct SectionInfo {
    Section section;
    bool module;
    uint8_t request;
    pb_size_t tag;
};
#define CONFIG(type, tag) false, meshtastic_AdminMessage_ConfigType_##type, meshtastic_Config_##tag##_tag
#define MODULE(type, tag) true, meshtastic_AdminMessage_ModuleConfigType_##type, meshtastic_ModuleConfig_##tag##_tag
constexpr SectionInfo INFO[SECTIONS] = {
    {{"Radio", false}, CONFIG(LORA_CONFIG, lora)},
    {{"Node", false}, CONFIG(DEVICE_CONFIG, device)},
    {{"Position and GPS", false}, CONFIG(POSITION_CONFIG, position)},
    {{"Administrators", false}, CONFIG(SECURITY_CONFIG, security)},
    {{"Phone connection", false}, CONFIG(BLUETOOTH_CONFIG, bluetooth)},
    {{"Telemetry", false}, MODULE(TELEMETRY_CONFIG, telemetry)},
    {{"MQTT", false}, MODULE(MQTT_CONFIG, mqtt)},
    {{"Traffic limits", false}, MODULE(TRAFFICMANAGEMENT_CONFIG, traffic_management)},
    {{"Neighbor list", false}, MODULE(NEIGHBORINFO_CONFIG, neighbor_info)},
    {{"Status message", false}, MODULE(STATUSMESSAGE_CONFIG, statusmessage)},
    // Our own devices manage these themselves; they matter for other nodes.
    {{"Network", true}, CONFIG(NETWORK_CONFIG, network)},
    {{"Power saving", true}, CONFIG(POWER_CONFIG, power)},
    {{"Store and forward", true}, MODULE(STOREFORWARD_CONFIG, store_forward)},
};
#undef CONFIG
#undef MODULE

constexpr FieldOption ROLES[] = {{0, "Client"}, {1, "Client, does not relay"}, {8, "Client, hidden"}, {12, "Client base"}, {2, "Router"}, {11, "Router, late"}, {5, "Tracker"}, {6, "Sensor"}};
constexpr FieldOption RELAY[] = {{0, "Everything"}, {1, "Everything, unread"}, {2, "My channels only"}, {3, "Known nodes only"}, {5, "Standard messages"}, {4, "Nothing"}};
constexpr FieldOption GPS[] = {{1, "On"}, {0, "Off"}, {2, "Not present"}};
constexpr FieldOption PAIRING[] = {{0, "New number each time"}, {1, "Fixed number"}, {2, "No number"}};
constexpr FieldOption SIGNED[] = {{0, "Accept all"}, {1, "Balanced"}, {2, "Strict"}};
constexpr FieldOption POWERS[] = {{0, "Maximum allowed"}, {5, "5 dBm"}, {10, "10 dBm"}, {14, "14 dBm"}, {17, "17 dBm"}, {20, "20 dBm"}, {22, "22 dBm"}, {27, "27 dBm"}, {30, "30 dBm"}};
constexpr FieldOption OFTEN[] = {{0, "Standard"}, {30, "30 seconds"}, {60, "1 minute"}, {120, "2 minutes"}, {300, "5 minutes"}, {900, "15 minutes"}, {1800, "30 minutes"}, {3600, "1 hour"}, {10800, "3 hours"}, {21600, "6 hours"}, {43200, "12 hours"}, {86400, "1 day"}};
constexpr FieldOption LIMIT[] = {{0, "Off"}, {30, "30 seconds"}, {60, "1 minute"}, {300, "5 minutes"}, {900, "15 minutes"}, {3600, "1 hour"}, {21600, "6 hours"}, {43200, "12 hours"}, {86400, "1 day"}};
constexpr FieldOption AUTOMATIC[] = {{0, "automatic"}}; // a number with a name for one of its values
constexpr FieldOption HOPS[] = {{1, "1"}, {2, "2"}, {3, "3"}, {4, "4"}, {5, "5"}, {6, "6"}, {7, "7"}};

#define C(section, member) config.payload_variant.section.member
#define M(section, member) module.payload_variant.section.member
#define ACCESS(where) [](const Data& d) -> int32_t { return (int32_t)d.where; }, [](Data& d, int32_t v) { d.where = (decltype(d.where))v; }, nullptr
#define INVERTED(where) [](const Data& d) -> int32_t { return !d.where; }, [](Data& d, int32_t v) { d.where = !v; }, nullptr
#define TEXT(where) nullptr, nullptr, [](Data& d) -> char* { return d.where; }

constexpr Field toggle(const char* label, uint8_t flags = 0) { return {label, FieldKind::Toggle, flags, 0, 1, nullptr, 0}; }
template <size_t N> constexpr Field choice(const char* label, const FieldOption (&options)[N], uint8_t flags = 0) { return {label, FieldKind::Choice, flags, 0, 0, options, (uint8_t)N}; }
constexpr Field number(const char* label, int32_t min, int32_t max, uint8_t flags = 0) { return {label, FieldKind::Number, flags, min, max, nullptr, 0}; }
constexpr Field text(const char* label, size_t size, uint8_t flags = 0) { return {label, FieldKind::Text, flags, 0, (int32_t)size - 1, nullptr, 0}; }
constexpr Field adminKey(const char* label, int32_t index) { return {label, FieldKind::Key, 0, index, 0, nullptr, 0}; }
constexpr uint8_t R = FieldRisky, H = FieldSecret;

const Entry ENTRIES[] = {
    {toggle("Use a preset", R), Radio, ACCESS(C(lora, use_preset))},
    {number("Bandwidth, kHz (no preset)", 7, 1600, R), Radio, ACCESS(C(lora, bandwidth))},
    {number("Spreading (no preset)", 5, 12, R), Radio, ACCESS(C(lora, spread_factor))},
    {number("Coding rate (no preset)", 0, 8, R), Radio, ACCESS(C(lora, coding_rate))},
    {{"Frequency slot", FieldKind::Number, R, 0, 1000, AUTOMATIC, 1}, Radio, ACCESS(C(lora, channel_num))},
    {choice("Hop limit", HOPS), Radio, ACCESS(C(lora, hop_limit))},
    {choice("Transmit power", POWERS, R), Radio, ACCESS(C(lora, tx_power))},
    {toggle("Transmit", R), Radio, ACCESS(C(lora, tx_enabled))},
    {toggle("Boosted receiver"), Radio, ACCESS(C(lora, sx126x_rx_boosted_gain))},
    {toggle("Ignore airtime limit"), Radio, ACCESS(C(lora, override_duty_cycle))},
    {toggle("Ignore nodes from MQTT"), Radio, ACCESS(C(lora, ignore_mqtt))},
    {toggle("Others may use MQTT for me"), Radio, ACCESS(C(lora, config_ok_to_mqtt))},

    {choice("Role", ROLES), Node, ACCESS(C(device, role))},
    {choice("Relays", RELAY), Node, ACCESS(C(device, rebroadcast_mode))},
    {choice("Announces itself every", OFTEN), Node, ACCESS(C(device, node_info_broadcast_secs))},
    {toggle("Status light"), Node, INVERTED(C(device, led_heartbeat_disabled))},
    {text("Time zone rule", sizeof(meshtastic_Config_DeviceConfig::tzdef)), Node, TEXT(C(device, tzdef))},

    {choice("GPS", GPS), Place, ACCESS(C(position, gps_mode))},
    {choice("Ask GPS every", OFTEN), Place, ACCESS(C(position, gps_update_interval))},
    {choice("Send position every", OFTEN), Place, ACCESS(C(position, position_broadcast_secs))},
    {toggle("Also when moving"), Place, ACCESS(C(position, position_broadcast_smart_enabled))},
    {number("After moving, meters", 0, 10000), Place, ACCESS(C(position, broadcast_smart_minimum_distance))},
    {choice("But not more often than", OFTEN), Place, ACCESS(C(position, broadcast_smart_minimum_interval_secs))},

    {adminKey("Administrator key 1", 0), Security, nullptr, nullptr, nullptr},
    {adminKey("Administrator key 2", 1), Security, nullptr, nullptr, nullptr},
    {adminKey("Administrator key 3", 2), Security, nullptr, nullptr, nullptr},
    {toggle("Only administrators change it", R), Security, ACCESS(C(security, is_managed))},
    {choice("Unsigned messages", SIGNED), Security, ACCESS(C(security, packet_signature_policy))},

    {toggle("Bluetooth"), Phone, ACCESS(C(bluetooth, enabled))},
    {choice("Pairing", PAIRING), Phone, ACCESS(C(bluetooth, mode))},
    {number("Fixed number", 100000, 999999, H), Phone, ACCESS(C(bluetooth, fixed_pin))},

    {toggle("Send battery and airtime"), Telemetry, ACCESS(M(telemetry, device_telemetry_enabled))},
    {choice("Every", OFTEN), Telemetry, ACCESS(M(telemetry, device_update_interval))},
    {toggle("Send weather sensors", FieldOthers), Telemetry, ACCESS(M(telemetry, environment_measurement_enabled))},
    {choice("Weather every", OFTEN, FieldOthers), Telemetry, ACCESS(M(telemetry, environment_update_interval))},
    {toggle("Send power sensors", FieldOthers), Telemetry, ACCESS(M(telemetry, power_measurement_enabled))},
    {choice("Power every", OFTEN, FieldOthers), Telemetry, ACCESS(M(telemetry, power_update_interval))},

    {toggle("MQTT"), Mqtt, ACCESS(M(mqtt, enabled))},
    {toggle("Through the phone app"), Mqtt, ACCESS(M(mqtt, proxy_to_client_enabled))},
    {text("Server", sizeof(meshtastic_ModuleConfig_MQTTConfig::address)), Mqtt, TEXT(M(mqtt, address))},
    {text("User name", sizeof(meshtastic_ModuleConfig_MQTTConfig::username)), Mqtt, TEXT(M(mqtt, username))},
    {text("Password", sizeof(meshtastic_ModuleConfig_MQTTConfig::password), H), Mqtt, TEXT(M(mqtt, password))},
    {text("Topic", sizeof(meshtastic_ModuleConfig_MQTTConfig::root)), Mqtt, TEXT(M(mqtt, root))},
    {toggle("Keep messages encrypted"), Mqtt, ACCESS(M(mqtt, encryption_enabled))},
    {toggle("Secure connection (TLS)"), Mqtt, ACCESS(M(mqtt, tls_enabled))},
    {toggle("Show on public maps"), Mqtt, ACCESS(M(mqtt, map_reporting_enabled))},

    {choice("Same position again after", LIMIT), Traffic, ACCESS(M(traffic_management, position_min_interval_secs))},
    {choice("Count messages during", LIMIT), Traffic, ACCESS(M(traffic_management, rate_limit_window_secs))},
    {number("At most, per node", 0, 255), Traffic, ACCESS(M(traffic_management, rate_limit_max_packets))},

    {toggle("Send neighbor list"), Neighbors, ACCESS(M(neighbor_info, enabled))},
    {choice("Every", OFTEN), Neighbors, ACCESS(M(neighbor_info, update_interval))},
    {toggle("Also over the radio"), Neighbors, ACCESS(M(neighbor_info, transmit_over_lora))},

    {text("Text others can see", sizeof(meshtastic_ModuleConfig_StatusMessageConfig::node_status)), Status, TEXT(M(statusmessage, node_status))},

    {toggle("Wi-Fi", R), Network, ACCESS(C(network, wifi_enabled))},
    {text("Wi-Fi name", sizeof(meshtastic_Config_NetworkConfig::wifi_ssid), R), Network, TEXT(C(network, wifi_ssid))},
    {text("Wi-Fi password", sizeof(meshtastic_Config_NetworkConfig::wifi_psk), R | H), Network, TEXT(C(network, wifi_psk))},
    {toggle("Ethernet", R), Network, ACCESS(C(network, eth_enabled))},
    {text("Time server", sizeof(meshtastic_Config_NetworkConfig::ntp_server)), Network, TEXT(C(network, ntp_server))},

    {toggle("Power saving", R), Power, ACCESS(C(power, is_power_saving))},
    {choice("Off without power after", LIMIT, R), Power, ACCESS(C(power, on_battery_shutdown_after_secs))},
    {choice("Bluetooth off after", OFTEN), Power, ACCESS(C(power, wait_bluetooth_secs))},

    {toggle("Store and forward"), Store, ACCESS(M(store_forward, enabled))},
    {toggle("Is a server"), Store, ACCESS(M(store_forward, is_server))},
    {number("Messages kept, 0 = automatic", 0, 100000), Store, ACCESS(M(store_forward, records))},
    {number("Messages per request", 0, 1000), Store, ACCESS(M(store_forward, history_return_max))},
};

} // namespace

const Entry* entry(uint8_t section, uint8_t index) {
    for (const Entry& e : ENTRIES)
        if (e.section == section && !index--) return &e;
    return nullptr;
}

bool isModule(uint8_t section) { return INFO[section].module; }
uint32_t requestType(uint8_t section) { return INFO[section].request; }

void fromOwn(uint8_t section, Data& out) {
    out = {};
    out.config.which_payload_variant = out.module.which_payload_variant = INFO[section].tag;
    switch (section) {
        case Radio: out.config.payload_variant.lora = config.lora; break;
        case Node: out.config.payload_variant.device = config.device; break;
        case Place: out.config.payload_variant.position = config.position; break;
        case Security:
            out.config.payload_variant.security = config.security;
            out.config.payload_variant.security.private_key = {}; // without one, the official code keeps what it has
            break;
        case Phone: out.config.payload_variant.bluetooth = config.bluetooth; break;
        case Network: out.config.payload_variant.network = config.network; break;
        case Power: out.config.payload_variant.power = config.power; break;
        case Telemetry: out.module.payload_variant.telemetry = moduleConfig.telemetry; break;
        case Mqtt: out.module.payload_variant.mqtt = moduleConfig.mqtt; break;
        case Traffic: out.module.payload_variant.traffic_management = moduleConfig.traffic_management; break;
        case Neighbors: out.module.payload_variant.neighbor_info = moduleConfig.neighbor_info; break;
        case Status: out.module.payload_variant.statusmessage = moduleConfig.statusmessage; break;
        case Store: out.module.payload_variant.store_forward = moduleConfig.store_forward; break;
    }
}

bool fromAnswer(uint8_t section, const meshtastic_AdminMessage& answer, Data& out) {
    const SectionInfo& info = INFO[section];
    if (info.module) {
        if (answer.which_payload_variant != meshtastic_AdminMessage_get_module_config_response_tag ||
            answer.get_module_config_response.which_payload_variant != info.tag) return false;
        out.module = answer.get_module_config_response;
    } else {
        if (answer.which_payload_variant != meshtastic_AdminMessage_get_config_response_tag ||
            answer.get_config_response.which_payload_variant != info.tag) return false;
        out.config = answer.get_config_response;
    }
    return true;
}

void toChange(uint8_t section, const Data& data, meshtastic_AdminMessage& out) {
    out = meshtastic_AdminMessage_init_default;
    if (INFO[section].module) {
        out.which_payload_variant = meshtastic_AdminMessage_set_module_config_tag;
        out.set_module_config = data.module;
    } else {
        out.which_payload_variant = meshtastic_AdminMessage_set_config_tag;
        out.set_config = data.config;
    }
}

void show(const Entry& e, const Data& data, FieldValue& out) {
    out = {};
    if (e.text) {
        strlcpy(out.text, e.text(const_cast<Data&>(data)), sizeof(out.text));
    } else if (e.field.kind == FieldKind::Key) {
        const auto& security = data.config.payload_variant.security;
        if (e.field.min < security.admin_key_count && security.admin_key[e.field.min].size == 32)
            strlcpy(out.text, toBase64(security.admin_key[e.field.min].bytes, 32).c_str(), sizeof(out.text));
    } else {
        out.number = e.get(data);
    }
}

bool store(const Entry& e, const FieldValue& value, Data& data) {
    const Field& f = e.field;
    if (e.text) {
        if ((int32_t)strlen(value.text) > f.max) return false;
        strlcpy(e.text(data), value.text, f.max + 1);
        return true;
    }
    if (f.kind == FieldKind::Key) {
        const std::string bytes = fromBase64(value.text);
        if (*value.text && bytes.size() != 32) return false; // only an empty text removes a key
        auto& security = data.config.payload_variant.security;
        // The list has no gaps on the other side: removing one moves the later ones up.
        std::string keys[3];
        for (int i = 0; i < security.admin_key_count && i < 3; ++i) keys[i].assign((const char*)security.admin_key[i].bytes, security.admin_key[i].size);
        keys[f.min] = bytes;
        security.admin_key_count = 0;
        for (const auto& k : keys) {
            if (k.size() != 32) continue;
            auto& to = security.admin_key[security.admin_key_count++];
            to.size = 32;
            memcpy(to.bytes, k.data(), 32);
        }
        return true;
    }
    if (f.kind == FieldKind::Choice) {
        if (std::none_of(f.options, f.options + f.optionCount, [&](const FieldOption& o) { return o.value == value.number; })) return false;
    } else if (value.number < f.min || value.number > f.max) {
        return false;
    }
    e.set(data, value.number);
    return true;
}

} // namespace Table

uint8_t sectionCount() { return Table::SECTIONS; }
const Section& section(uint8_t index) { return Table::INFO[index].section; }
const Field* field(uint8_t section, uint8_t index) {
    const auto* e = Table::entry(section, index);
    return e ? &e->field : nullptr;
}

} // namespace Orchid::Core
