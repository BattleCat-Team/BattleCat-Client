#!/usr/bin/env bash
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

SERVER_PROJECT="${BATTLECAT_SERVER_PROJECT:-}"
if [[ -z "$SERVER_PROJECT" && -f "$ROOT/../BattleCat (Server)/server/gameserver/Cargo.toml" ]]; then
  SERVER_PROJECT="$ROOT/../BattleCat (Server)"
elif [[ -z "$SERVER_PROJECT" && -f "$ROOT/../BattleCat-Server/server/gameserver/Cargo.toml" ]]; then
  SERVER_PROJECT="$ROOT/../BattleCat-Server"
fi
if [[ -n "$SERVER_PROJECT" ]]; then
  echo "Building the Linux P2P host program..."
  cargo build --release --locked --manifest-path "$SERVER_PROJECT/server/gameserver/Cargo.toml" --target-dir "$ROOT/build/cargo-host"
  mkdir -p "$ROOT/build/linux"
  cp "$ROOT/build/cargo-host/release/battlecat-gameserver" "$ROOT/build/linux/.battlecat-host.tmp"
  mv "$ROOT/build/linux/.battlecat-host.tmp" "$ROOT/build/linux/battlecat-host"
else
  echo "BattleCat-Server not found alongside this repo (set BATTLECAT_SERVER_PROJECT to build battlecat-host)." >&2
fi

echo "Ready: copy the Windows-built client files into your game folder, then play with linux/umu-play.sh."
