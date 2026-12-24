# BattleCat – Client

XDefiant went offline in June 2025, and with it a game a lot of us still
wanted to play. BattleCat brings it back: we wrote our own replacement for the
online services the game talked to, so you can play again on a community
server or on one you host yourself.

(BattleCat was XDefiant's internal codename, and it felt like the right name
for this.)

This repository is the part that runs on your PC: the launcher and the files
that go into the game folder. The server lives in its own repository.

**Join us on Discord:** https://discord.gg/Q6hSpxJw79 – that's where test
dates, server addresses and help happen.

## No money, anywhere

Nobody makes money with BattleCat, in any part of the project. No donations,
no pay-to-play servers, no premium features, no ads, no paid access. It's a
preservation project done in our free time because we like the game.

BattleCat is not affiliated with or endorsed by Ubisoft. XDefiant and its
assets belong to Ubisoft. This repository contains no game files and never
will: you need your own copy of the game.

We have full respect for Ubisoft's intellectual property. If Ubisoft ever
requests that this project be taken down, simply reach out to us directly on
Discord (https://discord.gg/Q6hSpxJw79) or via GitHub — we will comply
immediately, remove the project, and under no circumstances re-upload or
redistribute it.

## What works

Season 2 (`s02_65`) and Season 3 (`main_1963`, the final release). The client
reads the game's build from the executable itself and tells you in the log
which one you have, even when it can't reach a server.

## Playing

1. Copy the **contents** of a BattleCat client package into your game folder,
   next to `XDefiant.exe`, keeping the subfolders.
2. Start `BattleCatLauncher.exe` from the game folder, add a server with
   **Add server**, and press **Play**.

Want two clients on one PC? Turn on **Multiple game instances** in the launcher
settings and give the second one a different player name.

On Linux the game runs under Proton with umu-launcher. There is no pre-built
Linux package yet, so Linux users need to build the client themselves:
`linux/build.sh` builds the launcher and the small Windows helpers Proton needs
(Rust and MinGW-w64 required), and `linux/umu-play.sh --name NAME --server URL`
sets up a prefix and starts the game.

If something goes wrong, the logs are the first thing we'll ask for:

- launcher settings and log: `%LOCALAPPDATA%\BattleCat`
- game logs: `logs` in the game folder, one file per start; lines marked `!!`
  are the interesting ones

## What's in here

- `client/launcher` – the launcher (Rust + Tauri): server list, sign-in, starts
  the game and loads the client core into it
- `client/battlecatv2` – the client core (`inject\BattleCat.dll`): sends the
  game's connections to your server and keeps its patches in place
- `client/upc` – our stand-in for the Ubisoft Connect interface the game expects
- `client/common` – logging and HTTPS bits the parts above share
- `sdk` – the game addresses the client core needs per build, plus small PE
  and pattern helpers
- `linux` – the Proton helpers and the Linux scripts
- `tests` – tests for all of the above

## Building

You need Visual Studio 2026 with *Desktop development with C++* and Rust
(stable, MSVC). Run `Build.bat`: it builds everything and puts a ready client
package in `output\client`. The first launcher build downloads its crates, so
give it a minute.

You can also open `BattleCat.sln` and build `Release|x64` yourself. The DLLs
and test programs end up in `build\bin\Release`, the launcher in
`build\cargo\release\battlecat-launcher.exe`. `Build.bat` then copies:

- `build\cargo\release\battlecat-launcher.exe` as `BattleCatLauncher.exe`
- `build\bin\Release\BattleCatV2.dll` as `inject\BattleCat.dll`
- `uplay_r264.dll` and `upc_r2_loader64.dll` from `build\bin\Release`
- `client\package\BattlEye\BELauncher.ini` as `BattlEye\BELauncher.ini`
- the P2P host runtime as `battlecat\host.zip`
- `THIRD-PARTY-NOTICES.txt` as `battlecat\licenses\THIRD_PARTY.txt`

The tests are plain console programs in `build\bin\Release` that exit with the
number of failures (`UpcModuleTests` wants the folder of the DLLs as its
argument). The launcher's tests run with
`cargo test --manifest-path client\launcher\Cargo.toml`.

## License

The libraries we use and their licenses are listed in
[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt). BattleCat's own code
doesn't have a license yet.
