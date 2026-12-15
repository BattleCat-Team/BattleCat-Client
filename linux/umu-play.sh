#!/usr/bin/env bash
# Start a game instance on Linux through umu/Proton.
#
# The Windows launcher and game run inside a Proton prefix; the launcher's own
# suspended-start + DLL injection stays untouched. Two Wine gaps are covered in
# first-time prefix setup: there is no System32 curl.exe (the UPC loader spawns it
# for backend HTTPS; linux/curl-shim replaces it) and Wine's Windows.Data.Json is
# stubbed (linux/battlecat-json implements it and is registered for the Json classes).
#
# Usage: umu-play.sh --name NAME [--game-dir DIR] [--server URL] [--proton PATH]
#                     [--prefix DIR] [--shared-prefix] [--wait]
# Each name gets its own prefix by default, so several instances can run at once:
#   umu-play.sh --name Alice & umu-play.sh --name Bob
# Environment overrides: BATTLECAT_GAME_DIR, BATTLECAT_SERVER_URL, BATTLECAT_PREFIX,
# PROTONPATH, GAMEID.
set -euo pipefail

NAME="" GAME_DIR="${BATTLECAT_GAME_DIR:-$HOME/Games/XDefiant-battlecat}" SERVER_URL="${BATTLECAT_SERVER_URL:-https://127.0.0.1}"
PROTON="${PROTONPATH:-}" PREFIX="${BATTLECAT_PREFIX:-}" SHARED=0 WAIT=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --name) NAME="${2:?--name needs a value}"; shift 2 ;;
    --game-dir) GAME_DIR="${2:?--game-dir needs a value}"; shift 2 ;;
    --server) SERVER_URL="${2:?--server needs a value}"; shift 2 ;;
    --proton) PROTON="${2:?--proton needs a value}"; shift 2 ;;
    --prefix) PREFIX="${2:?--prefix needs a value}"; shift 2 ;;
    --shared-prefix) SHARED=1; shift ;;
    --wait) WAIT=1; shift ;;
    -h|--help) sed -n '2,15p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) [[ -z "$NAME" ]] && NAME="$1" || { echo "Unexpected argument: $1" >&2; exit 2; }; shift ;;
  esac
done
[[ -n "$NAME" ]] || { echo "Usage: $0 --name NAME [--game-dir DIR] [--server URL]" >&2; exit 2; }
GAME_DIR="$(cd "$GAME_DIR" && pwd)"

command -v umu-run >/dev/null || { echo "umu-run not found. Install umu-launcher (https://github.com/Open-Wine-Components/umu-launcher)." >&2; exit 1; }
for file in XDefiant.exe BattleCatLauncher.exe inject/BattleCat.dll version.txt; do
  [[ -f "$GAME_DIR/$file" ]] || { echo "Missing $GAME_DIR/$file. Copy the contents of a BattleCat client package into the game folder first." >&2; exit 1; }
done

slug="$(printf '%s' "$NAME" | tr -c 'A-Za-z0-9_-' '_' | sed 's/^_//; s/_$//')"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
if [[ -z "$PREFIX" ]]; then
  if [[ "$SHARED" == 1 ]]; then PREFIX="$DATA_HOME/umu/battlecat"; else PREFIX="$DATA_HOME/umu/battlecat-$slug"; fi
fi
GAMEID="${GAMEID:-umu-battlecat$([[ "$SHARED" == 1 ]] || printf -- '-%s' "$slug")}"

# Proton: an installed GE-Proton if there is one, otherwise let umu fetch UMU-Proton.
if [[ -z "$PROTON" ]]; then
  for dir in "$HOME/.local/share/Steam/compatibilitytools.d"/GE-Proton*/; do
    [[ -x "$dir/proton" ]] && PROTON="$(basename "$dir")"
  done
fi
export GAMEID WINEPREFIX="$PREFIX"
[[ -n "$PROTON" ]] && export PROTONPATH="$PROTON"
[[ "$SHARED" == 1 ]] && export PROTON_VERB=run

