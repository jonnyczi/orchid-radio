#pragma once
// Turns typed Zhuyin into Chinese text: keys to syllables, syllables to the likeliest words, and
// corrections. The interfaces draw text(), cursor() and candidates(), and pass on the keys.
#include "dictionary.h"
#include <string>
#include <vector>

namespace Orchid::Ime {

class Composer {
public:
    static constexpr int MAX_SYLLABLES = 24; // more moves the beginning into the message

    /// A key of the standard Taiwanese layout, space = first tone. False when it means nothing here.
    bool type(char key);
    bool erase(); // the last sound, else the syllable before the cursor
    bool move(int by);
    void clear();
    bool empty() const { return _syllables.empty() && !_sound; }

    std::string text() const;          // the converted part, UTF-8
    size_t cursor() const;             // in bytes of text()
    std::string sound() const;         // the unfinished syllable in Zhuyin symbols
    std::string take();                // the whole text, and starts again
    std::string overflow();            // what had to leave because of MAX_SYLLABLES; ask after type()

    std::vector<Word> candidates() const; // for the word at the cursor
    void choose(const Word& word);

    static const char* symbol(char key);  // what a key types, for the guide; nullptr = nothing

private:
    struct Syllable {
        uint16_t index;
        uint8_t wordStart; // of the word that it is part of now
        char16_t shown;
        uint8_t fixed;     // length of the word chosen by hand that starts here
    };
    Dictionary _dictionary;
    std::vector<Syllable> _syllables;
    size_t _cursor = 0;
    uint16_t _sound = 0; // as syllable(), tone 0 while unfinished
    std::string _overflow;

    void convert();
};

std::string toUtf8(const char16_t* text, size_t length);

} // namespace Orchid::Ime
