# `orchid-tiles`: native map tile generator (C)

Does the same as `tools/mmap_converter.py`, as one program without Python and several times faster.

```bash
tools/native/build.sh            # needs zig or a C compiler ($ZIG, zig, tools/.toolchain, then $CC/cc)
tools/native/orchid-tiles --pbf region.osm.pbf --lat 25.04 --lon 121.56 --radius_km 8 --zooms 12,13,14 --output ./tiles
tools/native/orchid-tiles --pbf region.osm.pbf --bbox 24.9 121.4 25.2 121.7 --zooms 12,13,14 --output ./tiles
tools/native/orchid-tiles --tui  # asks for everything
tools/native/orchid-tiles --help
```

Tiles are written as `<output>/<z>/<x>/<y>.png`, ready for `/tiles` on the SD card. `build_vmap.sh` builds
`orchid-vmap`, the tool for vector `.mmap` files.

- **Cache:** `.pbf_cache/<area>_<crc32 of the bbox>.mosmb`, the same format as the Python tool, so they can share it.
- **Style by zoom:** low zoom levels leave out small roads, streams, tiny lakes and most labels, otherwise tiles turn
  black. Labels are sorted by population and limited per tile. Both tools follow the same rules.
- **Same picture:** line drawing imitates Pillow and text uses glyphs prepared from the same DejaVu fonts.
- **zlib** is compiled from `third_party/zlib` (zlib license).
- **Tests:** `python3 -m unittest discover -s tools/tests -v` builds the tools when needed and skips these tests without a compiler.
