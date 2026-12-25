# BR3DS Builder

A window that turns your own copy of Buckshot Roulette into `br3ds.cia`. You choose the game's folder; it does the rest. *[Français plus bas.](#en-français)*

<img src="../docs/screenshots/builder.png" alt="The builder's window" width="420">

## What you need

- **Your copy of Buckshot Roulette, v2.2.0** (the one with multiplayer), for Windows or Linux.
- **Windows 10 or 11**, 64-bit, with **[Python](https://www.python.org/downloads/) 3.9 or later** (tick *Add python.exe to PATH* while installing), or
- **a 64-bit Linux** from 2022 or later (Ubuntu 22.04, Debian 12, Fedora 36, SteamOS). The AppImage brings its own Python.
- About 7 GB of free space while it works, and an internet connection the first time (about 200 MB).

No devkitPro, no Godot, no ffmpeg: what is needed is downloaded by itself and checked.

## Use

1. Windows: start **`BR3DS-Builder.bat`**. Linux: `chmod +x BR3DS-Builder-x86_64.AppImage`, then start it.
2. Choose the folder with `Buckshot Roulette.exe` in it. In Steam: right-click the game → *Manage* → *Browse local files*.
3. **Create the CIA.** Allow 10 to 20 minutes the first time.
4. Copy `br3ds.cia` to the SD card and install it with FBI.

**The CIA holds your game's files. Keep it for yourself: don't upload or share it.**

Without a window: `python builder/br3ds_builder.py --game "<folder>" --out br3ds.cia`; the AppImage takes the same options.

From the sources on Linux: `sudo apt install python3-tk python3-pip`, then `python3 builder/br3ds_builder.py`. `linux/make-appimage.sh` makes the AppImage.

## If it doesn't work

- The window says what went wrong; the whole log is `log.txt` in `%LOCALAPPDATA%\BR3DS` (Linux: `~/.cache/br3ds-builder`).
- That folder also keeps the downloaded tools (about 600 MB). **Clean up** in the window deletes them, never your game or the CIA; they are downloaded again if needed.
- The AppImage says something about FUSE: start it with `--appimage-extract-and-run`.
- Some antivirus programs hold back unknown programs. The ones in `builder/bin` are built from the sources in [`builder/src`](src/build.sh).
- No sound on the 3DS: the console needs `sdmc:/3ds/dspfirm.cdc` (the homebrew DSP1 makes it).

## How it works

`convert.py` runs the same scripts as the Makefile (`tools/`): the game's package is unpacked, turned back into a project (GDRE Tools), its scenes are read by Godot, and models, textures and sounds are converted for the 3DS. The game's folder is only read.

The Makefile starts from the game's v1.2.0 and takes multiplayer from the v2.2.0 update; here everything comes from v2.2.0.

`builder/bin/br3ds.elf` is this project's own program, already compiled (without any game file in it). **After changing something in `src/`, make it anew with `make prebuilt`** (needs devkitPro), or the builder goes on using the old one.

---

## En français

Une fenêtre qui transforme ta copie de Buckshot Roulette en `br3ds.cia`. Tu choisis le dossier du jeu, elle fait le reste.

**Il te faut** ta copie de Buckshot Roulette **v2.2.0** (avec le multijoueur), 7 Go libres, Internet la première fois, et soit Windows 10 ou 11 en 64 bits avec [Python](https://www.python.org/downloads/) 3.9 ou plus (coche *Add python.exe to PATH*), soit un Linux 64 bits de 2022 ou plus récent (l'AppImage apporte son propre Python).

1. Windows : lance **`BR3DS-Builder.bat`**. Linux : `chmod +x BR3DS-Builder-x86_64.AppImage`, puis lance-le.
2. Choisis le dossier qui contient `Buckshot Roulette.exe`.
3. **Créer le CIA** : 10 à 20 minutes la première fois.
4. Copie `br3ds.cia` sur la carte SD et installe-le avec FBI.

**Le CIA contient les fichiers de ton jeu : garde-le pour toi, ne le mets pas en ligne.**

Le bouton **Faire le ménage** efface les outils téléchargés (environ 600 Mo), jamais ton jeu ni le CIA.

En cas de problème, le journal est dans `%LOCALAPPDATA%\BR3DS\log.txt` (Linux : `~/.cache/br3ds-builder/log.txt`).
