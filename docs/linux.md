# Running BattleCat on Linux

The server (backend, proxy, game server) is native Linux. The client is the
Windows build running under Proton via umu-launcher: the launcher starts
`XDefiant.exe` suspended inside the same prefix and injects `BattleCat.dll`
exactly as on Windows, so no client code path changes.

## Client (umu/Proton)

Prerequisites: umu-launcher (`umu-run`) and a Proton build (an installed
GE-Proton is picked automatically; otherwise umu fetches UMU-Proton). Build the
Linux launcher and the Proton helpers with `linux/build.sh` (needs Rust and
MinGW-w64, `x86_64-w64-mingw32-g++`), copy the contents of a Windows-built client
package into the game folder as usual, then:

```sh
linux/umu-play.sh --name Alice          # local server (https://127.0.0.1)
linux/umu-play.sh --name Bob --server https://192.0.2.10:10443
```

Each name gets its own prefix (`~/.local/share/umu/battlecat-<name>`), so
several instances can run at once; `--shared-prefix` runs them in one prefix
instead. The game is launched detached (the launcher exits once the game is
connected; close the game window to stop). Logs are under
`~/.cache/battlecat/<name>.umu.log`; the launcher and game logs land in the
prefix (`drive_c/users/steamuser/AppData/Local/BattleCat` and the game folder).

First-time prefix setup (automatic) works around two Wine gaps the shipped
Windows client hits:

- There is no `%SystemDirectory%\curl.exe` in a Proton prefix, but the UPC
  loader spawns it for its backend HTTPS requests. `linux/curl-shim` is a
  small WinHTTP `curl.exe` implementing the `--config` interface that helper
  uses, including `pinnedpubkey` verification.
- Wine's `Windows.Data.Json` is stubbed (`TryParse` returns `E_NOTIMPL`), but
  the UPC runtime parses every backend reply with it. `linux/battlecat-json`
  implements the Json classes and is registered for them in the prefix.

Both helpers are MinGW-built by `linux/build.sh` into `build/linux/` (or by
`umu-play.sh` on first use). The game is started with `-nointro`; like on
Windows it then waits at the title screen for a key press (space) before it
joins the menu world.

## Verified

Season 3 client (`main_1963`) under GE-Proton 11 with a local server: backend
login/profile/store traffic, UPC session and ticket flow, proxy channels and
the client core (routing, CRC, certificate bypass) all work. Automated menu
input is not covered; the title screen press is manual.
