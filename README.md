<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/images/logo/orchid-radio-logo-dark-background.svg">
    <img src="docs/images/logo/orchid-radio-logo-light-background.svg" width="160" alt="Orchid Radio logo: an orchid whose side petals are radio waves">
  </picture>
</p>

# Orchid Radio

**Everything without a phone.** Chat, set up, back up and manage other Meshtastic nodes on the device itself, with its own
screen and keyboard. The phone app is optional.

<p align="center">
  <a href="https://www.youtube.com/watch?v=-1zDY7PgkoA"><img src="docs/images/video/watch.jpg" width="640" alt="Watch the two-minute video: Orchid Radio on the Cardputer ADV, your phone is optional"></a>
  <br><sub>Watch the two-minute video. Short on time? <a href="https://www.youtube.com/shorts/-U3C12l76k4">30 seconds</a>.</sub>
</p>

<p>
<img src="docs/images/cardputer/01-chats.png" width="32%" alt="Conversations: channels and people look different, with unread counts">
<img src="docs/images/cardputer/03-chat.png" width="32%" alt="A channel with new messages in English, Chinese and emoji">
<img src="docs/images/cardputer/13-nodes.png" width="32%" alt="Nodes with signal, distance in hops and when they were last heard">
<img src="docs/images/cardputer/15-compass.png" width="32%" alt="Compass with the direction and distance of other nodes">
<img src="docs/images/cardputer/16-monitor.png" width="32%" alt="Radio monitor">
<img src="docs/images/cardputer/12-menu.png" width="32%" alt="Menu">
</p>

*Cardputer screens, with made-up names.*

