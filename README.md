Random fork i made to keep track of the overlay bug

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
Discord (https://discord.gg/Q6hSpxJw79) or via GitHub - we will comply
immediately, remove the project, and under no circumstances re-upload or
redistribute it.

## What works

Season 3 (`main_1963`, the final release) only. Support for Season 2 (`s02_65`)
is already 50% done and on its way.

## Playing

1. **Download `BattleCat-Client.zip`** from the releases in our assets repo [here](https://github.com/BattleCat-Team/BattleCat-Assets/releases/tag/base_release)
2. **Extract the contents** of the ZIP directly into your XDefiant game folder - right next to `XDefiant.exe`
   - Keep the folder structure intact (`battlecat`, `BattlEye`, `inject`, etc.) and **replace** existing files
3. **Run `BattleCatLauncher.exe`** from your game folder (if you want you can also add a shortcut to your desktop)
   - **Auto-updates:** The launcher has a built-in auto-updater, so you only need to download this ZIP once. Whenever we release a new update, just restart the launcher and it will update itself
4. **Add the official server:**
   - Click **+ Add server** in the bottom-left corner
   - Enter `45.94.31.65` and click **Check**, then **Add server**
5. **Sign in with Discord** and click **Play**!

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

## License

BattleCat's own code is licensed under the GNU General Public License v3.0
([LICENSE](LICENSE)). Third-party libraries and their licenses are listed in
[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
