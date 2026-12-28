# NixOS only: a shell in which PlatformIO's prebuilt compilers can run.
# Usage: $(nix-build --no-out-link tools/fhs.nix)/bin/orchid-fhs -c 'tools/build.sh'
{ pkgs ? import (builtins.getFlake "nixpkgs") { } }:
pkgs.buildFHSEnv {
  name = "orchid-fhs";
  targetPkgs = p: with p; [ python3 git gcc gnumake cmake ninja zlib libusb1 openssl ncurses5 libxml2 stdenv.cc.cc.lib udev curl expat bzip2 dejavu_fonts ];
  runScript = "bash";
}
