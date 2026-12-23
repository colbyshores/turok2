# Turok 2: Seeds of Evil — PC and Nintendo 3DS port

A native port of **Turok 2: Seeds of Evil** (Nintendo 64, US 1.0) to PC and to the Nintendo 3DS. It compiles the game's own
decompiled C for the host and draws it with a **state-driven native renderer**. There are no F3DEX display lists, no display-list
interpreter and no GBI headers in this tree. The game stages draw calls through a small graphics layer (`port/include/turok_gfx.h`),
and an OpenGL backend (PC) or a Citro3D/PICA200 backend (3DS) draws them.

> **Source only. No game data is included.** You need your own Turok 2 cartridge dump (`baserom.us.z64`, SHA1
> `fb0400f21e3f043939ab56500c7b12a3231006f1`). The build reads the ROM and never commits anything from it.

## Where this comes from

This repository is a fork of **[mgrz18/turok2-decomp](https://github.com/mgrz18/turok2-decomp)**, the matching decompilation of
Turok 2 (C that compiles back to the exact N64 ROM) and the native-port groundwork built on it. The matching decomp and the first
native port of the same C come from that project's history. This fork replaces the GBI renderer with the state-driven one and adds the
3DS target.

- The branch point is `0e190001`, tagged `pre-native-baseline`. It is the last commit that still had display lists.
- **Branches.** `main` is this port. **`n64-matching`** keeps the old `main` as it was: the byte-exact ROM build (`make verify`),
  the display-list renderer and the original README. Matching work continues there. The port does not build the N64 ROM.
  Use `git log pre-native-baseline..main` for what this fork changed.

Other projects this port builds on or checks itself against:

- **[Drahsid/turok3](https://github.com/Drahsid/turok3)** and **[Drahsid/LibTEngine](https://github.com/Drahsid/LibTEngine)** — Turok 3 decomp and the
  reverse-engineered structs of the shared engine.
- **[AbuN64/ragewars-decomp](https://github.com/AbuN64/ragewars-decomp)** (CC0) — Turok: Rage Wars, the same engine a year later. It is the
  reference for settling ambiguities in Turok 2's renderer. Its code may be reused; ideas and measured constants only from
  GPL projects.
- **[colbyshores/turok](https://github.com/colbyshores/turok)** (Turok: Dinosaur Hunter, PC/3DS port) — the origin of the state-driven
  renderer design. Fixes found here for it are listed in [docs/upstream-to-turok.md](docs/upstream-to-turok.md).
- **[libultraship](https://github.com/Kenix3/libultraship)** (Harbour Masters) — window, audio, input, resource archives and the
  Controller Pak layer. This port does not use its renderer.
- **[decompals/ultralib](https://github.com/decompals/ultralib)** — the libultra sources of the N64 build (submodule under `lib/`; not
  needed for the port).
- Tools: [ethteck/splat](https://github.com/ethteck/splat), [m2c](https://github.com/matt-kempster/m2c),
  [decomp-permuter](https://github.com/simonlindholm/decomp-permuter) (all used by the matching branch). See [CREDITS.md](CREDITS.md).

## Status (2026-12-23)

| | |
|---|---|
| PC (Linux, Mesa, 64-bit) | A new game plays through every level and boss to the good ending with every frame drawn. Pictures match the GBI baseline in 144 scene comparisons. |
| 3DS, in the Mandarine emulator | Boots, plays the intro, starts a new game, split screen with 2 and 4 players. Memory checked with an Old 3DS's 64 MB. |
| **3DS, real console** | **Not run yet.** Speed on an Old 3DS is untested, and a speed pass has not started. |
| Not tested | Sound and music correctness, live controls, stereo 3-D, a real monitor/GPU, Wayland, high-DPI, physical gamepads, multiplayer saves. |
| Not working | macOS (its window cannot open with this renderer yet). Windows has not been tried. |

The full list is in [docs/STATUS.md](docs/STATUS.md) ("Open"), the reasons for every choice in [docs/decisions.md](docs/decisions.md), and the
differences from the Turok 1 renderer API in [docs/render-api-deltas.md](docs/render-api-deltas.md).

## Build the PC version (Linux)

Checked on a fresh clone (clang 18, Linux, with SDL2 and the libraries below installed): the build, then `tools/port/gates.sh`, all passed.

**You need:** `git`, `cmake`, `ninja`, **clang** (clang 18 or newer; GCC cannot compile the game C), Python 3, and the development
packages of SDL2, GLEW, libzip, libpng, tinyxml2, nlohmann-json and zlib/lzma/zstd (Debian: `libsdl2-dev libglew-dev libzip-dev
libpng-dev libtinyxml2-dev nlohmann-json3-dev`). `cmake` downloads libultraship and ImGui from GitHub on the first configure. About 2 GB
of disk. The N64 toolchain is not needed.

```sh
git clone https://github.com/colbyshores/turok2-3DS && cd turok2-3DS
python3 -m venv .venv && .venv/bin/pip install pyelftools 'clang==18.*'   # clang==N must match your libclang's major version
cp /path/to/your/rom.z64 baserom.us.z64

# 1. The game data archive from your ROM (~10 s)
.venv/bin/python tools/assets/mkarchive.py baserom.us.z64 -o out/turok2.o2r -j 4

# 2. Configure, then build the game library (the generated data needs it)
cmake -S port -B out/rel -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG"
ninja -C out/rel turok2_game t2runtime t2audio

# 3. Generate the host-layout game data from the ROM (~1 min; add --libclang /path/to/libclang-18.so.1 if it is not found)
.venv/bin/python -I tools/port/gendata.py --build out/rel --cache out/decls_rel.json -j 8

# 4. Build the executable
cmake out/rel && ninja -C out/rel turok2        # -> out/rel/app/turok2
```

Run it (`--archive` and `--rom` are optional if both files are in `~/.local/share/turok2` or next to the executable):

```sh
out/rel/app/turok2 --archive out/turok2.o2r --rom baserom.us.z64 --game --draw
```

`port/gen/` and `port/gen-arm/` come from your ROM, are in `.gitignore` and must never be committed. Run step 3 again whenever a struct
inside a global changes. More detail, options and the macOS notes (not current): [docs/port/QUICKSTART.md](docs/port/QUICKSTART.md),
[docs/port/BUILD.md](docs/port/BUILD.md). Turok 2's saves, config and logs go to the same data folder.

### Check your build

```sh
tools/port/gates.sh out/rel out/turok2.o2r baserom.us.z64
```

It builds, then in about ten seconds checks that no display list or interpreter is left, that no picture-changing switch is left,
that the data image is aligned as the N64's, runs the self-tests and compares five scenes with their golden pictures. It opens its own
Xvfb displays and never a real one. It needs `Xvfb` and `LD_LIBRARY_PATH` pointing at your libraries if clang is not a system
install. The goldens hold for Mesa's software renderer; other GL drivers can differ by a pixel without being wrong.

## Build the 3DS version

You need [devkitPro](https://devkitpro.org) with devkitARM, libctru, citro3d and the 3ds-portlibs, plus the ARM-layout game data
`port/gen-arm/`, which is made from your ROM by `tools/port/gendata.py` with the arguments listed at the top of the 3DS section in
`port/cmake/game3ds.cmake`. (Your ROM and the x86 steps above come first, since gendata reads the PC build's symbols.)

```sh
export PATH=/opt/devkitpro/devkitARM/bin:$PATH
cmake -G Ninja -S port -B build_3ds -DT2_BUILD_3DS=ON \
      -DCMAKE_TOOLCHAIN_FILE=$PWD/port/cmake/toolchains/devkitarm-3ds.cmake
ninja -C build_3ds          # -> build_3ds/turok2.3dsx (about 1.2 MB)
```

Copy to the SD card: `3ds/turok2/baserom.us.z64`, `3ds/turok2/turok2.o2r` (the archive from step 1) and `3ds/netload_stub.3dsx`;
the `.3dsx` itself is sent or launched as described in the 3DS guide. Settings are `3ds/turok2/turok2.cfg`.

The build steps for the 3DS were checked in the working checkout, not from a fresh clone. Testing in the Mandarine emulator
(`tools/t2_emu_check.sh`), the memory limits of an Old 3DS, and the order for a first run on a console are in
[docs/port/3DS.md](docs/port/3DS.md). Scripts that push to a console (`tools/hw_*.sh`) refuse to run unless the owner has created
`run-data/HARDWARE_ALLOWED`.

## Repository map

| path | what |
|---|---|
| `src/`, `include/` | the game's decompiled C (one directory per original module); builds for the host with clang |
| `port/game/t2native_render.c` | the game's side of the renderer (`T2R_*` calls) |
| `port/include/turok_gfx.h`, `port/src/tgfx_*.c`, `port/src/gl/` | the graphics layer, the OpenGL replay and the Citro3D replay |
| `port/` | everything else of the port: platform layer, audio, assets, CMake, generated data |
| `tools/port/` | gates, data generation, checks; `tools/assets/` is the ROM extractor |
| `docs/` | `STATUS.md`, `decisions.md`, `render-api-deltas.md`, `upstream-to-turok.md`, `port/` guides |
| `AGENTS.md` | rules for people and agents working here (never use the owner's display, no hardware pushes without permission) |

## Legal

The ROM and game assets are not distributed here. Provide a dump of a cartridge you own. Original game code and assets are property
of the Turok IP rights holders. The reverse-engineered work in this repository (symbol names, struct definitions, scripts, build
files) is released under [**CC0-1.0**](LICENSE).

Developed with [Claude Code](https://claude.com/claude-code) under human direction.
