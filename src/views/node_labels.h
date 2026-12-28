#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include "view_base.h"

namespace Orchid {

// Meshtastic Config.DeviceConfig.Role -> compact label, null when this firmware does not know it.
inline const char* roleName(uint8_t role) {
    static const char* const names[] = {"CLIENT", "MUTE", "ROUTER", "RTR-CLI", "REPEATER", "TRACKER", "SENSOR",
                                        "TAK", "CLT-HIDDEN", "LOST/FOUND", "TAK-TRK", "RTR-LATE", "CLT-BASE"};
    return role < sizeof(names) / sizeof(names[0]) ? names[role] : nullptr;
}

// Unknown codes keep the raw number: a "CLIENT" fallback would silently hide new roles.
inline void roleLabel(uint8_t role, char* out, size_t cap) {
    if (const char* name = roleName(role)) snprintf(out, cap, "%s", name);
    else snprintf(out, cap, "ROLE%u", (unsigned)role);
}

// Draws a string clipped to maxW px at the current text size, with "..." when it does not fit. The
// text is sanitized first (network names can carry control bytes and broken UTF-8).
inline void drawStringEllipsized(M5GFX& gfx, const char* text, int x, int y, int maxW) {
    char clean[128];
    sanitizeDisplayText(text, clean, sizeof(clean));
    if (gfx.textWidth(clean) <= maxW) {
        gfx.drawString(clean, x, y);
        return;
    }
    size_t len = strlen(clean);
    const int dotsW = gfx.textWidth("...");
    while (len > 0 && gfx.textWidth(clean) + dotsW > maxW) {
        // Drop whole characters: half a UTF-8 sequence would draw as garbage.
        do { --len; } while (len > 0 && ((unsigned char)clean[len] & 0xC0) == 0x80);
        clean[len] = '\0';
    }
    while (len > 0 && clean[len - 1] == ' ') clean[--len] = '\0';
    snprintf(clean + len, sizeof(clean) - len, "...");
    gfx.drawString(clean, x, y);
}

} // namespace Orchid
