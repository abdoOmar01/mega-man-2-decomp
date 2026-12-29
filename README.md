# Mega Man 2 Decompilation

An unofficial decompilation of the NES game *Mega Man 2* (USA) that runs as a native Windows program, in true
widescreen, at a steady 60 frames per second and without flicker.

| | |
|---|---|
| ![Heat Man's stage](docs/screenshots/heat.png) | ![Air Man's stage](docs/screenshots/air.png) |
| ![Wood Man's forest](docs/screenshots/wood.png) | ![A giant fish in Bubble Man's stage](docs/screenshots/bubble.png) |
| ![The beams in Quick Man's stage](docs/screenshots/quick.png) | ![Flash Man's stage](docs/screenshots/flash.png) |
| ![Metal Man's stage](docs/screenshots/metal.png) | ![Crash Man's tower](docs/screenshots/crash.png) |
| ![Wily's machine](docs/screenshots/machine.png) | ![The last fight](docs/screenshots/alien.png) |

**You need your own copy of the ROM.** There is no ROM and no game data in this repository, and the game cannot be
built without it. A finished exe contains data from your ROM, so please don't share it.

> **State of the project:** all stages, the bosses and the ending run in widescreen. That was checked with automatic play
> that starts in each room, not yet by a person from beginning to end. See [State](#state). With `aspect = original`
> and `smooth = no` you get the picture and timing of the NES.

## Building

You need [MSYS2](https://www.msys2.org/) with these packages, in its UCRT64 shell:

```sh
pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,SDL2,python,python-yaml,python-numpy}
```

Put the ROM into this folder, under any name that ends in `.nes`. Only this version works,
because every address in the code belongs to it: SHA-1 `2290d8d839a303219e9327ea1451c5eea430f53d`.

```sh
cmake -B build/release -G Ninja
cmake --build build/release
```

The game is `build/release/megaman2.exe`. It is a single file that needs nothing else.

## Playing

| | Keyboard | Gamepad |
|---|---|---|
| Move | Arrow keys | D-pad, left stick |
| A (jump) | X | A |
| B (shoot) | Z | B, X |
| Start (weapons) | Enter | Start |
| Select | Right Shift, Backspace | Back |
| Full screen | F11, Alt+Enter | |
| Quick save, load | F5, F7 | |
| Quit | Esc | |

The first start writes `megaman2.ini` next to the exe, with all settings explained: keys, picture shape, volume.

## How it works

1. `tools/recomp.py` translates the 6502 machine code in the ROM into C (`gen/`, never committed).
2. `runtime/` is the machine around it: processor state, picture, sound, input, quick save. Code that was never
   translated still runs, in a small interpreter.
3. `runtime/wide.c` draws the wide picture. It does not stretch the finished picture: it reads the map from the ROM
   and collects every sprite before the game throws away what does not fit.
4. `tools/scenery.py` fills the space beside rooms that are only one NES screen wide. It picks columns
   of the same stage that fit next to the room; `config/scenery.yaml` changes single rooms.
5. `runtime/grow.c` continues menus and the pictures of the ending, which have no map, to both sides.

`config/megaman2.yaml` holds names, entry points and the places where the wide picture steps into the game's code.

## How it is checked

The console version is made with `cmake -B build/cmake -G Ninja -DWIN32_GUI=OFF` and `cmake --build build/cmake`.

```sh
python tools/asm.py                  # does the disassembly still build the same ROM?
python tools/regress.py --diff       # 17 fixed cases against stored logs and the interpreter
python tools/explore.py --diff       # random play from all screens, against the interpreter
python tools/explore.py --wide 426   # ...in widescreen: crashes, late frames, differences from the NES picture
python tools/flicker.py              # does an object vanish for a moment?
python tools/appear.py               # does an enemy appear in the middle of the picture? Also at the real beginning of each stage
```

`megaman2.exe --room STAGE:ROOM` starts in any room (`tools/rooms.py` lists them).
`--stage STAGE[:PLACE]` starts a stage exactly as the game does, or (place 1 and 2) as after a death. `--wide-check`
compares the middle of the wide picture with the original one.

## State

| Part | State |
|---|---|
| Playable game | done, with the ending |
| 60 FPS, no flicker | done; no late frame in random play from all screens |
| Rooms, enemies and bosses in widescreen | done, up to 640 pixels (8:3) |
| Scenery beside narrow rooms | done, chosen by a program and looked over once |
| Readable C, editable maps and graphics | not planned yet |

What differs from the NES in widescreen:

- Enemies wake up earlier, because more of the room is visible, and shots fly to the edge of the wide picture.
- When a stage begins, all enemies in the picture are there before Mega Man arrives.
- The game has room for 16 enemies at a time. With very wide pictures there can be more, above all in Heat Man's stage;
  the last ones then come a little later.
- The beams in Quick Man's stage go on beside the room, but they start and hurt exactly as on the NES.
- Beside some rooms the scenery is the room itself, as in a mirror. You cannot go there.
- The stars of the last fight and the leaves, snow and stars of the ending are repeated beside the original picture.

[Mega Man](https://github.com/abdoOmar01/mega-man-decomp) was done in the same way. The same runtime also drives the
[MOTHER](https://github.com/abdoOmar01/maternal-decomp),
[MetaFight](https://github.com/abdoOmar01/meta-fight-decomp) and
[Kirby's Adventure](https://github.com/abdoOmar01/star-rod-decomp) decompilations.

## Legal

This is a fan project for study and for playing a game you own. It is not connected with Capcom.
*Mega Man* and everything in it belong to their owners.
