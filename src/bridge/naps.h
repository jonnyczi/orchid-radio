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
/// Whether the user did something in the app, going by a packet from the phone. Being connected is not enough: heartbeats and
/// what the app sends by itself (its position, the time) must not count, or the phone would never be asked to check less often.
template <class Packet> bool isUserAction(const Packet &p)
{
    switch ((int)p.decoded.portnum) {
    case 1:  // text, also reactions
    case 8:  // waypoint
    case 70: // traceroute
        return true;
    case 3:  // position
    case 4:  // user info
    case 67: // telemetry
        return p.decoded.want_response && p.to != 0xffffffff; // asks another node for it
    case 6:  // admin: a setting, but not the clock (set_time_only, field 43: 32-bit value)
        return !(p.decoded.payload.size >= 2 && p.decoded.payload.bytes[0] == 0xdd && p.decoded.payload.bytes[1] == 0x02);
    default:
        return false;
    }
}
/// Asks a connected phone to check less often while dark, and as often as the official code wants otherwise.
/// `on`: Bluetooth is running at this moment. Asking it anything while it is off crashes.
void updatePhone(bool on, bool dark, uint32_t now);
/// UI task only. While held there are no naps, whatever allow() says: for a lit screen, at once.
void hold(bool on);
/// UI task only. Waits, but not beyond a key press or notify().
void wait(uint32_t ms);
void notify(); // from any task
/// The longest time until a connected phone gets a message through, 0 = none connected or not known.
uint16_t phoneEveryMs();
/// Milliseconds slept since the last call; `count` grows by the number of naps.
uint32_t takeSlept(uint32_t &count);

} // namespace Orchid::Naps
