#pragma once
// Base64 as Meshtastic writes keys (standard) and channel links (URL-safe, no padding). Reads both.
#include <cstdint>
#include <cstring>
#include <string>

namespace Orchid {

inline std::string toBase64(const uint8_t* in, size_t size, bool link = false) {
    static constexpr char DIGITS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    const auto digit = [link](uint32_t v) { v &= 63; return v < 62 ? DIGITS[v] : v == 62 ? (link ? '-' : '+') : (link ? '_' : '/'); };
    std::string out;
    uint32_t bits = 0;
    int have = 0;
    for (size_t i = 0; i < size; ++i) {
        bits = bits << 8 | in[i];
        for (have += 8; have >= 6; have -= 6) out += digit(bits >> (have - 6));
    }
    if (have) out += digit(bits << (6 - have));
    while (!link && out.size() % 4) out += '=';
    return out;
}

inline std::string fromBase64(const char* in) { // stops at the first other character
    std::string out;
    uint32_t bits = 0;
    int have = 0;
    for (; *in; ++in) {
        const char c = *in;
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
                      : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (v < 0) break;
        bits = bits << 6 | v;
        if ((have += 6) < 8) continue;
        have -= 8;
        out += (char)(bits >> have);
    }
    return out;
}

} // namespace Orchid
