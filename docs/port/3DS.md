# The 3DS build: make it, test it in the emulator, run it on a console

For whoever builds or tests the 3DS version, person or agent. The PC build is in [QUICKSTART.md](QUICKSTART.md).

**State (2026-12-22): emulator only.** The game boots in Mandarine, plays the intro, starts a new game and matches the PC
picture, also in split screen with two and four players. It has not run on a console yet. Not tested at all: sound, live
controls, stereo 3-D.

## 1. Build

You need devkitPro (devkitARM, libctru, 3ds-portlibs) and the generated data for ARM in `port/gen-arm` (its command line is
at the top of `port/cmake/game3ds.cmake`; generate it again whenever a struct inside a global changes).

```sh
export PATH=/opt/devkitpro/devkitARM/bin:$PATH
cmake -G Ninja -S port -B build_3ds -DT2_BUILD_3DS=ON \
      -DCMAKE_TOOLCHAIN_FILE=$PWD/port/cmake/toolchains/devkitarm-3ds.cmake
ninja -C build_3ds            # build_3ds/turok2.3dsx
```

| option | use | never in a release |
|---|---|---|
| `-DT2_EMU_OLD3DS=ON` | the emulator gives the game only an Old 3DS's memory (section 2) | yes |
| `-DT2_HW_AUTOQUIT=90` | the game ends after 90 s and starts the netload stub again; `hw_cycle.sh` sets it | yes |

## 2. Test in the emulator

```sh
T2_ARCHIVE=/path/to/turok2.o2r tools/t2_emu_check.sh --dsx build_3ds/turok2.3dsx --data /tmp/emu-1 --secs 80 --stall 30 \
    --cfg "skip_pak 1" --cfg "pak 1" --cfg "capture_only 1" --capture-frame 1201 --capture-out /tmp/f.ppm
```

The last line is the verdict: `BOOT_OK`, `CRASH`, `HANG`, `NO_LOG` or `CAPTURE_FAIL`. The script opens its own X display, keeps its
own emulator settings under `--data` and touches no process but its own. Parallel runs need different `--data` directories.
The guest's logs are in `<data>/mandarine-emu/sdmc/3ds/turok2/`: `boot.log` and `stderr.log` (a stop reports its reason there).

- **A new game:** add `--cfg "input START@4400 A@4500 A@4700 A@4800"` and capture frame 5401 or 6001 (about two minutes).
- **Straight into a level:** `--cfg "env T2_START_WARP=7602@1400"`, the same variable as on the PC (`port/game/t2debug.c`), as is
  `T2_TELEPORT=2300:x,y,z,rotY`.
- **Always test memory with `-DT2_EMU_OLD3DS=ON`.** Mandarine gives homebrew a 96 MB region, also with `--old3ds`. An Old 3DS has
  64 MB. The build that looked fine in the emulator stopped at boot with "out of memory" once it got the real size.
- **Compare with the PC** at the same size and without sound, which draws from the game's random numbers:
  `T2_WINDOW_SIZE=400x240 T2_LEGACY_NOSOUND=1`, and `--cfg "env T2_LEGACY_NOSOUND=1"` on the 3DS. The 3DS capture is
  the raw screen: rotate it 90 degrees.

**Split screen.** A script names a controller with `2:`, `3:` or `4:`, and a controller it names is connected. The same script works on
the PC (`--input`) and here (`--cfg "input ..."`, up to 250 characters per line, repeatable).

| match | script |
|---|---|
| start blood lust | `START@4400 DD@4470 A@4500 A@4600 A@4800` (frag tag: add `DD@4560`; team blood: `DD@4540 DD@4570 A@4620` for `A@4600`) |
| player 1 joins | `A@5000 A@5100 A@5200` |
| player 2, 3, 4 | `2:START@5000 2:A@5120 2:A@5220 2:A@5320`, `3:START@5050 3:A@5150 3:A@5250 3:A@5350`, `4:START@5080 4:A@5180 4:A@5280 4:A@5380` |

Everybody plays from about frame 5450. `T2_GIVE_WEAPONS=1` gives all of them every weapon.

Settings go in `sdmc:/3ds/turok2/turok2.cfg`, one `key value` per line; the list is `port/src/t2_config_3ds.c`.

## 3. Memory

| | Old 3DS, computed | used, measured in Mandarine |
|---|---|---|
| free after the 4.3 MB program | 62.7 MB (59.8 MiB) | |
| kept back for the system | 7.5 MiB | |
| main heap (game, archive index, stacks) | 26 MiB | 19.0 MiB, intro with every frame drawn |
| linear heap (GPU) | 26.4 MiB | 6 MiB |

The split is `port/include/t2_heap_split_model.h`. The boot log prints it as `[heap]`, and the use every 300 frames as
`[heap-probe]`. On a console, look at `largest` first: a main heap in pieces fails before it is full.

## 4. On a console

**The owner decides when.** `tools/hw_guard.sh` stops every `hw_*` script unless the owner has created
`run-data/HARDWARE_ALLOWED` in the main checkout. Nobody else creates that file, goes around the guard, or calls `3dslink` or
`atmctl` by hand. Only the Old 3DS at 192.168.4.167 may be contacted.

Once, on the SD card: `3ds/turok2/baserom.us.z64` and `3ds/turok2/turok2.o2r` (your own ROM and the archive made from it), and
`3ds/netload_stub.3dsx`.

| script | what it does |
|---|---|
| `tools/hw_cycle.sh` | builds with a self-quit, sends it, waits for the end marker, fetches the log; `SOAK_OK` or `SOAK_FAIL` |
| `tools/hw_cycle.sh --soak 10` | the same ten times |
| `tools/hw_play.sh build_3ds/turok2.3dsx` | sends a normal build and leaves it running to play |
| `tools/hw_shot.sh` | fetches a screenshot |
| `tools/hw_atm.sh status` | read-only questions to the console |

**First run, in this order:**
1. `hw_cycle.sh`: does it boot? In the log, `[heap] avail` should be close to 62,750,720.
2. `hw_shot.sh` during the intro: the leaves in the jungle. The cut-out threshold is the PC's (0.19); ../turok needed 0xC0
   on a console because of a blue rim that no emulator shows.
3. `hw_play.sh`: controls, a new game, text (it is shifted by 1/128 pixel to match the PC), then the frame rate.
4. `hw_cycle.sh --soak 10`, and compare `[heap-probe]` between the first and the last run.
