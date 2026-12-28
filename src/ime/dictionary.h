#pragma once
// The Chinese dictionary in program memory (zhuyin.bin, made by tools/ime/make_dictionary.py), read
// in place: it needs no RAM. Knows nothing about screens or keys, so every interface can use it.
#include <functional>
#include <stddef.h>
#include <stdint.h>

namespace Orchid::Ime {

constexpr int MAX_WORD = 5;

struct Word {
    uint8_t length = 0;
    char16_t text[MAX_WORD] = {};
    float score = 0; // logarithm of how likely it is
    uint8_t start = 0; // the syllable where it goes, from Composer::candidates()
    bool operator==(const Word& other) const;
};

/// A syllable as a number: initial, medial, final, tone. 0 = none.
constexpr uint16_t syllable(int initial, int medial, int final, int tone) { return initial << 9 | medial << 7 | final << 3 | tone; }

class Dictionary {
public:
    Dictionary();
    /// Index of a syllable, or -1 when nothing is pronounced so.
    int find(uint16_t syllable) const;
    /// Every word that the syllables start with, down to single characters, each length by use. Ends when `each` returns false.
    void words(const uint16_t* indexes, int count, const std::function<bool(const Word&)>& each) const;

private:
    uint16_t _syllables, _characters;
    const uint8_t *_codes, *_firstChar, *_firstWord, *_chars, *_weights, *_words;
};

} // namespace Orchid::Ime
