# Gap audit: SoulSilver / Platinum 3DS features vs B2W2 (grok/mega-perf-2)

Base: B2W2 main 866d733ae8; SoulSilver main c420073 (`soulsilver3ds/platform`, every `P3DS_CfgInt` key); Platinum 3DS
(`platinum3ds/platform`, same lineage). Status: **have** / **partial** / **missing** / **n/a**, and **added** = in this PR.
"Rule" means the B2W2 repo rules exclude it: game logic must stay bit-identical, there are no cheats, and the
settings must-not-copy list applies (no SELECT reset, no intro skip, no shiny odds, no encounter removal).

## Performance

| SS/Plat feature (key, file) | B2W2 | Notes |
|---|---|---|
| All game + SDK C at -O2 (pspoke build) | **have** + **added** | #37/#39/#40/#41 cover src/ and the g3d/fx/gx/g2d/gfd/spl trees; this PR adds NNS fnd (heaps), NITRO std/math/mi. snd/card/os stay -O0 (they hold ARM7/PXI polling loops) |
| GPU 3D path + texture cache + async readback (g3gpu.c; gpu_direct3d) | **have** | gpu_geometry, gpu_async, pair-async stereo; `gpu_direct3d` (3D straight to screen) **missing**, needs the GPU compositor |
| GPU 2D compositor (gpucomp.c: gpu_compose, gpu_compose_b, gpu_blend, gpu_b_fades, gpu_obj_affine, gc_direct, gpu_compose_stereo) | **partial** | stage 0 census (#41) + overlay id and wide-3D count (#42); mega-perf-3 adds step (b): the tile atlas + quad builder with its pixel-compare harness (gc_atlas.c); mega-perf-4 adds the PICA pass for text BGs (`PbW2_PicaGcCompose`, pixel-exact in the emulator); mega-perf-5 puts it on screen behind `gpu_compose` = DRAW (off by default): native wide field frames with the 3D layer rendered into a texture, OBJ quads, wide margins, presented without the CPU compose or the 3D readback, pixel-exact against the CPU path in test-g3; mega-perf-6 makes the CPU's 3D-over-2D blend equal the GPU's, so translucent 3D composes too; mega-perf-7 adds no-op colour effects and master brightness (fades); mega-perf-9 adds one-first-target alpha blends; mega-perf-10 adds WIN0/WIN1/OBJ windows behind `gpu_compose_windows` (off). The bottom screen composes on the GPU beside a GPU top (`gpu_compose_bottom`, default on under DRAW; no windows or acting alpha yet). The 3D slider composes on the GPU too (`gpu_compose_stereo`, default off: two DS-resolution eyes, opaque 3D, no acting blend or stereo_2d offsets). Still **missing**: acting colour effects (alpha with BG0 as first target, BLDY>0 brightness), `gpu_b_fades`, affine OBJs, stereo with translucent 3D, blends or stereo_2d, the 256-wide (non-native) path |
| GPU present / upscale (gpuscale.c) | **have** | gpu_present lane (#33) |
| present_pace (NONBLOCK FrameBegin) | **n/a** | B2W2 presents on the CPU path into the LCD; the GPU frame is begun by the game thread only |
| fps_leanflush (C3D_FrameEnd without the whole-heap flush) | **have** | every B2W2 FrameEnd already uses GX_CMDLIST_FLUSH with explicit vertex/texture flushes |
| dcskip (dc_flush_skip) | **have** | DC_FlushRange is a no-op on the host |
| 3D worker thread (g3thr.c: g3_thread, g3_wake, g3_thr_tex*) | **missing / n/a as is** | B2W2's game thread owns citro3d; listed hazards (BOX_TEST, clip-matrix reads, VRAM sampling) |
| GX fast paths: exact l2f, lighting memo, clip cache on RESTORE, material memo, whole-packet dispatch (`gx_fast`, mega-perf-3) | **added** | output-identical, default on; proof in grok-perf-catalogue.md "Mega-perf-3" |
| GX triangle setup: strip screen-vertex cache, display-list prefetch (`gx_fast`, mega-perf-4); FIFO command-class split log | **added** | output-identical; proof in grok-perf-catalogue.md "Mega-perf-4" |
| Transform caches (g3_xfcache, g3_fastxform, g3_xf_map) | **partial** | g3_tex_cache (#35, off; Run 31: 93% hits but no fifo gain); the matrix concat specialisation (#41). xfcache (replay transformed draws) **missing**: needs per-draw identity B2W2 does not track yet. This PR adds `[PERF2] gx split est` so Run 32 names the per-vertex cost (Run 31: ~2.2 µs/vertex field, ~4.6 µs battle grounds) |
| Boot memory split log (diagnostic; no SS key) | **added** | `[3DS] memory:` heap / linear / app region at boot (Run 31's GPU present declined on 3.5 MiB less linear) |
| Off-screen batch cull (g3_batchcull, g3_fast_bounds) | **have** | per-triangle off-screen and clip classification in g3_raster.c (`trisOffscreen`) |
| Stereo share (g3_stereo_share, g3_stereo_gpu) | **have** | pair-async: both eyes in one command list, one fence |
| vram_frame_gen, bottom_vramgen | **have (equivalent)** | PbW2_VramRevision + sub-engine composite reuse |
| fps60 family (fps60, fps60_pipe, fps60_strips, fps60_hold, fps60_vram, fps60_area) | **n/a** | melonDS-renderer specific (interpolated 60 fps); B2W2 runs the game at its own rate |
| fps_tweaks 2-7 (bottom skip, GPU fades, overlap, two-core pixel passes) | **partial** | sub-engine reuse covers "bottom skip"; GPU fades need the compositor; two-core passes: compose already on core 2, sub engine concurrent |
| Zone/boot prefetch, readahead, persistent handle (romcache3ds.c) | **have** | zone_prefetch, boot_prefetch (off by default, awaiting hardware), fs readahead |
| Log ring + worker flush (logring.c; log_max_kb) | **have** | RAM ring + io-worker drip; quiet/verbose; no size cap key (ring is fixed 1 MB) |
| heapwait3ds.c | **n/a** | host-backed heap, no heap-wait stall |
| speedcheck | **have** | |

## Display / runtime

| SS/Plat feature | B2W2 | Notes |
|---|---|---|
| sharp_text, sharp_game_text, ui_gamefont | **have** | sharp_text (native glyph stamp) |
| Wide view (wide_layouts, wide_fill, wide_battle, wide_menus, wide_menu_screens, wide_pc, wide_boxes, wide_pokedex, wide_weather) | **partial** | wide_field (3D) + wide_layout.c tables for some scenes; per-screen wide tables for PC/boxes/pokedex/menus **missing** (Gen 5 screens need their own tables); mega-perf-3 adds the `[WIDE] survey` edge-uniformity log that establishes which screens can take a FILL table |
| Stereo (stereo_2d, stereo_strength, stereo_fake, stereo_edgefix, sprite_depth) | **partial** | stereo_parallax + stereo_2d modes; strength/edge-fix/sprite-depth keys **missing** |
| Scale modes (lcd fit, top fit, sharp scaling, tiled scaler) | **have** | |
| FPS counter | **have** | |
| Low battery warning (battery_warn) | **added** | SYSTEM tab, default off |
| HOME / sleep / exit sync (main3ds.c syncOnApt) | **added** | APT hook flushes the log ring; saves were already synced per write |
| title_clean_sides, splash_ms, credits_splash | **n/a** | SS title-screen specifics |
| display_capture | **have** | capture_main in ds2d_compose.c |
| cam_zoom, map_zoom | **missing** | changes the game camera = game-visible; owner decision |
| tod_tint, ambient_weather, seasonal_trees, dw_* (Distortion World) | **n/a** | Gen 4 specific or game-visual changes |

## Audio (Ghost owns the SE-rate lane; nothing here touches it)

| SS/Plat feature | B2W2 | Notes |
|---|---|---|
| DSP-clock audio, LLE | **have** | |
| Bit-exact SPU timer/volume (0222) | **partial** | +2.09 cents documented; audio_ds_clock toggle |
| audio_stallfade, steady_music | **partial** | sequencer rephases after a stall (audio.c); no fade-in |
| audio_limiter, audio_gain, audio_ceiling, audio_even, audio_even_level | **missing** | mixer post-processing; belongs to the audio lane, not ported here |
| DSP watchdog across HOME/sleep (P3DS_AudioAptPaused) | **missing** | needs audio-lane review; the new APT hook is the place to add it |
| menu_audio, lid_sound | **missing** | lid_sound plays game SEs on lid close/open (game-visible); owner decision |

## Input / QoL

| SS/Plat feature | B2W2 | Notes |
|---|---|---|
| Circle pad as D-pad (cpad_dpad) | **have** | input.c |
| ZL/ZR and C-stick button modes | **added** | PLAY tab `zlzr_mode` (L/R or B/Y) and `cstick_mode` (D-pad), default off; renames of held buttons only |
| ZL run toggle, auto_run | **missing** | these hold buttons for the player; need the overworld/menu state exposed to input.c |
| Settings menu, touch settings, export save, save backups | **have** | |
| Followers (follower, follower_talk, follower_slot) | **have / partial** | stage 1 + talk overlay; slot choice **missing** |
| fast_text, reusable_tms, repel_prompt, summary_ivs, type_hint, catch_overlay, pm_shortcuts, contest_helper, event_any_mon, breed_tab | **n/a (rule)** | game-logic or game-UI changes; several are native in Gen 5 already (reusable TMs, repel prompt) |
| Shiny suite, shiny_rate, hunt counters, cheats, select_reset, soft_reset, reset_skip_intro | **n/a (rule)** | must-not-copy list |
| achievements, celebrations, ribbon_check, tracker, pokewalker, slot2, gts_picker, pg_* (Pokégear), mobile_pc, panel_*, bottom_menu | **n/a** | SS/Plat-specific hooks into Gen 4 game code |
| Wireless / union_guard / gts_server | **partial** | wifi stage 0/1 docs; out of scope here |

## GPU 2D compositor: why stage 1 is not in this PR, and the plan

SoulSilver's stage 1 composes on the GPU **and reads the result back** for its CPU present. Ported literally into
B2W2 it would save the CPU compose (which runs on core 2, in parallel with the game thread) but not the game
thread's 3D readback, which is what limits the field rate. The win needs the 3D layer to stay on the GPU:

1. The compose has to be drawn by the thread that owns citro3d (the game thread), inside its frame, sampling the 3D
   render target directly. The 2D inputs (registers, OAM, VRAM tiles) are snapshotted at publish instead of at present.
   That changes *when* the 2D state is sampled, so it needs a hardware A/B for visual parity.
2. Its output must go to the screen without the CPU sharp scaler, i.e. through the gpu_present lane (#33), which
   already draws inside the game thread's frame.
3. The census says stage 1's subset must include wide 3D (the field runs wide) and master-brightness fades.

Run 31 (hardware, #41 build, census switched on mid-run) answers (a) in part:

| Scene | stage-1 subset | main vetoes |
|-------|----------------|-------------|
| Field, zone 445, first three windows | 240/240, 3D on BG0 240/240 | none |
| Field, zone 444 / 445 later | 0-215/240 | effect (blending) up to 240, window/obj-window up to 84, bright up to 58 |
| Battle, main engine | 0/240 | effect=240 every window |
| Battle, sub engine | 0-16/240 | bgmode (240) |

So a stage 1 without alpha blending (BLDCNT effects) covers clean field stretches only; battle needs blending from
the start. The `wide` count is new in this PR and was not in the #41 build.

Order: (a) a hardware log with `gpu_compose` on in field and battle (overlay id, wide count, vetoes); (b) the tile
atlas + quad builder (CPU, present side) with a pixel-compare harness against `ds2d_compose.c` in the emulator;
(c) the game-thread draw into the gpu_present target for eligible non-wide frames, behind `gpu_compose` level 2;
(d) wide sides and fades. Each step is its own toggle level, off by default.
