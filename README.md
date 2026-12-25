<div align="center">

<img src="docs/br3ds-logo.png" alt="BR3DS" width="340">

### Buckshot Roulette, running natively on the Nintendo 3DS

Single player, and tables of 2 to 4 over local wireless or the internet.

[![Download](https://img.shields.io/github/v/release/xxlplay37/BDR3DS-Multiplayer-version-?label=download&color=8c2f2b)](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/releases/latest)
![Console](https://img.shields.io/badge/New%203DS%20%C2%B7%20XL%20%C2%B7%202DS%20XL-supported-c2185b)
![Game](https://img.shields.io/badge/game-v2.2.0-7b1fa2)
![Builder](https://img.shields.io/badge/builder-Windows%20%C2%B7%20Linux-00897b)
![Game files](https://img.shields.io/badge/game%20files-not%20included-555555)

**English** · [Français](README.fr.md)

[Get started](#get-started) · [Multiplayer](#multiplayer) · [Controls](#controls) · [Help](#help) · [For developers](#for-developers)

<br>

<img src="docs/screenshots/title.png" alt="Title screen" width="270"> <img src="docs/screenshots/gameplay.png" alt="Your turn against the dealer" width="270"> <img src="docs/screenshots/mp-table.png" alt="A multiplayer table with four players" width="270">

<img src="docs/screenshots/mp-shells.png" alt="The shells of the round are shown" width="270"> <img src="docs/screenshots/mp-code.png" alt="A lobby with its six-character code" width="270">

</div>

> [!IMPORTANT]
> **Bring your own game.** There is no game file in this repo or its downloads. The builder makes the CIA on your computer, from your own copy of Buckshot Roulette. That CIA is for you alone: please don't share it.

## What it is

The game rebuilt in C++ for the 3DS, not an emulator or a video stream. The top screen shows the table, the bottom one your side of it, with the stylus or the buttons.

- **The whole single-player game**: the dealer, every item, Double or Nothing, the endings.
- **Multiplayer for 2 to 4**, with bots on the empty seats if you like.
- **Stereoscopic 3D**, anti-aliasing, shadows, and a Split Table view.
- **A builder with one button**, for Windows and Linux.

This is a version of [saucekid's BR3DS](https://github.com/saucekid/BR3DS), the original port. Added here: the builder, everything taken from the game's v2.2.0 alone, and shorter codes for online tables.

## Get started

You need a 3DS with custom firmware, **your copy of Buckshot Roulette v2.2.0**, and about 7 GB of free space while the builder works.

**1. Get the builder** from the [latest release](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/releases/latest):

| | Download | Then |
| --- | --- | --- |
| **Windows** 10, 11 | `BR3DS-Builder-Windows.zip` | Install [Python](https://www.python.org/downloads/) (tick *Add python.exe to PATH*), unzip, start `BR3DS-Builder.bat` |
| **Linux**, Steam Deck | `BR3DS-Builder-x86_64.AppImage` | Make it executable and start it. Nothing to install |

**2. Make the CIA.** Choose the game's folder, press **Create the CIA**. The first time takes 10 to 20 minutes and downloads about 200 MB of tools.

<div align="center"><img src="docs/screenshots/builder.png" alt="The BR3DS Builder's window" width="440"></div>

**3. Install it.** Copy `br3ds.cia` to the SD card and open it with FBI.

**4. For sound**, the console needs `sdmc:/3ds/dspfirm.cdc`. If you don't have it, run the homebrew [DSP1](https://github.com/zoogie/DSP1) once.

More about the builder, and what to do if it stops: [builder/README.md](builder/README.md).

## Multiplayer

**MULTIPLAYER** on the title screen, then choose whom to play with:

| | How the others join | What it needs |
| --- | --- | --- |
| **Bots only** | | Nothing |
| **Local wireless** | They pick your table from a list | The game on every console |
| **Online** | They type your table's code, such as `ABC-234` | [A small relay server](server/README.md), free to host on Cloudflare |
| **Online, by address** | They type your address | TCP port 29320 open on the host's router |

The host's console runs the match. Drop out, and your seat is kept for a minute. Nothing online is encrypted, so choose a nickname you don't mind others seeing.

> [!NOTE]
> Multiplayer has been tested on emulated consoles only. If you try it on real ones, [tell us how it went](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/issues).

## Controls

| | |
| --- | --- |
| Choose · Confirm | D-Pad · **A** |
| Back · No | **B** |
| Use an item | Tap it |
| Read what an item does | Hold it |
| Pick up the shotgun | Tap its stock, or swipe up on it |
| Players' menu (multiplayer) | **START** |
| Quit | **START** + **SELECT** |

## Help

<details>
<summary><b>Does it run on an Old 3DS or 2DS?</b></summary>

It is experimental there: smaller textures, longer sounds at half the quality, and 30 frames a second at most.
</details>

<details>
<summary><b>The builder doesn't find my game</b></summary>

Choose the folder that holds `Buckshot Roulette.exe` (in Steam: right-click the game, *Manage*, *Browse local files*). Versions without multiplayer are too old: update the game first.
</details>

<details>
<summary><b>It takes a lot of room on my computer</b></summary>

The work folder is deleted by itself when the builder ends. **Clean up** in its window deletes the tools as well (about 600 MB). Your game and your CIA stay.
</details>

<details>
<summary><b>Can you send me the CIA?</b></summary>

No. It holds the game's files, which aren't ours to give away. Buckshot Roulette is on [Steam](https://store.steampowered.com/app/2835570/Buckshot_Roulette/) and [itch.io](https://mikeklubnika.itch.io/buckshot-roulette).
</details>

Something else? [Open an issue](https://github.com/xxlplay37/BDR3DS-Multiplayer-version-/issues) with your console's model, and the builder's `log.txt` if it is about the builder.

## For developers

| | |
| --- | --- |
| `src/` | The port: `game/` rules and flow, `gfx/` renderer, `net/` multiplayer, `ui/`, `audio/`, `platform/` |
| `builder/` | The builder, its bundled tools, and [how it works](builder/README.md#how-it-works) |
| `server/` | The online relay, in Python and for Cloudflare Workers |
| `tools/` | Reading and converting the game's scenes |
| `docs/` | [Rules](docs/rules.md) · [Multiplayer design](docs/multiplayer.md) |
| `tests/` | Rules, network and relay tests for the PC |

<details>
<summary><b>Building from source</b></summary>

After a change in `src/`, with devkitPro (`3ds-dev`) installed:

```sh
make prebuilt      # the program alone, for the builder to use
```

The whole pipeline without the builder needs devkitPro, makerom, bannertool, Python 3, ffmpeg, Godot 4.1, and your copy's Godot project in `Game Files/`:

```sh
python -m venv tools/.venv && tools/.venv/Scripts/pip install -r tools/requirements.txt meshoptimizer
make assets && make cia
```

With the v2.2.0 update's files in `local/update/` and Godot 4.5, run `make dump-update pack` between the two for its heaven scene, credits and statue, then `make dump-table pack-table` for multiplayer. `make dev=0 cia` leaves out the developer tools.

The Linux builder: `builder/linux/make-appimage.sh`. The tests: `make test` (with MSVC) and `make test-relay`.
</details>

## Credits

- **[Mike Klubnika](https://mikeklubnika.itch.io/)** made Buckshot Roulette. Please buy the game.
- **[saucekid](https://github.com/saucekid/BR3DS)** made BR3DS, the 3DS port this is based on.
- **[xxlplay37](https://github.com/xxlplay37)**: the builder and this version.
- Built with [devkitPro](https://devkitpro.org), citro3d, citro2d, [makerom](https://github.com/3DSGuy/Project_CTR), [bannertool](https://github.com/carstene1ns/3ds-bannertool), [Godot](https://godotengine.org) and [GDRE Tools](https://github.com/GDRETools/gdsdecomp). The bundled programs and their licences: [builder/THIRD_PARTY.md](builder/THIRD_PARTY.md).
- Made with a lot of help from AI (Claude), the original port and this version alike.

Buckshot Roulette is © Mike Klubnika. This is an unofficial fan project, not affiliated with or endorsed by its author, its publisher or Nintendo.
