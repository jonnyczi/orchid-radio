#include "composer.h"
#include <string.h>

namespace Orchid::Ime {

namespace {
// Key by key in the order of the symbols: 21 initials, 3 medials, 13 finals, tones 2 to 5.
constexpr char INITIALS[] = "1qaz2wsxedcrfv5tgbyhn", MEDIALS[] = "ujm", FINALS[] = "8ik,9ol.0p;/-", TONES[] = "6347";

int place(const char* keys, char key) {
    const char* found = key ? strchr(keys, key) : nullptr;
    return found ? found - keys + 1 : 0;
}
} // namespace

std::string toUtf8(const char16_t* text, size_t length) {
    std::string out;
    for (size_t i = 0; i < length; ++i) {
        const char16_t c = text[i];
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) out += {(char)(0xC0 | c >> 6), (char)(0x80 | (c & 63))};
        else out += {(char)(0xE0 | c >> 12), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63))};
    }
    return out;
}

const char* Composer::symbol(char key) {
    static const char* const I[] = {"ㄅ", "ㄆ", "ㄇ", "ㄈ", "ㄉ", "ㄊ", "ㄋ", "ㄌ", "ㄍ", "ㄎ", "ㄏ", "ㄐ", "ㄑ", "ㄒ", "ㄓ", "ㄔ", "ㄕ", "ㄖ", "ㄗ", "ㄘ", "ㄙ"};
    static const char* const M[] = {"ㄧ", "ㄨ", "ㄩ"};
    static const char* const F[] = {"ㄚ", "ㄛ", "ㄜ", "ㄝ", "ㄞ", "ㄟ", "ㄠ", "ㄡ", "ㄢ", "ㄣ", "ㄤ", "ㄥ", "ㄦ"};
    static const char* const T[] = {"ˊ", "ˇ", "ˋ", "˙"};
    if (const int i = place(INITIALS, key)) return I[i - 1];
    if (const int i = place(MEDIALS, key)) return M[i - 1];
    if (const int i = place(FINALS, key)) return F[i - 1];
    if (const int i = place(TONES, key)) return T[i - 1];
    return nullptr;
}

bool Composer::type(char key) {
    if (key >= 'A' && key <= 'Z') key += 32;
    // A sound typed twice replaces the first one, so a slip needs no erasing.
    if (const int i = place(INITIALS, key)) { _sound = (_sound & ~(31 << 9)) | i << 9; return true; }
    if (const int i = place(MEDIALS, key)) { _sound = (_sound & ~(3 << 7)) | i << 7; return true; }
    if (const int i = place(FINALS, key)) { _sound = (_sound & ~(15 << 3)) | i << 3; return true; }
    const int tone = key == ' ' ? 1 : place(TONES, key) ? place(TONES, key) + 1 : 0;
    if (!tone || !_sound) return false;
    const int index = _dictionary.find(_sound | tone);
    if (index < 0) return true; // no such syllable: it stays, to be corrected
    _sound = 0;
    if (_cursor < _syllables.size()) // typed inside a chosen word: that choice is over
        for (size_t i = 0; i < _cursor; ++i)
            if (i + _syllables[i].fixed > _cursor) _syllables[i].fixed = 0;
    _syllables.insert(_syllables.begin() + _cursor++, {(uint16_t)index, 0, 0, 0});
    convert();
    if (_syllables.size() > MAX_SYLLABLES) {
        size_t n = 1;
        while (n < _syllables.size() && !_syllables[n].wordStart) ++n;
        for (size_t i = 0; i < n; ++i) _overflow += toUtf8(&_syllables[i].shown, 1);
        _syllables.erase(_syllables.begin(), _syllables.begin() + n);
        _cursor = _cursor > n ? _cursor - n : 0;
        convert();
    }
    return true;
}

bool Composer::erase() {
    if (_sound) {
        if (_sound >> 3 & 15) _sound &= ~(15 << 3);
        else if (_sound >> 7 & 3) _sound &= ~(3 << 7);
        else _sound = 0;
        return true;
    }
    if (!_cursor) return !_syllables.empty();
    --_cursor;
    for (size_t i = 0; i <= _cursor; ++i)
        if (i + _syllables[i].fixed > _cursor) _syllables[i].fixed = 0;
    _syllables.erase(_syllables.begin() + _cursor);
    convert();
    return true;
}

