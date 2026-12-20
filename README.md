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

## PSP build

SNESticle runs on the PSP as homebrew (custom firmware or an emulator such as PPSSPP).
Install the [pspdev](https://github.com/pspdev/pspdev) toolchain, then:

```bash
export PSPDEV=/path/to/pspdev
export PATH=$PSPDEV/bin:$PATH
psp-cmake -S . -B build-psp
cmake --build build-psp
```

Copy `build-psp/EBOOT.PBP` to `ms0:/PSP/GAME/SNESticle/` and put ROMs anywhere on the memory stick.
On start-up a file browser lists folders and `.sfc` / `.smc` / `.swc` / `.fig` files.

| PSP | SNES | | |
|---|---|---|---|
| D-pad / analog stick | D-pad | L / R | L / R |
| Cross / Circle | B / A | Start / Select | Start / Select |
| Square / Triangle | Y / X | L + R + Select | Menu |

The menu has save states (10 slots), screen size (1x, fit, 4:3, full screen), smoothing, frame skip
(auto or 0-5), CPU clock (222-333 MHz), sound, an FPS counter, VSync and reset / load ROM / exit.
Battery saves and save states are written to `SAVES/` next to `EBOOT.PBP`; settings to `SETTINGS.TXT`.

Video is drawn with the GPU from a texture the emulator renders into directly, and sound is played
at the SNES's native 32 kHz on a hardware channel, so no resampling is needed.

**Benchmark mode.** If `BENCH.TXT` exists next to `EBOOT.PBP`, each line
`<rom> <frames> [--hash] [--nodraw] [--shot N] [--input A-B:BUTTONS]...` is run as fast as possible
and the results are written to `BENCH_RESULT.TXT`. `--hash` prints the same per-frame hashes as
`snheadless`, so the PSP build can be compared with a desktop build.

The PSP build produces bit-identical frames to the desktop build on all the games listed below
(3000 frames each with scripted input, run in PPSSPP). Speed estimated in PPSSPP at 333 MHz,
drawing every frame, with no frame skip:

| Game | Estimated fps |
|---|---|
| Final Fantasy III, Shin Megami Tensei if | 83 |
| Super Mario Kart | 79 |
| The Legend of Zelda: A Link to the Past | 69 |
| Super Mario World | 67 |
| Super Mario RPG | 58 |
| Star Fox | 48 |

PPSSPP counts roughly one cycle per instruction and does not model the PSP's cache misses, so real
hardware will be slower than these figures. Without drawing, the same games run at 150-290 fps
(Star Fox: 57), so the default automatic frame skip should keep most games at full speed.
Run the benchmark mode on a real PSP to measure it.

## Cartridge coprocessors

| Chip | Tested with | Notes |
|---|---|---|
| DSP-1 | Super Mario Kart | Other DSP-1 games are untested |
| Super FX (GSU-1) | Star Fox | GSU-2 games (Yoshi's Island, Doom) are untested |
| SA-1 | Super Mario RPG | Character conversion type 1 is not emulated |

The coprocessor implementations are original code written from public hardware documentation.
