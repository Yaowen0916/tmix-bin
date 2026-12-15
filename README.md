# Totsugeki! Mix (TMix, PC-98), native recompilation

> This project contains no game files, ROMs, BIOS or music assets, and provides no download links.
> Please use your own legally obtained original files with this tool, locally.
> This is non-commercial preservation research. The engine combines work and knowledge
> from many predecessors online — it is not one person's work; see the credits below.
> Maintenance capacity is limited; users are welcome to help each other.
> All game titles and trademarks belong to their respective owners. No affiliation or endorsement.

*Totsugeki! Mix*（突撃!みっくす, C-Lab, 1994, NEC PC-98) as a native program for Linux and Windows.
The game code is translated from x86 to C; a small runtime emulates the PC-98 hardware around it.
One game, one program: double-click `tmix.exe` and it starts — no menu, no launcher.

## Thanks

This project stands on the shoulders of **karmasugar's [rusty-bin](https://github.com/karmasugar/rusty-bin)**,
the native recompilation of *Rusty* (C-Lab's earlier PC-98 action game). The x86-to-C translator, the
PC-98 runtime, and the "bring your own game files" sharing model are all from rusty-bin; Totsugeki! Mix
shares Rusty's engine lineage, so adapting it was mostly a matter of coverage work and fixes, not
reinvention. Thank you, karmasugar.

Thanks also to **Aaron Giles** for [ymfm](https://github.com/aaronsgiles/ymfm) (FM sound core) and to
the **SDL** team.

*Totsugeki! Mix* is a 1994 work by **C-Lab**. This is a fan preservation project, unaffiliated with
C-Lab, and implies no endorsement or license. All rights to the game belong to their owners.

## What you need

- Your own copy of Totsugeki! Mix, as a hard disk image (`.hdi`), floppy images (`.d88`, `.hdm`),
  or a folder with the game files (`TM.EXE`, the `STORY*`/`ENEMY*` modules, and the
  `PDR.COM`/`PPSDRV.COM`/`PMDB2.COM` sound drivers).
- `FONT.ROM` (288768 bytes): the PC-98 kanji font ROM. Without it, menu text is empty.
- `ym2608_adpcm_rom.bin` (8192 bytes): the YM2608 rhythm ROM. Without it, the drums are silent.

This repository and the releases contain no game data and no ROMs. You need your own copy of the game.

## Launch

Download the package for your system from the releases and unpack it. Put the game image and the two
ROMs in the same folder as the program (the ROMs can also go in a folder `roms` there).

- Windows: double-click `tmix.exe`, or drag the disk image onto it.
- Linux: `./tmix`, or `./tmix <game>`.

Without `<game>`, the program starts the game in its own folder: the one `.hdi` file there, the floppy
images there, or the game files (`TM.EXE`) there. The log is in `tmix.log` next to the program
(Windows) or on the terminal (Linux).

## Controls

| Key | Action |
|---|---|
| Arrow keys | move |
| Z | jump / confirm |
| X | attack |
| Esc | the game's pause / save menu |
| Return | confirm in menus |
| P | host pause |
| F1 / F3 | game speed up / down (F2 resets) |
| F4 / F5 | load / save the current slot |
| F6 / F7 | previous / next save slot (1-9) |
| F8 | MP to max |
| F10 | display filter |
| F11 or Alt+Enter | full screen |
| F12 | stage clear |
| Caps Lock | god mode (infinite health + MP) |

Gamepads work too (Xbox names): D-pad or left stick move, A jump, X attack, Y jump+attack,
Start = Return, Back = pause, RB / LB game speed.

Saves go to `save/` next to the program (portable mode).

Settings are environment variables with the `TMIX_` prefix, for example `TMIX_SCALE=<n>` (window
scale, default 2), `TMIX_MUTE=1`,
`TMIX_FILTER=sharp|original|nearest|scanlines|xbrz|hqx|supereagle|crt|scalefx`,
`TMIX_ROM_DIR=<folder>`, `TMIX_FONT_ROM=<file>`, `TMIX_RHYTHM_ROM=<file>`, `TMIX_SAVE_DIR=<folder>`.

## Build

Linux, with CMake 3.25+, Ninja, a C/C++ compiler, [uv](https://docs.astral.sh/uv/), SDL3 and `glslc`
(shaderc). The build reads your game files and generates the C code from them. The three menu fixes
(main-menu and difficulty-screen edge detection, keyboard debounce) are applied to the generated code
automatically during the build (`tools/recomp/patch_tm.py`); if they cannot be applied, the build
fails instead of silently producing a game with broken menus.

```sh
uv sync
mkdir -p roms
cp /path/to/FONT.ROM /path/to/ym2608_adpcm_rom.bin roms/
.venv/bin/python tools/extract.py "/path/to/TMix.hdi" -o build/files/ja
.venv/bin/python tools/lz_unpack.py build/files/ja/TMIX build/unpacked/ja --copy-plain
.venv/bin/python tools/exepack.py build/unpacked/ja
cmake --preset linux-dev
cmake --build --preset linux-dev
# -> build/linux-dev/tmix (window) and build/linux-dev/tmix_headless
./build/linux-dev/tmix "roms/TMix.hdi"
```

Release packages (in `build/packages/`):

```sh
cmake --preset linux-release && cmake --build --preset linux-release && cpack --preset linux-release
cmake --preset win-release && cmake --build --preset win-release && cpack --preset win-release
```

The Windows package is cross-compiled with MinGW-w64. It needs the SDL3 MinGW development package
(`SDL3-devel-<version>-mingw.tar.gz` from the SDL releases) unpacked in `tools/external/`.

## License

The code of this project: MIT License (`LICENSE`), including the original rusty-bin copyright notice.
Third-party code: ymfm (BSD-3-Clause, `third_party/ymfm`), SDL3 (zlib). The game belongs to its
owners. Programs built from this repository contain code translated from the game; the MIT License
does not cover that code.
