#!/usr/bin/env bash
# Linux build of the client side: the Windows helpers a Proton prefix needs (curl.exe
# shim, Windows.Data.Json replacement, battlecat-inject.exe; built with MinGW-w64) and
# the Linux launcher. The Windows client files (BattleCat.dll, the UPC runtime) are built
# on Windows and copied into the game folder; they run under Proton via umu.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

command -v cargo >/dev/null || { echo "cargo is missing from PATH; install Rust." >&2; exit 1; }

if command -v x86_64-w64-mingw32-g++ >/dev/null; then
  echo "Building the Proton helpers (curl.exe shim, Windows.Data.Json replacement, battlecat-inject.exe)..."
  mkdir -p "$ROOT/build/linux"
  x86_64-w64-mingw32-g++ -O2 -static -o "$ROOT/build/linux/curl.exe" "$ROOT/linux/curl-shim/curl.cpp" -lwinhttp -lcrypt32 -lbcrypt
  x86_64-w64-mingw32-g++ -shared -static -O2 -o "$ROOT/build/linux/battlecat-json.dll" "$ROOT/linux/battlecat-json/battlecat-json.cpp" -lole32 -luuid
  x86_64-w64-mingw32-g++ -O2 -static -municode -o "$ROOT/build/linux/battlecat-inject.exe" "$ROOT/linux/battlecat-inject/battlecat-inject.cpp"
else
  echo "MinGW-w64 (x86_64-w64-mingw32-g++) not found: skipping the Proton helpers." >&2
  echo "The game client needs them; install MinGW-w64 (Arch: mingw-w64-gcc, Debian: g++-mingw-w64-x86-64) and re-run." >&2
fi

echo "Building the Linux launcher..."
cargo build --release --manifest-path "$ROOT/client/launcher/Cargo.toml"
mkdir -p "$ROOT/build/cargo/release"
cp "$ROOT/client/launcher/target/release/battlecat-launcher" "$ROOT/build/cargo/release/.battlecat-launcher.tmp"
mv "$ROOT/build/cargo/release/.battlecat-launcher.tmp" "$ROOT/build/cargo/release/battlecat-launcher"

echo "Ready: copy the Windows-built client files into your game folder, then play with linux/umu-play.sh."