bool Composer::move(int by) {
    const int to = (int)_cursor + by;
    if (_sound || to < 0 || to > (int)_syllables.size()) return !empty();
    _cursor = to;
    return true;
}

void Composer::clear() {
    _syllables.clear();
    _cursor = _sound = 0;
}

std::string Composer::text() const {
    std::string out;
    for (const auto& s : _syllables) out += toUtf8(&s.shown, 1);
    return out;
}

size_t Composer::cursor() const {
    size_t bytes = 0;
    for (size_t i = 0; i < _cursor; ++i) bytes += toUtf8(&_syllables[i].shown, 1).size();
    return bytes;
}

std::string Composer::sound() const {
    std::string out;
    const auto add = [&](const char* keys, int i) { if (i) out += symbol(keys[i - 1]); };
    add(INITIALS, _sound >> 9);
    add(MEDIALS, _sound >> 7 & 3);
    add(FINALS, _sound >> 3 & 15);
    return out;
}

std::string Composer::take() {
    const std::string out = text();
    clear();
    return out;
}

std::string Composer::overflow() {
    std::string out;
    out.swap(_overflow);
    return out;
}

/// Words that hold the syllable at the cursor (the last one at the end): first the suggested word and others in its
/// place, then what can start at this syllable, so that any character can be corrected.
std::vector<Word> Composer::candidates() const {
    std::vector<Word> out;
    if (_syllables.empty()) return out;
    const int at = _cursor < _syllables.size() ? _cursor : _cursor - 1, first = _syllables[at].wordStart;
    const auto add = [&](int start) {
        uint16_t indexes[MAX_WORD];
        int n = 0;
        while (n < MAX_WORD && start + n < (int)_syllables.size()) { indexes[n] = _syllables[start + n].index; ++n; }
        _dictionary.words(indexes, n, [&](const Word& w) {
            if (start + w.length <= at) return false; // the longest come first
            out.push_back(w);
            out.back().start = start;
            return true;
        });
    };
    add(first);
    if (at != first) add(at);
    return out;
}

void Composer::choose(const Word& word) {
    const int start = word.start;
    if (start + word.length > (int)_syllables.size()) return;
    for (int i = 0; i < (int)_syllables.size(); ++i) // other choices that it touches are over
        if (i < start + word.length && i + _syllables[i].fixed > start) _syllables[i].fixed = 0;
    for (int i = 0; i < word.length; ++i) _syllables[start + i].shown = word.text[i];
    _syllables[start].fixed = word.length;
    if (_cursor < _syllables.size()) _cursor = start + word.length; // on to the next word
    convert();
}

/// The likeliest way to cut the syllables into words, keeping what was chosen by hand.
void Composer::convert() {
    const int n = _syllables.size();
    struct Best { float score; int from; Word word; };
    std::vector<Best> best(n + 1, {-1e9f, 0, {}});
    best[0].score = 0;
    std::vector<uint16_t> indexes;
    for (const auto& s : _syllables) indexes.push_back(s.index);
    for (int start = 0; start < n; ++start) {
        if (best[start].score <= -1e9f) continue; // inside a chosen word
        const auto use = [&](const Word& w) {
            const float score = best[start].score + w.score;
            if (score > best[start + w.length].score) best[start + w.length] = {score, start, w};
        };
        if (const int length = _syllables[start].fixed) {
            Word w;
            w.length = length;
            for (int i = 0; i < length; ++i) w.text[i] = _syllables[start + i].shown;
            use(w);
            continue;
        }
        int limit = 1;
        while (start + limit < n && limit < MAX_WORD && !_syllables[start + limit].fixed) ++limit;
        int seen = 0; // of each length only the first one can win
        _dictionary.words(&indexes[start], limit, [&](const Word& w) {
            if (w.length != seen) use(w);
            seen = w.length;
            return w.length > 1;
        });
    }
    for (int end = n; end > 0; end = best[end].from) {
        const Best& b = best[end];
        for (int i = b.from; i < end; ++i) {
            _syllables[i].wordStart = b.from;
            _syllables[i].shown = b.word.text[i - b.from];
        }
    }
}

} // namespace Orchid::Ime
