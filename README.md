# SNESticle
SNESticle source code (circa ~2004) modified to build and run under "modern" windows 

Will build with VS2019 C++ community edition (via these project files https://github.com/tmaul/SNESticle/tree/main/SNESticle/Project/win32)

Pull requests welcome! Other platforms may follow

Latest download here:

https://github.com/tmaul/SNESticle/releases/tag/latest

Forked from:

https://github.com/iaddis/SNESticle

## Portable build (Linux, macOS, Windows)

The emulator core also builds with CMake on any little-endian platform (x86, x86-64, ARM).
The `snesticle` frontend needs SDL2; the `snheadless` test runner has no dependencies.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Install SDL2 first to get the windowed frontend, for example `sudo apt install libsdl2-dev`
on Debian/Ubuntu or `brew install sdl2` on macOS.

### snesticle (SDL2)

```bash
build/snesticle game.sfc [--scale N] [--fullscreen] [--mute]
```

| Key | SNES | Key | Function |
|---|---|---|---|
| Arrows | D-pad | Tab (hold) | Fast forward |
| Z / X | B / A | P | Pause |
| A / S | Y / X | F1 | Reset |
| Q / W | L / R | F2 / F4 | Save / load state |
| Enter | Start | Esc | Quit |
| Right Shift | Select | | |

The first game controller is mapped to pad 1. Battery RAM is saved to `<rom name>.srm` next to the ROM.

### snheadless (testing and benchmarking)

```bash
build/snheadless game.sfc 3000 --hash --shot 1000,2000 --input 400-405:S --wav
```

Runs a number of frames without a window and can print a hash of every frame, save PPM screenshots,
script joypad input and save the audio as WAV. It is useful for regression tests and for measuring speed.

## Cartridge coprocessors

| Chip | Tested with | Notes |
|---|---|---|
| DSP-1 | Super Mario Kart | Other DSP-1 games are untested |
| Super FX (GSU-1) | Star Fox | GSU-2 games (Yoshi's Island, Doom) are untested |
| SA-1 | Super Mario RPG | Character conversion type 1 is not emulated |

The coprocessor implementations are original code written from public hardware documentation.
