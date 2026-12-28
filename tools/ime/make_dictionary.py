#!/usr/bin/env python3
"""Packs the McBopomofo word list into src/ime/zhuyin.bin, which src/ime/dictionary.h reads in place.
Phrases for short messages come from everyday.txt.

Usage: make_dictionary.py <McBopomofo>/Source/Data src/ime/zhuyin.bin [kilobytes for words]

All little endian: "OZ01", u16 syllables, u16 characters, u32 bytes of words, then
  u16 syllable codes, sorted (see code())
  u16 first character of each syllable, and one more for the end
  u32 first word byte of each syllable, and one more for the end
  u16 characters, the most used first; u8 their weights
  words by first syllable, the most used first: u8 (length - 2) << 6 | weight / 4, u8 which character of the
  first syllable, then for each further one u16 syllable << 5 | which character
A weight is WEIGHT_STEP times the natural logarithm of how often it occurs.
"""
import collections
import math
import pathlib
import struct
import sys

WEIGHT_STEP = 20
MAX_LENGTH = 5
EVERYDAY = 1000  # everyday.txt counts at least as much as a word that occurs this often
TONES = {"ˊ": 2, "ˇ": 3, "ˋ": 4, "˙": 5}


def code(reading):
    """Initial, medial, final and tone in 14 bits: iiiii mm ffff ttt."""
    initial = medial = final = 0
    tone = 1
    for c in reading:
        n = ord(c)
        if c in TONES:
            tone = TONES[c]
        elif 0x3105 <= n <= 0x3119:
            initial = n - 0x3104
        elif 0x311A <= n <= 0x3126:
            final = n - 0x3119
        elif 0x3127 <= n <= 0x3129:
            medial = n - 0x3126
        else:
            raise ValueError(reading)
    return initial << 9 | medial << 7 | final << 3 | tone


def weight(count):
    return min(255, max(0, round(WEIGHT_STEP * math.log(count + 1))))


def main(data, output, budget=200):
    def rows(name):
        with open(f"{data}/{name}", encoding="utf-8") as file:
            for line in file:
                if not line.startswith("#"):
                    yield line.split()

    count = {r[0]: int(r[1]) for r in rows("phrase.occ") if len(r) >= 2 and r[1].isdigit()}
    # The count of a character is that of all its readings together: the usual reading gets all of it, the lesser
    # ones a half and a quarter, and the rare ones next to nothing.
    usual = [{r[0]: code(r[1]) for r in rows(f"heterophony{i}.list") if len(r) == 2} for i in (1, 2, 3)]

    def char_count(syllable, char):
        for i, readings in enumerate(usual):
            if readings.get(char) == syllable:
                return count.get(char, 0) >> i
        return min(2, count.get(char, 0)) if char in usual[0] else count.get(char, 0)

    chars = collections.defaultdict(list)
    usual_reading = {}
    for r in rows("BPMFBase.txt"):
        if len(r) >= 5 and r[4] == "big5" and len(r[0]) == 1 and ord(r[0]) < 0x10000:
            chars[code(r[1])].append(r[0])
            usual_reading.setdefault(r[0], r[1])
    usual_reading.update((r[0], r[1]) for r in rows("heterophony1.list") if len(r) == 2)
    codes = sorted(chars)
    for c in codes:
        chars[c] = sorted(dict.fromkeys(chars[c]), key=lambda x: -char_count(c, x))
    number = {c: i for i, c in enumerate(codes)}
    place = {(c, x): i for c in codes for i, x in enumerate(chars[c])}
    assert len(codes) < 2048

    found = {}
    everyday = []
    for line in pathlib.Path(__file__).with_name("everyday.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            word, *reading = line.split()
            count[word] = max(count.get(word, 0), EVERYDAY)
            # Without a reading each character has its usual one.
            everyday.append([word] + (reading or [usual_reading[x] for x in word]))
    for r in [*rows("BPMFMappings.txt"), *everyday]:
        word, reading = r[0], r[1:]
        if not 2 <= len(word) <= MAX_LENGTH or len(word) != len(reading):
            continue
        reading = tuple(code(x) for x in reading)
        where = [place.get(x) for x in zip(reading, word)]
        if None not in where and where[0] < 256 and all(x < 32 for x in where[1:]):
            found[word, reading] = where
    words = [b""] * len(codes)
    used = kept = 0
    for (word, reading), where in sorted(found.items(), key=lambda x: (-count.get(x[0][0], 0), x[0])):
        record = bytes([(len(word) - 2) << 6 | weight(count.get(word, 0)) // 4, where[0]])
        for c, w in zip(reading[1:], where[1:]):
            record += struct.pack("<H", number[c] << 5 | w)
        if used + len(record) > budget * 1024:
            break
        words[number[reading[0]]] += record
        used += len(record)
        kept += 1

    first_char, first_word = [0], [0]
    for c, w in zip(codes, words):
        first_char.append(first_char[-1] + len(chars[c]))
        first_word.append(first_word[-1] + len(w))
    everything = [x for c in codes for x in chars[c]]
    weights = bytes(weight(char_count(c, x)) for c in codes for x in chars[c])
    blob = b"OZ01" + struct.pack("<HHI", len(codes), len(everything), used)
    blob += struct.pack(f"<{len(codes)}H", *codes) + struct.pack(f"<{len(first_char)}H", *first_char)
    blob += b"\0" * (-len(blob) % 4) + struct.pack(f"<{len(first_word)}I", *first_word)
    blob += struct.pack(f"<{len(everything)}H", *map(ord, everything))
    blob += weights + b"".join(words)
    with open(output, "wb") as file:
        file.write(blob)
    print(f"{len(codes)} syllables, {len(everything)} characters, {kept} words, {len(blob) / 1024:.0f} KB")


if __name__ == "__main__":
    main(*sys.argv[1:3], *map(int, sys.argv[3:4]))
