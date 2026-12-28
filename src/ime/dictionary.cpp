#include "dictionary.h"
#include <math.h>
#include <string.h>

#ifndef ZHUYIN_BIN // the build may say where the file is
#define ZHUYIN_BIN "src/ime/zhuyin.bin"
#endif
asm(".section .rodata\n.balign 4\n.global orchid_zhuyin\norchid_zhuyin:\n.incbin \"" ZHUYIN_BIN "\"\n.balign 4\n.previous\n");
extern "C" const uint8_t orchid_zhuyin[];

namespace Orchid::Ime {

namespace {
uint16_t u16(const uint8_t* p, size_t i) { return p[2 * i] | p[2 * i + 1] << 8; }
uint32_t u32(const uint8_t* p, size_t i) { return u16(p, 2 * i) | (uint32_t)u16(p, 2 * i + 1) << 16; }

/// Weights are 20 ln(count). A long word is counted far less often than its parts, but fits better than they do.
float score(int weight, int length) { return weight / 20.0f + (length - 1) * 1.0f - 16.0f; }
} // namespace

bool Word::operator==(const Word& other) const { return length == other.length && !memcmp(text, other.text, length * sizeof(*text)); }

Dictionary::Dictionary() : _syllables(u16(orchid_zhuyin, 2)), _characters(u16(orchid_zhuyin, 3)) {
    _codes = orchid_zhuyin + 12;
    _firstChar = _codes + 2 * _syllables;
    const size_t end = _firstChar + 2 * (_syllables + 1) - orchid_zhuyin;
    _firstWord = orchid_zhuyin + (end + 3) / 4 * 4;
    _chars = _firstWord + 4 * (_syllables + 1);
    _weights = _chars + 2 * _characters;
    _words = _weights + _characters;
}

int Dictionary::find(uint16_t syllable) const {
    int low = 0, high = _syllables;
    while (low < high) {
        const int middle = (low + high) / 2;
        if (u16(_codes, middle) < syllable) low = middle + 1;
        else high = middle;
    }
    return low < _syllables && u16(_codes, low) == syllable ? low : -1;
}

void Dictionary::words(const uint16_t* indexes, int count, const std::function<bool(const Word&)>& each) const {
    if (count <= 0) return;
    Word word;
    const uint8_t* const begin = _words + u32(_firstWord, indexes[0]);
    const uint8_t* const end = _words + u32(_firstWord, indexes[0] + 1);
    for (int length = count < MAX_WORD ? count : MAX_WORD; length > 1; --length) {
        for (const uint8_t* p = begin; p < end; p += 2 + 2 * ((*p >> 6) + 1)) {
            if ((*p >> 6) + 2 != length) continue;
            bool same = true;
            for (int i = 1; i < length && same; ++i) same = u16(p, i) >> 5 == indexes[i];
            if (!same) continue;
            word.length = length;
            word.score = score((*p & 63) * 4, length);
            word.text[0] = u16(_chars, u16(_firstChar, indexes[0]) + p[1]);
            for (int i = 1; i < length; ++i) word.text[i] = u16(_chars, u16(_firstChar, indexes[i]) + (u16(p, i) & 31));
            if (!each(word)) return;
        }
    }
    word.length = 1;
    for (int i = u16(_firstChar, indexes[0]); i < u16(_firstChar, indexes[0] + 1); ++i) {
        word.text[0] = u16(_chars, i);
        word.score = score(_weights[i], 1);
        if (!each(word)) return;
    }
}

} // namespace Orchid::Ime
