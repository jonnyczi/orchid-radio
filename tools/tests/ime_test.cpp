// Types on the standard Zhuyin layout and checks the text. Built and run by test_ime.py.
#include "ime/composer.h"
#include <cstdio>

using Orchid::Ime::Composer;

static int failed = 0;

static void check(const char* what, const std::string& got, const std::string& wanted) {
    if (got == wanted) return;
    ++failed;
    printf("FAIL %s: got '%s', wanted '%s'\n", what, got.c_str(), wanted.c_str());
}

static std::string typed(Composer& c, const char* keys) {
    std::string out;
    for (; *keys; ++keys) {
        c.type(*keys);
        out += c.overflow();
    }
    return out;
}

static bool pick(Composer& c, const char* word) {
    for (const auto& w : c.candidates())
        if (Orchid::Ime::toUtf8(w.text, w.length) == word) {
            c.choose(w);
            return true;
        }
    return false;
}

int main() {
    Composer c;
    typed(c, "w96j0 ");
    check("a word", c.text(), "台灣");
    c.clear();
    typed(c, "ru42k7294n03"); // an everyday phrase that the big list lacks
    check("an everyday phrase", c.text(), "記得帶傘");
    c.clear();
    typed(c, "w96j0 ");
    typed(c, "18");
    check("an unfinished syllable", c.sound(), "ㄅㄚ");
    c.erase();
    check("erasing one sound", c.sound(), "ㄅ");
    c.erase();
    c.erase();
    check("erasing a syllable", c.text(), "台");
    c.clear();

    typed(c, "fu/3y94gji u4h4");
    check("before correcting", c.text(), "請再說一次");
    c.move(-4);
    check("the other word is offered", pick(c, "在") ? "yes" : "no", "yes");
    check("after correcting", c.text(), "請在說一次");
    c.move(9);
    while (c.cursor() < c.text().size() && c.move(1)) {}
    typed(c, "a87");
    check("a correction stays while typing on", c.text().substr(0, 15), "請在說一次");

    c.clear();
    check("a tone alone means nothing", c.type('4') ? "yes" : "no", "no");
    typed(c, "1j;4");
    check("a syllable that does not exist stays unfinished", c.text() + c.sound(), "ㄅㄨㄤ");
    c.clear();

    std::string all;
    for (int i = 0; i < 40; ++i) all += typed(c, "w96j0 ");
    all += c.take();
    std::string wanted;
    for (int i = 0; i < 40; ++i) wanted += "台灣";
    check("a long text loses nothing", all, wanted);
    check("and leaves nothing behind", c.empty() ? "yes" : "no", "yes");

    // Everything at once, for the memory checks: any keys in any order.
    unsigned seed = 1;
    for (int i = 0; i < 200000; ++i) {
        seed = seed * 1103515245 + 12345;
        const int r = seed >> 16 & 1023;
        if (r < 900) c.type("1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-6347    "[r % 45]);
        else if (r < 950) c.erase();
        else if (r < 1000) c.move(r % 5 - 2);
        else if (const auto words = c.candidates(); !words.empty()) c.choose(words[r % words.size()]);
        c.overflow();
        if (c.cursor() > c.text().size() || c.text().find('\0') != std::string::npos) {
            printf("FAIL after %d random keys\n", i);
            return 1;
        }
    }
    puts(failed ? "failed" : "ok");
    return failed != 0;
}
