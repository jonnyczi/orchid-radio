#pragma once
#include <cstddef>
#include <cstdint>

namespace Orchid::Lcd {

struct LogoBox {
    int16_t x, y, width, height;
};
extern const LogoBox LOGO_BOX;
extern const uint32_t LOGO_COLORS[16];
extern const size_t LOGO_SIZE;
extern const uint8_t LOGO_RUNS[]; // color << 4 | length; length 15 continues in the next byte

/// The startup picture, straight to a black screen: nothing else is ready yet. `Gfx` is a display or a 16-bit canvas.
template <class Gfx> void drawLogo(Gfx& g) {
    g.startWrite();
    int32_t at = 0;
    for (size_t i = 0; i < LOGO_SIZE; ++i) {
        const uint8_t run = LOGO_RUNS[i];
        int32_t length = run & 15;
        if (length == 15 && i + 1 < LOGO_SIZE) length += LOGO_RUNS[++i];
        while (length > 0) { // a run may go on in the next line
            const int32_t x = at % LOGO_BOX.width, part = length < LOGO_BOX.width - x ? length : LOGO_BOX.width - x;
            if (run >> 4) g.fillRect(LOGO_BOX.x + x, LOGO_BOX.y + at / LOGO_BOX.width, part, 1, LOGO_COLORS[run >> 4]);
            at += part;
            length -= part;
        }
    }
    g.endWrite();
}

} // namespace Orchid::Lcd
