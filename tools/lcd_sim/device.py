#!/usr/bin/env python3
"""Drives a board running [env:cardputer-test] over USB: presses keys, fetches the screen, reads memory.

Usage: device.py <port> <output folder> < script
Script lines: "key <name|letter>", "fn <letter>", "type <text>", "wait <seconds>", "shot <name>",
"expect <regex> [seconds]", or anything test_port.h understands. Needs pyserial.
"""
import re
import sys
import threading
import time

import serial

KEYS = {"enter": 2, "back": 3, "del": 4, "esc": 5, "tab": 6, "up": 7, "down": 8, "left": 9, "right": 10, "button": 11}
PALETTE = [0x101418, 0x1F2830, 0x3A4752, 0xF4F7F9, 0xA9B8C4, 0xFFC04A, 0xFF7A66, 0x6FE08A,
           0x7CC4FF, 0x1D4F73, 0xF5A3C0, 0xB8E986, 0xD3B3FF, 0xFFAB87, 0x7FE0CF, 0xEEF3F6]


class Device:
    def __init__(self, port, folder):
        self.port, self.folder, self.serial, self.text = port, folder, None, ""
        self.log = open(f"{folder}/device.log", "ab")
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        while True:  # the port disappears while the device sleeps or restarts
            try:
                if self.serial is None:
                    self.serial = serial.Serial(self.port, 115200, timeout=0.1, write_timeout=2)
                data = self.serial.read(4096)
                self.log.write(data)
                self.log.flush()
                self.text += data.decode("utf-8", "replace")
            except (OSError, serial.SerialException):
                self.serial = None
                time.sleep(0.3)

    def send(self, line):
        for _ in range(20):
            try:
                self.serial.write((line + "\n").encode())
                return
            except (AttributeError, OSError, serial.SerialException):
                time.sleep(0.5)
        raise SystemExit("no device")

    def expect(self, pattern, start, seconds):
        end = time.time() + seconds
        while time.time() < end:
            match = re.search(pattern, self.text[start:])
            if match:
                return match.group(0)
            time.sleep(0.05)
        return None

    def shot(self, name):
        rows = {}
        for _ in range(4):  # a log line can land inside a row: ask again for what is missing
            start = len(self.text)
            self.send("shot")
            self.expect(r"@@P134:[0-9a-f]*#", start, 4)
            for y, data in re.findall(r"@@P(\d{3}):([0-9a-f]{240})#", self.text[start:]):
                rows[int(y)] = data
            if len(rows) == 135:
                break
        with open(f"{self.folder}/{name}.ppm", "wb") as f:
            f.write(b"P6\n240 135\n255\n")
            for y in range(135):
                for digit in rows.get(y, "6" * 240):  # red: this row never arrived
                    f.write(PALETTE[int(digit, 16)].to_bytes(3, "big"))
        print(f"shot {name}: {len(rows)} of 135 rows", flush=True)


def main(port, folder):
    device = Device(port, folder)
    time.sleep(1)
    failed = 0
    for line in sys.stdin:
        line = line.rstrip("\n")
        word, _, rest = line.partition(" ")
        if not line or line.startswith("#"):
            continue
        start = len(device.text)
        if word in ("key", "fn"):
            code = KEYS.get(rest)
            device.send(f"key {code} 0 {int(word == 'fn')}" if code else f"key 1 {ord(rest)} {int(word == 'fn')}")
            time.sleep(0.25)
        elif word == "type":
            for c in rest:
                device.send(f"key 1 {ord(c)} 0")
                time.sleep(0.03)
            time.sleep(0.3)
        elif word == "wait":
            time.sleep(float(rest))
        elif word == "shot":
            device.shot(rest)
        elif word == "expect":
            pattern, _, seconds = rest.rpartition(" ")
            found = device.expect(pattern, 0, float(seconds))
            failed += not found
            print(f"{'ok  ' if found else 'FAIL'} {pattern}: {found}", flush=True)
        else:
            device.send(line)
            answer = device.expect(r"@@(MEM|CARD|SOUND|MSG)[^\r\n]*", start, 45 if word == "card" else 2 if word in ("nodes", "sleep") else 5)
            if answer or word not in ("nodes", "sleep"):
                print(answer or f"no answer to: {line}", flush=True)
    return failed != 0


if __name__ == "__main__":
    raise SystemExit(main(*sys.argv[1:3]))
