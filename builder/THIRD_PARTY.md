# Programs by others

In `builder/bin`, built by [`src/build.sh`](src/build.sh) from unchanged sources unless noted:

| | From | Licence |
|---|---|---|
| `tex3ds`, `mkbcfnt` 2.3.0 | [devkitPro/tex3ds](https://github.com/devkitPro/tex3ds). Built with a small stand-in for ImageMagick (`src/Magick++.h`, `src/magick_shim.cpp`), and with one value set that `mkbcfnt` left unset | GPL-3.0-or-later (the stand-in too) |
| in both: stb_image | [nothings/stb](https://github.com/nothings/stb) | MIT or public domain |
| in `mkbcfnt`: FreeType 2.13.3 | [freetype.org](https://freetype.org) | FreeType License |
| `bannertool` 1.2.3 | [carstene1ns/3ds-bannertool](https://github.com/carstene1ns/3ds-bannertool) | MIT |
| `meshopt` | [meshoptimizer](https://github.com/zeux/meshoptimizer), from the PyPI package 0.2.30a0 | MIT |
| in `br3ds.elf`: libctru, citro3d, citro2d, Tremor, libogg | [devkitPro](https://devkitpro.org) | zlib; BSD |

Their licences are in [`licenses/`](licenses).

The Linux AppImage also holds [Python](https://github.com/astral-sh/python-build-standalone) (PSF) with Tcl/Tk (BSD), NumPy and Pillow; their licences are inside it.

Downloaded when the builder first runs, not part of this repo: [Godot](https://godotengine.org) 4.1.4 (MIT), [GDRE Tools](https://github.com/GDRETools/gdsdecomp) 2.7.4 (MIT), [makerom](https://github.com/3DSGuy/Project_CTR) 0.18.4 (MIT), [FFmpeg](https://ffmpeg.org) (GPL), [NumPy](https://numpy.org) (BSD) and [Pillow](https://python-pillow.org) (MIT-CMU).
