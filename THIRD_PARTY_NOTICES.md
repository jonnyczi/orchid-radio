# Third-party components

Orchid Radio uses the following third-party resources. The map data is not
distributed with the repository: it is generated locally by the user.

## MonoMesh

Orchid Radio is a modified version of [MonoMesh](https://github.com/andrecolz/MonoMesh), Copyright Andrea Colzani and
contributors, GNU GPL v3. It was taken over in December 2026 at version 1.3.2 (commit 2befa32). The e-paper interface in
`src/`, the PaperMono hardware support, the map tools and the photos in `docs/images/papermono/` come from it. Its own mesh
and radio code was replaced by the official Meshtastic firmware; the bridge, the small-screen interface and the
Cardputer support are new.

## OpenStreetMap data

The maps produced by the project tools are derived from
**© OpenStreetMap contributors**, available under the
[Open Database License (ODbL) 1.0](https://opendatacommons.org/licenses/odbl/).
The attribution is written automatically into the metadata of the `.mmap`
containers and must remain visible wherever the data (or derived works such as
tiles) is redistributed. `.osm.pbf` files are not included in the repository:
every user must obtain them from an ODbL-compatible provider (e.g. Geofabrik).

## "Toner" map style

The Toner style rasterized by the tools is an interpretation of the **Toner**
theme by Stamen Design. Attribution: *Map tiles by Stamen Design, under
CC BY 3.0. Data by OpenStreetMap, under ODbL.*

## Roboto Condensed Bold (clock glyphs)

The e-paper clock glyphs embedded in `src/clock_font_large.h` and
`src/clock_font_small.h` are rasterized (by `tools/gen_clock_font.py`) from
**Roboto Condensed Bold**, Copyright 2011 Google Inc., licensed under the
[Apache License, Version 2.0](https://www.apache.org/licenses/LICENSE-2.0).
The embedded rasterizations are derived data from that font and are
redistributed under the same license. Regenerating the headers with a different
TTF (`--font <path>`) changes the font those files derive from, and the notice
must be updated accordingly.

## Meshtastic

The built firmware contains the official
[Meshtastic firmware](https://github.com/meshtastic/firmware), GNU GPL v3, at the
version pinned by the `meshtastic` submodule, with the changes in `patches/`.
Anyone who distributes a binary must offer the matching source, including those
changes. "Meshtastic" is a trademark of Meshtastic LLC; this project is neither
affiliated with nor endorsed by Meshtastic LLC.

## Small-screen interface

- Text uses the **efont** Unicode bitmap font included in M5GFX, (c) 2000-2001 /efont/ The Electronic Font
  Open Laboratory, under a 3-clause BSD license.
- The emoji in `src/lcd/emoji_data.cpp` are drawn by `tools/make_emoji.py` from **Noto Color Emoji**, Copyright
  Google Inc., under the [SIL Open Font License 1.1](https://openfontlicense.org), and stay under that license.
