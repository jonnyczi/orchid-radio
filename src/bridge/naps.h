#pragma once
// Short sleeps between two Bluetooth checks: the only way to rest the processor while a phone stays connected.
// Longer sleeps without a phone are the official doLightSleep(). Does nothing on boards built without power management.
#include <stdint.h>

namespace Orchid::Naps {

bool available();
/// Pins of two keys, low while pressed, that end a nap. Before the first allow().
void wakeOn(int key1, int key2);
/// The keys pressed around a nap since the last call (1, 2 or both): they may be released again by the time anybody looks.
uint8_t takePressed();
/// From the loop task, often. While `on`, the processor sleeps whenever no task has work.
void allow(bool on);
/// Asks a connected phone to check less often while dark, and as often as the official code wants otherwise.
/// `on`: Bluetooth is running at this moment. Asking it anything while it is off crashes.
void updatePhone(bool on, bool dark, uint32_t now);
/// The longest time until a connected phone gets a message through, 0 = none connected or not known.
uint16_t phoneEveryMs();
/// Milliseconds slept since the last call; `count` grows by the number of naps.
uint32_t takeSlept(uint32_t &count);

} // namespace Orchid::Naps
