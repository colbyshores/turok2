# Fixes that ../turok may want

For the owner of ../turok, which this project does not change. Each line was found in Turok 2 and checked against
../turok `2588b7f7` **by reading its code only**; nothing here was built or run there. File names are the same in both.

## Worth taking

| # | problem | in ../turok | our fix |
|---|---|---|---|
| 1 | The 3DS CPU cache is not written back before the GPU reads a new texture or the streamed vertices, so a console can show stale pixels. No emulator shows it. | no flush after the texture upload in `port/src/tgfx_c3d.c`; found by search, the only flushes are for kept meshes and the white texture | decisions.md, todo-24: `C3D_TexFlush`, and a flush of the streamed vertices |
| 2 | A light with direction zero becomes NaN in the lighting maths. | `turok_normalize3`, `port/src/tgfx_common.c:850`, says "NO zero guard" | D-31-2; a guard, no captured frame changed |
| 3 | The PC draws dynamic geometry without back-face culling even when the material asks for it. | `port/src/gl/07_draw_mesh.inc`: only the mesh path reads `TGFX_MF_CULL_BACK` | D-31-3. Shows only if a skinned or dynamic draw sets the flag |
| 4 | The 3DS cuts off dynamic geometry between the camera and the near plane; the PC draws it (depth clamp). Effects around the camera vanish. | no such handling in `port/src/tgfx_c3d.c` | commit "3DS draws dynamic geometry between the eye and the near plane" |
| 5 | 2-D draws on the 3DS lose single pixel columns where an edge falls exactly on a pixel centre. | same projection code | commit "3DS 2-D draws break pixel-centre ties like GL" |
| 6 | The 3DS samples every texture at full size, so slanted and far textures shimmer. | header comment of `port/src/tgfx_c3d.c`: "every texture is one level" | commit "3DS builds mip chains ..."; costs a third more memory for those textures |

## Only if ../turok meets the same situation

- **Meshes cut at the near plane** (`tgfx_clip_near_tri`): this port must not do it (D-33-1). ../turok copied the cut from its own interpreter,
  so it may be right there; its microcode decides.
- **Depth writes forced on after a depth clear** (`port/src/tgfx_c3d.c`): right for a game that clears in mid-frame, wrong for one that
  clears at the start.
- **Back-face culling of 3DS meshes:** ../turok measured it as making no difference to its pictures. It mattered here for decals.
- **`GCC` reorders the variables of a file.** If a game reads a variable through its neighbour, its data files need
  `-fno-toplevel-reorder` on the 3DS (D-26-2).
- **x86-64 compilers assume 16-byte alignment** for global arrays of 16 bytes or more. If data keeps N64 addresses, run
  `tools/port/check_align.py` (D-30-5).
- **The emulator hides memory limits.** `-DT2_EMU_OLD3DS=ON` (`port/src/t2_heapsplit_3ds.c`) gives a build an Old 3DS's memory in Mandarine.
