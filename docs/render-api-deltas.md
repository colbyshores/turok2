# Render API: where this port differs from ../turok

For anyone who moves renderer code between the two repositories. The API is `port/include/turok_gfx.h`; the copy came from
../turok at `2588b7f7`. It had 101 functions, it has 116 now. Everything not listed here has the same signature and meaning.

## Changed signatures

| function | difference | reason |
|---|---|---|
| `tgfx_draw_mesh_mvp`, `tgfx_draw_dyn_mvp` | two more arguments: the draw's own viewport and scissor | Turok 2 draws several views in a frame (split screen, map, cinema). One set of values per frame put every view in the last one's rectangle (decisions.md, todo-16). |
| `tgfx_clear_depth_apply` | takes a rectangle | Turok 2 clears the depth of a part of the screen in mid-frame, before the weapon and before models in menus (todo-12). |

`tgfx_native_mesh_selected` is gone: it served a switch that drew only chosen meshes (todo-31).

## Added functions

| function | reason |
|---|---|
| `tgfx_get_viewport`, `tgfx_get_scissor` | the draw records the values it was staged with |
| `tgfx_depth_clear_full_target` | tells a full clear from a partial one, for both backends |
| `tgfx_mesh_create_f`, `tgfx_mesh_update_verts_f`, `tgfx_mesh_format` | kept meshes with float vertices that change every frame (skinned models). PC only, tested, not used by the game: for the performance pass |
| `tgfx_native_stage_enable`, `tgfx_native_staging` | nothing is staged for a frame that is not shown; skipped frames piled up 65,534 draws |
| `turok_native_walk_render_id`, `tgfx_drawstate_last_renderid`, `tgfx_drawstate_frame_cycle_raw` | Turok 2 names its render modes by number; the render-mode table is indexed by it (todo-11) |
| `tgfx_clip_eye_tri` | the cut at the eye plane, below |
| `tgfx_lightzero_selftest`, `tgfx_clipcensus_*` | self-test and measurement, no effect on the picture |

## Added states

| state | reason |
|---|---|
| combine recipes `TGFX_CC_T2_35` to `_41` | seven combiner settings that Turok 1 does not have. The first 35 are the same in both games, bit for bit |
| render modes `TGFX_RM_T2_27` to `_30` | four render modes that Turok 1 does not have |

`TGFX_CC_MODULATERGBA` is not used here.

## Same function, different behaviour

| what | here | ../turok | reason |
|---|---|---|---|
| geometry nearer than the near plane | drawn at the nearest depth, cut only at the eye (`TGFX_EYE_W`) | cut away at the near plane | the N64 microcode does not clip there; a wall the player stood against vanished (D-33-1) |
| zero light direction | gives zero | gives NaN | D-31-2 |
| fog and vertex light on the PC | cut to whole bytes, always | behind uniforms that stay off | measured closer to the N64 interpreter, D-31-1 |
| back faces of dynamic draws | culled when the material says so, PC and 3DS | never culled | skinned models showed stray triangles, D-31-3 |
| back faces of meshes on the 3DS | culled as on the PC | never culled | decals showed the wrong side, D-26-1 |
| cut-out threshold on the 3DS | 0.19, survivors opaque, as on the PC | 0xC0 | thin leaves disappeared. ../turok chose 0xC0 for a blue rim **seen on a console**; look at this first on hardware |
| depth writes after a depth clear on the 3DS | the draw's own state | forced on | Turok 2 clears at the start of the frame, so the rule hit every draw, D-26-1 |
| textures on the 3DS | mip chains where the PC uses them | one level | far and slanted textures shimmered, D-26-1 |
| 3DS heap split | 26 to 32 MB main heap | 10 to 16 MB | the games keep their heaps in different places, D-26-3 |