# --- first-time prefix setup -------------------------------------------------
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HELPERS="${BATTLECAT_LINUX_HELPERS:-$ROOT/build/linux}"
ensure_helpers() {
  if [[ -f "$HELPERS/curl.exe" && -f "$HELPERS/battlecat-json.dll" ]]; then return; fi
  if [[ -f "$ROOT/linux/curl-shim/curl.cpp" ]] && command -v x86_64-w64-mingw32-g++ >/dev/null; then
    echo "Building the Proton helpers (first time)..."
    mkdir -p "$HELPERS"
    x86_64-w64-mingw32-g++ -O2 -static -o "$HELPERS/curl.exe" "$ROOT/linux/curl-shim/curl.cpp" -lwinhttp -lcrypt32 -lbcrypt
    x86_64-w64-mingw32-g++ -shared -static -O2 -o "$HELPERS/battlecat-json.dll" "$ROOT/linux/battlecat-json/battlecat-json.cpp" -lole32 -luuid
    return
  fi
  echo "Proton helpers not found in $HELPERS and MinGW-w64 is unavailable to build them." >&2
  echo "Install MinGW-w64 (Arch: mingw-w64-gcc) or run linux/build.sh, then retry." >&2
  exit 1
}

if [[ ! -f "$PREFIX/system.reg" ]]; then
  echo "Creating the Proton prefix (first time)..."
  umu-run "" >/dev/null 2>&1 || true
fi
SYSTEM32="$PREFIX/drive_c/windows/system32"
mkdir -p "$SYSTEM32"
ensure_helpers
changed=0
for helper in curl.exe battlecat-json.dll; do
  if ! cmp -s "$HELPERS/$helper" "$SYSTEM32/$helper" 2>/dev/null; then
    cp "$HELPERS/$helper" "$SYSTEM32/$helper"
    changed=1
  fi
done
if [[ "$changed" == 1 ]] || ! grep -q "battlecat-json" "$PREFIX/system.reg"; then
  for cls in JsonObject JsonValue JsonArray; do
    umu-run reg.exe add "HKLM\\Software\\Microsoft\\WindowsRuntime\\ActivatableClassId\\Windows.Data.Json.$cls" \
      /v DllPath /t REG_SZ /d 'C:\windows\system32\battlecat-json.dll' /f >/dev/null 2>&1 || true
  done
fi

# Seed the launcher settings (once, or when the requested server is not in the list).
# Proton's profile user is steamuser; SYSTEM32 is drive_c/windows/system32, so the
# profile root is two levels up from there (drive_c/users/<user>).
PROFILE="$PREFIX/drive_c/users/steamuser"
if [[ ! -d "$PROFILE" ]]; then
  for dir in "$PREFIX"/drive_c/users/*/; do
    [[ "$(basename "$dir")" != "Public" ]] && PROFILE="${dir%/}" && break
  done
fi
SETTINGS_DIR="$PROFILE/AppData/Local/BattleCat"
mkdir -p "$SETTINGS_DIR"
if [[ ! -f "$SETTINGS_DIR/settings.json" ]] || ! grep -qF "\"address\": \"$SERVER_URL\"" "$SETTINGS_DIR/settings.json"; then
  echo "Seeding launcher settings for $SERVER_URL..."
  python3 - "$SETTINGS_DIR/settings.json" "$SERVER_URL" "$NAME" <<'PYEOF'
import json, sys
path, url, name = sys.argv[1], sys.argv[2], sys.argv[3]
settings = {
    "servers": [{"name": "Local server", "address": url}],
    "selected": url,
    "playerName": name,
    "multipleInstances": True,
}
if __import__("pathlib").Path(path).exists():
    try:
        old = json.loads(open(path).read())
        if not any(s.get("address") == url for s in old.get("servers", [])):
            old["servers"].append({"name": "Local server", "address": url})
        old["selected"] = url
        old["multipleInstances"] = True
        settings = old
    except Exception:
        pass
open(path, "w").write(json.dumps(settings, indent=2) + "\n")
PYEOF
fi

# --- launch -------------------------------------------------------------------
mkdir -p "${XDG_CACHE_HOME:-$HOME/.cache}/battlecat"
PID_FILE="${XDG_CACHE_HOME:-$HOME/.cache}/battlecat/$slug.pid"
LOG_FILE="${XDG_CACHE_HOME:-$HOME/.cache}/battlecat/$slug.umu.log"
export BATTLECAT_DEBUG_PID_FILE="$PID_FILE"
export BATTLECAT_DEBUG_GAME_ARGS="${BATTLECAT_DEBUG_GAME_ARGS:-[\"-nointro\"]}"
cd "$GAME_DIR"
nohup umu-run BattleCatLauncher.exe --play --player "$NAME" >"$LOG_FILE" 2>&1 &
umu_pid=$!
echo "Started $NAME via umu (umu pid $umu_pid, log $LOG_FILE)."
if [[ "$WAIT" == 1 ]]; then
  wait "$umu_pid" || true
  [[ -f "$PID_FILE" ]] && echo "Game pid: $(cat "$PID_FILE")"
fi
