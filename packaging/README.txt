Totsugeki! Mix (TMix, PC-98) - native recompilation
====================================================

This program runs the PC-98 game "Totsugeki! Mix" (C-Lab, 1994) as native code. The game code was
translated from x86 to C. One game, one program: double-click tmix.exe and it starts.
The package does not contain the game data or any ROM. You must use your own legally obtained copy.

Derived from karmasugar's rusty-bin (the Rusty recompilation) - thank you, karmasugar.
This is non-commercial preservation research, unaffiliated with C-Lab; all rights to the game
belong to their owners. Maintenance capacity is limited; users are welcome to help each other.

Start
-----
Linux:      ./tmix <game>
Windows:    tmix.exe <game>   (or drag the disk image onto tmix.exe)

Without <game> (for example a double-click on tmix.exe), the program starts the game in its own
folder: the one .hdi file there, or the floppy images there, or the game files (TM.EXE) there.

<game> can be:
- a hard disk image (.hdi),
- a floppy image (.d88 or .hdm), or a folder with all floppy images of the game,
- a folder with the game files (TM.EXE and the other files).

Example:
    ./tmix "TMix.hdi"
On Windows the program has no console window: its log is in tmix.log next to tmix.exe.

ROMs
----
Put these files next to the game image, in a folder "roms" next to this program, or next to this program:
- FONT.ROM (288768 bytes): the PC-98 kanji font ROM. Without it, menu text is empty.
- ym2608_adpcm_rom.bin (8192 bytes): the YM2608 rhythm ROM. Without it, the drums are silent.
When a ROM is missing, the game shows a message on the screen, and the log lists the folders it searched.
You can also set TMIX_ROM_DIR=<folder>, TMIX_FONT_ROM=<file> or TMIX_RHYTHM_ROM=<file>.

Keys
----
Arrow keys      move
Z               jump / confirm
X               attack
Esc             the game's pause / save menu
Return          confirm in menus
P               host pause
F1 / F3         game speed up / down (F2 resets)
F5              save the game in the current slot (slots 1-9)
F4              load the current slot
F6 / F7         previous / next slot
F8              MP to max
F10             display filter
F11             full screen (Alt+Enter also works)
F12             stage clear
Caps Lock       god mode (infinite health + MP)

Gamepad
-------
Any gamepad that SDL3 knows (Xbox, PlayStation, Switch Pro, 8BitDo and others) works, also when you
connect it during the game. Button names of an Xbox pad:
D-pad, left stick   move
A                   jump (Z)
X                   attack (X)
Y                   jump+attack (Z + X)
Start               Return
Back / Select       pause
RB / LB             game speed up / down

Saves
-----
The package is portable: because of the file portable.txt, the saves (F5, files state1.sav ...
state9.sav) and the game's own continue data go to the folder save/ next to this program.
The disk image is never changed.
If you delete portable.txt (or the folder cannot be written), the files go to the user data folder:
Linux ~/.local/share/tmix, Windows %APPDATA%\tmix.

Settings (environment variables)
--------------------------------
TMIX_SCALE=<n>          window scale (default 2)
TMIX_MUTE=1             no sound
TMIX_FILTER=sharp|original|nearest|scanlines|xbrz|hqx|supereagle|crt|scalefx
TMIX_SAVE_DIR=<folder>  another save folder

Requirements
------------
Linux x86-64 (the SDL3 library is in lib/), or Windows 10 or newer, 64-bit (SDL3.dll is next to tmix.exe).

License
-------
The recompiler tools and the runtime of this project: MIT License (LICENSE), including the original
rusty-bin copyright notice. The game itself (C-Lab, 1994) belongs to its owners. This package
contains no game data, but the program contains code translated from the game; the MIT License
does not cover that code.

Third-party software in this package:
- ymfm by Aaron Giles (YM2608 sound chip emulation, compiled into the program): BSD 3-Clause License,
  licenses/ymfm-LICENSE.txt.
- SDL3 by Sam Lantinga and the SDL contributors (window, input, sound; lib/libSDL3.so.0 or SDL3.dll,
  unchanged): zlib License, licenses/SDL3-LICENSE.txt.
- The GCC runtime libraries (libstdc++, libgcc) are linked into the program under the GCC Runtime
  Library Exception.
- Windows: the MinGW-w64 runtime (with winpthreads) is linked into the program:
  licenses/MinGW-w64-runtime-LICENSE.txt (only in the Windows package).