The radio side is the official [Meshtastic firmware](https://github.com/meshtastic/firmware), fetched when Orchid Radio
is built: mesh, encryption, channels, settings and the Bluetooth link. Orchid Radio adds the screens on top, so it talks
to every other Meshtastic node and follows official updates.

<p align="center">
  <a href="#how-this-was-made">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="docs/images/ai-built-human-tested-dark.svg">
      <img src="docs/images/ai-built-human-tested-light.svg" width="180" alt="AI-built, human-tested. Designed by an experienced developer, tested on real devices. Openly disclosed.">
    </picture>
  </a>
  <br><sub>The PaperMono version has not been tried on a real device yet.</sub>
</p>

## Devices

| Device | State |
|---|---|
| **M5Stack Cardputer ADV** with Cap LoRa | Runs on the real device, with the Android app and remote administration of another node. Early version, expect rough edges |
| **M5Stack PaperMono** with LoRa (C153) | **Never tried on a real device yet.** It builds and passes the automatic tests |

## What it does

- Chats in channels and encrypted direct messages: delivery marks, replies, reactions, emoji and quick replies.
  Shows Traditional Chinese.
- Types Traditional Chinese in Zhuyin (Cardputer ADV only for now): Fn+Space switches, Fn+K shows which key is which.
- Node list with search, sorting, favorites, notes on signal and battery, traceroute and position requests.
- Changes its own settings on the screen, and those of other nodes that accept this device as administrator, over the
  radio.
- Works with the official Meshtastic app over Bluetooth, at the same time as the device's own screen.
- Saves and loads settings and channels as `.cfg` files on the SD card, the format of the official Meshtastic app. A file
  exported there loads here: everything, or the channels only.
- Keeps receiving with the screen off, asleep between messages to save the battery. On the Cardputer it also sleeps while
  a phone is connected, in short naps: messages can then reach the app about a second later.
- "GPS power saving" (Cardputer, off by default) looks for a position only every 15 minutes while the screen is off.
- Shows what used the battery (your own node, first in the node list) and logs it to `OrchidRadio/battery.csv` on the SD card.
- PaperMono also: offline maps, alarms, clock, voice recorder and calculator.

### On the device or in the app

| | On the device | In the Meshtastic app |
|---|---|---|
| Channels, direct messages, replies, reactions | Yes | Yes |
| Name, region, radio, position, telemetry, MQTT, administrator keys | Yes | Yes |
| Settings of other nodes, over the radio | Yes | Yes |
| Save and load settings files | Yes, on the SD card | Yes, on the phone |
| Rarely used settings, or for hardware these devices lack | No | Yes |
| Add a channel from a QR code or link | Not yet | Yes |
| Search in messages | Not yet | Yes |
| Battery and radio readings of other nodes | Yes | Yes |
| Weather that other nodes send | Latest reading | Yes |
| Sensors plugged into this device | No | No |
| Map | PaperMono only | Yes |

### Was my message received?

| Mark | In a channel | To one person |
|---|---|---|
| `...` | Sending | Sending |
| One tick | Sent, nobody was heard passing it on | A node passed it on, no answer from the recipient yet |
| Two ticks | At least one node passed it on | The recipient's device received it |

Choose a message on the Cardputer to read this in words. The PaperMono writes it above the message. Meshtastic does not
report who received a channel message.

## Install

Download the file for your device from [Releases](../../releases).

**With [Launcher](https://github.com/bmorcelli/Launcher):** copy the file ending in `-launcher.bin` to the SD card and
install it from Launcher. Launcher stays on the device. Tried on the Cardputer ADV, where it
also took over the settings of the official firmware. Do not choose an option with "all data" if you want to keep them.

**Over USB:** the file ending in `-usb.bin` replaces everything on the device, **including Launcher and your settings**.

```bash
python3 -m pip install esptool
# First a copy of what is on it now (8MB for the Cardputer, 16MB for the PaperMono):
esptool --chip esp32s3 --port PORT read-flash 0 8MB backup.bin
esptool --chip esp32s3 --port PORT write-flash 0 orchid-radio-...-usb.bin
```

That copy contains your private keys: keep it to yourself.

**The SD card** needs no files. Fonts and emoji are in the firmware, and the device makes its own `OrchidRadio` folder for
chats and settings files.

At the first start, choose your region. To use the phone app, pair it in the app's Bluetooth list and type the number
that the device shows.

## Good to know

- **Settings files hold your channel keys.** With "Also my private key" they hold your identity as well. Files exported
  by the app or the official tools can hold it too. Never use one identity on two devices.
- To reach another node, region, preset and frequency slot must match: Settings, More settings, Radio.
- To administer another node, its owner first adds your public key there: Security, Admin key.
- Wi-Fi updates are switched off for now. Install new versions with Launcher or USB.

## Offline maps (PaperMono)

Make a map on a computer from an OpenStreetMap extract, for example from [Geofabrik](https://download.geofabrik.de/),
and copy the `.mmap` file into `/maps` on the SD card:

```bash
python3 -m pip install -r requirements.txt
python3 tools/mmap_converter.py --tui
```

## Build it yourself

```bash
git clone --recurse-submodules https://github.com/jonnyczi/orchid-radio.git
cd orchid-radio
tools/build.sh cardputer        # or papermono; needs PlatformIO
tools/package.sh cardputer mine # the files appear in dist/
```

| Folder | Contents |
|---|---|
| `meshtastic/` | The official firmware, a pinned version as a git submodule. Never edited |
| `patches/` | The few changes it needs, applied by `tools/build.sh` |
| `src/bridge/` | The only code that talks to the official firmware. Every interface uses it |
| `src/lcd/` | Interface for small color screens with a keyboard |
| `src/` | Interface for e-paper with touch |
| `variant/` | One folder per device: pins, power, screen and keys |

`tools/update_meshtastic.sh <version>` moves to another official version, builds, tests, and goes back if anything fails.
GitHub looks for new versions every week.

**Another device** needs a folder in `variant/` and, if its screen is similar, little else. The Cardputer's
`board.cpp` is the example.

## How this was made

I'm an experienced developer. I decide what Orchid Radio does and how it should work, and Claude Code writes all the code
I add to the projects it is based on. Every change goes through these steps:

- I approve the plan before any code is written. Smaller fixes I may go over afterwards, and have them changed if needed.
- AI reviews the code. I don't review it line by line myself.
- AI runs the automatic tests and, where it matters, uses the firmware on a device the way a user would.
- I have tried nearly every feature myself on a real Cardputer ADV.

**The PaperMono version is the exception:** it has only passed the automatic tests, because it has never run on a real
device. If something is broken, that's on me: please [open an issue](https://github.com/jonnyczi/orchid-radio/issues).

## Credits and license

Orchid Radio began as [MonoMesh](https://github.com/andrecolz/MonoMesh) by Andrea Colzani, a standalone Meshtastic
client for the PaperMono. The e-paper interface, the map tools and the PaperMono hardware support are based on it.

<details><summary>Photos of the e-paper interface, taken with MonoMesh</summary>

<img src="docs/images/papermono/chat.jpg" width="23%" alt="Chat with touch keyboard"> <img src="docs/images/papermono/main-menu.jpg" width="23%" alt="Main menu"> <img src="docs/images/papermono/nodes-redacted.jpg" width="23%" alt="Node list, names hidden"> <img src="docs/images/papermono/alarms.jpg" width="23%" alt="Alarms">

</details>

GNU General Public License v3.0, see [LICENSE](LICENSE). Other components are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This is not an official Meshtastic product. "Meshtastic" is a trademark of Meshtastic LLC, which neither endorses nor is
affiliated with this project.
