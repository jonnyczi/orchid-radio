#include "bridge/profile.h"
#include "mesh/Channels.h"
#include "mesh/NodeDB.h"
#include "mesh/generated/meshtastic/apponly.pb.h"
#include "mesh/generated/meshtastic/clientonly.pb.h"
#include "mesh/mesh-pb-constants.h"
#include <memory>
#include <pb_decode.h>
#include <pb_encode.h>

namespace Orchid::Core {
namespace Profile {
namespace {

constexpr char LINK[] = "https://meshtastic.org/e/#";
constexpr char DIGITS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string toBase64(const std::string& in) {
    std::string out;
    uint32_t bits = 0;
    int have = 0;
    for (const uint8_t byte : in) {
        bits = bits << 8 | byte;
        for (have += 8; have >= 6; have -= 6) out += DIGITS[bits >> (have - 6) & 63];
    }
    if (have) out += DIGITS[bits << (6 - have) & 63];
    return out;
}

std::string fromBase64(const char* in) {
    std::string out;
    uint32_t bits = 0;
    int have = 0;
    for (; *in; ++in) {
        const char c = *in == '+' ? '-' : *in == '/' ? '_' : *in; // the other alphabet is common too
        const char* digit = strchr(DIGITS, c);
        if (!digit) break;
        bits = bits << 6 | (digit - DIGITS);
        if ((have += 6) < 8) continue;
        have -= 8;
        out += (char)(bits >> have);
    }
    return out;
}

bool encode(const pb_msgdesc_t* type, const void* message, std::string& out) {
    size_t size = 0;
    if (!pb_get_encoded_size(&size, type, message)) return false;
    out.resize(size);
    pb_ostream_t stream = pb_ostream_from_buffer(reinterpret_cast<pb_byte_t*>(&out[0]), size);
    return pb_encode(&stream, type, message);
}

bool decode(const pb_msgdesc_t* type, void* message, const std::string& in) {
    pb_istream_t stream = pb_istream_from_buffer(reinterpret_cast<const pb_byte_t*>(in.data()), in.size());
    return pb_decode(&stream, type, message);
}

bool writeLink(pb_ostream_t* stream, const pb_field_t* field, void* const* arg) {
    const auto& link = *static_cast<const std::string*>(*arg);
    return pb_encode_tag_for_field(stream, field) && pb_encode_string(stream, reinterpret_cast<const pb_byte_t*>(link.data()), link.size());
}

bool readLink(pb_istream_t* stream, const pb_field_t*, void** arg) {
    auto& link = *static_cast<std::string*>(*arg);
    if (stream->bytes_left > 4096) return false;
    link.resize(stream->bytes_left);
    return pb_read(stream, reinterpret_cast<pb_byte_t*>(&link[0]), link.size());
}

struct Loaded {
    meshtastic_DeviceProfile profile = meshtastic_DeviceProfile_init_default;
    meshtastic_ChannelSet channels = meshtastic_ChannelSet_init_default;
};

std::unique_ptr<Loaded> parse(const std::string& data) {
    auto in = std::make_unique<Loaded>();
    std::string link;
    in->profile.channel_url.funcs.decode = readLink;
    in->profile.channel_url.arg = &link;
    if (data.empty() || !decode(&meshtastic_DeviceProfile_msg, &in->profile, data)) return nullptr;
    const auto& p = in->profile;
    // Random bytes can pass as an empty message.
    if (!p.has_config && !p.has_module_config && !p.has_long_name && link.empty()) return nullptr;
    const size_t hash = link.find('#');
    if (hash != std::string::npos && !decode(&meshtastic_ChannelSet_msg, &in->channels, fromBase64(link.c_str() + hash + 1))) return nullptr;
    return in;
}

std::unique_ptr<Loaded> loading; // while the changes are being made
int step = 0;

} // namespace

std::string save(bool withIdentity) {
    auto out = std::make_unique<Loaded>();
    auto& p = out->profile;
    p.has_long_name = p.has_short_name = p.has_config = p.has_module_config = true;
    strlcpy(p.long_name, owner.long_name, sizeof(p.long_name));
    strlcpy(p.short_name, owner.short_name, sizeof(p.short_name));
    p.has_is_unmessagable = owner.has_is_unmessagable;
    p.is_unmessagable = owner.is_unmessagable;
    p.has_is_licensed = true;
    p.is_licensed = owner.is_licensed;
    p.config = config;
    p.module_config = moduleConfig;
    if (!withIdentity) {
        p.config.security.private_key.size = 0;
        p.config.security.public_key.size = 0;
    }
    if (config.position.fixed_position && (localPosition.latitude_i || localPosition.longitude_i)) {
        p.has_fixed_position = true;
        p.fixed_position = localPosition;
    }
    auto& set = out->channels;
    for (int i = 0; i < channels.getNumChannels(); ++i) {
        const auto& c = channels.getByIndex(i);
        if (c.role != meshtastic_Channel_Role_DISABLED) set.settings[set.settings_count++] = c.settings;
    }
    set.has_lora_config = true;
    set.lora_config = config.lora;
    std::string data, link;
    if (!encode(&meshtastic_ChannelSet_msg, &set, data)) return "";
    link = LINK + toBase64(data);
    p.channel_url.funcs.encode = writeLink;
    p.channel_url.arg = &link;
    if (!encode(&meshtastic_DeviceProfile_msg, &p, data)) return "";
    return data;
}

bool load(const std::string& data, bool withIdentity) {
    loading = parse(data);
    step = 0;
    if (!loading) return false;
    auto& security = loading->profile.config.security;
    if (!withIdentity) { // without a key the official code keeps the one it has
        security.private_key.size = 0;
        security.public_key.size = 0;
    }
    return true;
}

bool next(meshtastic_AdminMessage& m) {
    if (!loading) return false;
    const auto& p = loading->profile;
    const auto& c = p.config;
    const auto& mod = p.module_config;
    const auto& set = loading->channels;
    int at = 0;
    m = meshtastic_AdminMessage_init_default;
    const auto turn = [&at](bool wanted) { return at++ == step && (++step, wanted); };

    if (turn(true)) {
        m.which_payload_variant = meshtastic_AdminMessage_begin_edit_settings_tag;
        m.begin_edit_settings = true;
        return true;
    }
#define SECTION(name) \
    if (p.has_config && turn(c.has_##name)) { \
        m.which_payload_variant = meshtastic_AdminMessage_set_config_tag; \
        m.set_config.which_payload_variant = meshtastic_Config_##name##_tag; \
        m.set_config.payload_variant.name = c.name; \
        return true; \
    }
#define MODULE(name) \
    if (p.has_module_config && turn(mod.has_##name)) { \
        m.which_payload_variant = meshtastic_AdminMessage_set_module_config_tag; \
        m.set_module_config.which_payload_variant = meshtastic_ModuleConfig_##name##_tag; \
        m.set_module_config.payload_variant.name = mod.name; \
        return true; \
    }
    // The region first: it decides what the official code accepts afterwards, and may create a key pair.
    SECTION(lora)
    SECTION(security)
    if (turn(p.has_long_name || p.has_short_name)) {
        m.which_payload_variant = meshtastic_AdminMessage_set_owner_tag;
        m.set_owner = owner;
        if (p.has_long_name) strlcpy(m.set_owner.long_name, p.long_name, sizeof(m.set_owner.long_name));
        if (p.has_short_name) strlcpy(m.set_owner.short_name, p.short_name, sizeof(m.set_owner.short_name));
        if (p.has_is_unmessagable) {
            m.set_owner.has_is_unmessagable = true;
            m.set_owner.is_unmessagable = p.is_unmessagable;
        }
        if (p.has_is_licensed) m.set_owner.is_licensed = p.is_licensed;
        return true;
    }
    for (int i = 0; set.settings_count && i < channels.getNumChannels(); ++i) {
        if (!turn(true)) continue;
        m.which_payload_variant = meshtastic_AdminMessage_set_channel_tag;
        m.set_channel.index = i;
        m.set_channel.has_settings = true;
        const bool used = i < set.settings_count;
        m.set_channel.role = !used ? meshtastic_Channel_Role_DISABLED : i ? meshtastic_Channel_Role_SECONDARY : meshtastic_Channel_Role_PRIMARY;
        if (used) m.set_channel.settings = set.settings[i];
        return true;
    }
    SECTION(device)
    SECTION(position)
    SECTION(power)
    SECTION(network)
    SECTION(display)
    SECTION(bluetooth)
    MODULE(mqtt)
    MODULE(serial)
    MODULE(external_notification)
    MODULE(store_forward)
    MODULE(range_test)
    MODULE(telemetry)
    MODULE(canned_message)
    MODULE(audio)
    MODULE(remote_hardware)
    MODULE(neighbor_info)
    MODULE(ambient_lighting)
    MODULE(detection_sensor)
    MODULE(paxcounter)
    MODULE(statusmessage)
    MODULE(traffic_management)
    MODULE(tak)
    MODULE(mesh_beacon)
#undef SECTION
#undef MODULE
    if (turn(p.has_fixed_position)) {
        m.which_payload_variant = meshtastic_AdminMessage_set_fixed_position_tag;
        m.set_fixed_position = p.fixed_position;
        return true;
    }
    if (turn(true)) {
        m.which_payload_variant = meshtastic_AdminMessage_commit_edit_settings_tag;
        m.commit_edit_settings = true;
        return true;
    }
    loading.reset();
    return false;
}

} // namespace Profile

bool describeProfile(const std::string& data, ProfileInfo& out) {
    const auto in = Profile::parse(data);
    out = {};
    if (!in) return false;
    strlcpy(out.longName, in->profile.long_name, sizeof(out.longName));
    out.region = in->profile.has_config && in->profile.config.has_lora ? in->profile.config.lora.region : 0;
    out.channels = in->channels.settings_count;
    out.hasIdentity = in->profile.has_config && in->profile.config.security.private_key.size == 32;
    return true;
}

} // namespace Orchid::Core
