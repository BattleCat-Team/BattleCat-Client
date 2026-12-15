# BattleCat – Client

BattleCat replaces XDefiant's online services, so you can play the game again
on your own or a community server. This repository is the client side: the
launcher and the files that go into the game folder.

Supported versions:

- **Season 2** (`s02_65`)
- **Season 3** (`main_1963`, the final release)

> [!NOTE]
> No game files are included. You need your own patched copy of XDefiant.

## Playing

1. Copy the **contents** of a BattleCat client package into your game folder,
   next to `XDefiant.exe`, keeping the subfolders.
2. Start `BattleCatLauncher.exe` in the game folder and press **Play**. The
   launcher detects the season. Use **Add server** to join a server.

**Two clients on one PC:** enable **Multiple game instances** in the launcher
settings and use a different player name for the second one.

**Linux:** the client runs under Proton with umu-launcher. `linux/build.sh` builds the
Linux launcher and the Proton helpers (needs Rust and MinGW-w64);
`linux/umu-play.sh --name NAME [--server URL] [--game-dir DIR]` prepares the prefix
and starts the game.

| What | Where |
|---|---|
| Launcher settings and log | `%LOCALAPPDATA%\BattleCat` |
| Game logs | `<game folder>\logs` (one file per game start; lines marked `!!` are problems) |
| Local game saves | `%APPDATA%\XDefiantRevival` |

## What is in here

| Folder | What it is |
| --- | --- |
| `client/launcher` | BattleCatLauncher (Rust, Tauri): server list, sign-in, starts `XDefiant.exe` and injects the client core |
| `client/battlecatv2` | The client core, shipped as `inject\BattleCat.dll`: routes the game's connections to the chosen server, handles TLS and re-applies its patches past the integrity checks (MinHook) |
| `client/upc` | Replacement for Ubisoft Connect's R2 interface (`uplay_r264.dll`, `upc_r2_loader64.dll`) |
| `client/common` | Game log and HTTPS helpers shared by the client parts |
| `client/package` | Files copied into the game folder as they are (BattlEye launcher settings) |
| `sdk` | The native addresses the client core needs per game build (`src/generated/builds.inc`), and PE image and byte pattern helpers |
| `tests` | Native tests for the client core, the SDK and the UPC replacement |
| `linux` | Proton helpers (`curl.exe` shim, Windows.Data.Json replacement, injector) and the Linux build and play scripts |

## Building

You need Visual Studio 2026 with *Desktop development with C++* and Rust
(stable, MSVC toolchain). Open `BattleCat.sln` and build `Release|x64`. The
DLLs and tests land in `build\bin\Release`, the launcher in
`build\cargo\release\battlecat-launcher.exe`. The first launcher build
downloads its crates.

A client package holds:

| Package path | Built file |
|---|---|
| `BattleCatLauncher.exe` | `build\cargo\release\battlecat-launcher.exe` |
| `inject\BattleCat.dll` | `build\bin\Release\BattleCatV2.dll` |
| `uplay_r264.dll`, `upc_r2_loader64.dll` | `build\bin\Release\` |
| `BattlEye\BELauncher.ini` | `client\package\BattlEye\BELauncher.ini` |

The tests are console programs in `build\bin\Release` (`SdkTests`,
`BattleCatV2Tests`, `UpcAllocationTests`, `UpcConcurrencyTests`,
`UpcModuleTests <folder of the DLLs>`); each exits with the number of failures.
The launcher's tests run with `cargo test --manifest-path client\launcher\Cargo.toml`.

## License

Third-party licenses: [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
BattleCat's own code has no license yet.
