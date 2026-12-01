# Grok perf catalogue: SoulSilver items not yet in B2W2 (base: Build 47, 5bc4314ce6)

Short and limited to what is **not** already ported. Build 47 already has adaptive run readahead, the battle pseudo-zone, the resident skip and the persistent worker handle (Ghost), so they are left out here. Statuses: **have** / **partial** / **missing** / **n/a**.

| SoulSilver item (file) | B2W2 status | Evidence / where it stands |
|---|---|---|
| Boot prefetch from `lastzone.bin` (romcache3ds.c) | **missing** | No last-zone record or boot-time zone warm-up in `n3ds/nitro/fs_host.c`. Build 47 prefetches on zone change only, and `zone_prefetch` defaults off. This is a candidate once `zone_prefetch` proves itself on hardware. |
| Worker-side log flushing (logring.c) | **partial → PR #25** | Build 47 flushes on the present loop while holding the intake lock. `grok/log-flush-offthread` moves the flush to the io worker. |
| GPU 2D compositor (gpucomp.c: tile atlas, engine-A subset) | **missing** | B2W2 composes on the CPU (`ds2d_compose.c`). Too risky to write blind: it needs hardware iteration (see GPU present below). |
| GPU present/upscale (gpuscale.c) | **rejected, the rejection stands** | See the numbers below. Instead, the CPU scaler is made cache-friendly: PR #26 (`grok/present-tiled-scaler`). |
| Second raw worker on core 3 (g3thr.c) | **missing, n/a as is** | In B2W2 core 3 *is* the game thread, which owns citro3d. SS's split assumes the render runs on another core. |
| 0222: bit-exact SPU volume/timer stepping and steady-speed dead band | **partial** | Volume law and sustain table were done in audio rounds 2–3. The timer clock is not bit-exact: +2.09 cents (see Sound). There is no dead band, because B2W2 advances the sequencer on wall clock, which is exact on average. |
| 0215: sample-exact snapshots | **n/a** | B2W2 has no snapshot/rewind feature. |
| Data-cache flush skip (dcskip.c) | **have (ahead)** | `DC_FlushRange` is already a no-op on the host. |
| Heap wait (heapwait3ds.c) | **n/a / partial** | The B2W2 heap is host-backed, and no heap-wait stall shows in `[SPIKE]` attribution. |
| 0277: OAM priority bucketing | **have** | `ds2d_compose.c` already buckets by priority. |
| 0278: texture-cache tag pre-filter | **have** | Already present in the texture cache. |
| SD coalesced reads | **have** | SS's own log shows about 6.7 MB/s even with coalescing, so the B2W2 fill times are in the same class. |

## Streaming double-check of Build 47 → PR #27 (`grok/fs47-fixes`)

Two clear bugs were found and fixed:

1. A deferred readahead want caused a doubling burst of up to 512 KiB at the head of the next random read.
2. `block_peek` ran under `s_pfLock` on the lowest-priority worker, which caused priority inversion against the game thread's fill path.

Budget notes (not changed):
- The persistent `s_pfFp` is one more standing FS handle. It is the first suspect if Continue wedges.
- `s_raBuf` is 512 KiB of Pool C, and one run read can take about 85 ms.
- The battle zone shares `s_pfBudget`.

## GPU present: numbers for the mutex / C3D-ownership argument

- **What a GPU present would remove:** leftdraw + rightdraw, about 11–12 ms per stereo present. It would cost about 0.5 ms of GPU time.
- **What it would cost under a mutex:** the game thread holds C3D for render, 13–15 ms of a 33–35 ms frame, which is about 40% duty. A core-0 present that arrives at a random time therefore waits about 0.4 × 7 ≈ **2.8 ms on average**, but up to **about 15 ms** in the worst case. The present loop is vblank-quantized, so it is the tail that drops displayed frames, not the mean. One 15 ms wait pushes the present past a vblank edge.
- **Verdict:** the rejection stands on tail latency, not on the mean.
- **The design that would work:** ownership transfer. The game thread draws the present quad *inside its own C3D frame*, with one frame of latency, the same as `gpu_async` already accepts. Core 0 would then only flip.
  - This removes the CPU upscales (about 11–12 ms stereo) and needs no mutex.
  - It changes who calls `gfxSwapBuffers` and how the 3D slider and stereo path present.
  - It needs a guarded render target for teardown, plus hardware iteration. It belongs on its own branch, behind a Settings toggle that is off by default.
- **Until then:** PR #26 removes the conflict-miss pattern in the sharp CPU scaler. Source rows are 640 B apart and map to 32 L1 sets, so every read in the per-column loop missed. Output is bit-identical. Watch `[PRES2]` leftdraw/rightdraw against Run 27's 5.3–6.1 ms.

## P3: battle render/update

- **Render (13–15 ms):** the remaining time is GX submission plus the two eye renders on the game thread. Pair-async already removed the readback fences.
- **Update (12–18 ms):** the spikes are pure CPU (animation build and decompression) with no fills, so they are a game-code floor.
- **SoulSilver:** SS has no equivalent of the B2W2 battle animation path, and no SS item found here would cheapen it.
- **Verdict:** no safe, blind-measurable win was identified. Next step: per-phase `[PERF2]` timing inside the battle update (anim build vs logic) on hardware before choosing a target.
- **Library optimisation (PR #36, default on since `grok/opt-libs-default`):** all game and library C used to compile at -O0. `scripts/n3ds_game_objects.py` now compiles `lib/nnsys/src/g3d`, `lib/nitro/src/fx` and `lib/nitro/src/gx` at `-O2 -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks` by default (about 94 KB less code). Opt out with `PBW2_GAME_OPT_LIBS=none` (or an empty value); the boot log line `[3DS] optimised library trees:` says which build you have. **Awaiting a hardware battle A/B** against the previous normal build: compare `[PERF] battle drawstage split` and `[PERF] battle draw stage` lines, and watch for any drawing or behaviour difference.

- **Battle software fallback after an attack (Run 28 + Run 29, `grok/battle-fallback-fix`):** after the first move animation every frame fell to the CPU rasterizer (fallback `0x20`, LCD 3–7 fps) for the rest of the session. The scene's geometry was unchanged (same tris/materials as before), and both runs showed the texture cache at 15.2–15.4 of 16 MiB just before. A `C3D_TexInit` (linear heap) failure with the cache still under its byte budget evicted nothing, so every later frame failed the same way. Fix: keep 1 MiB of linear headroom and, on a failed `C3D_TexInit`, evict LRU unreferenced textures and retry. New always-on lines `[GPU] gpu frame refused: <reason> (first time; ...)` and `[GPU] gpu frame refusals: N in M ms (<reason>=<count> ...)` name the reason if any refusal remains. `readback split` now also shows the cache-invalidate share.

## Field perf vs SoulSilver/Platinum (grok/field-perf, after Run 29)

Run 29 field (GPU path, fallback 0x00, same as Run 28): the main loop needs 60 Hz (field logic is 60, its 3D 30), but each loop costs update 9–12 ms + render 5–8.6 ms, so it runs at 30–50 Hz: the game at ~55–80% speed, 3D 15–25 fps. Render is dominated by the readback resolve (invalidate+convert 6.4–9.1 ms per GPU frame, game thread); update is game CPU, nearly all -O0, plus the GX FIFO decode (`[PERF2] gx per frame` now splits that out).

| SoulSilver / Platinum item | B2W2 | Field relevance |
|---|---|---|
| Streaming, readahead, boot/zone prefetch, persistent handle | **have** (Ghost, Build 47, PRs #25–27) | done |
| Worker log flush, dcskip, OAM buckets, tex-cache tag filter | **have** | done |
| GPU 3D path + texture cache + async readback | **have** (gpu_geometry, gpu_async) | done |
| GPU present / screen hand-off (gpuscale.c) | **have** as the gpu_present lane (#33) | done |
| 3D state cache (60 fps push) | **partial**: `g3_tex_cache` (#35, SYSTEM tab, default off) | medium: turn on and compare |
| All game + SDK code at -O2 (pspoke builds everything -O2; SS fixed decomp UB it exposed, e.g. pspoke patch 0196) | **partial**: SDK trees g3d/fx/gx (#37) + g2d/gfd/spl (#39) at -O2; `src/gfl`, `src/field`, `src/system` -O2 by default (#40; opt out `PBW2_GAME_OPT_SRC=none`) | **high** (update= is game CPU). Awaiting hardware playtest |
| GPU 2D compositor (gpucomp.c) | **missing** | **high**: would remove the CPU compose (field 12–17 ms on core 2) *and* the 3D readback (6.4–9.1 ms on the game thread). Large; needs hardware iteration, own branch, toggle off by default |
| 3D work on worker cores (g3thr.c) | **missing** (B2W2 core layout differs; GX decode on the game thread) | medium-high; bit-identity hazards listed in the battle notes |
| fps60 interpolation, hidden-rows skip, GPU right eye | **n/a** as is (melonDS-renderer specific) | — |
| vram_frame_gen, heapwait | **n/a** (SS-specific bug / no B2W2 stall) | — |

### Game code at -O2, default on (#40, awaiting hardware playtest)

- Build variable `PBW2_GAME_OPT_SRC` (default `field`; `none` opts out): `field` = `src/gfl,src/field,src/system`, `all` = `src`, or a comma list. Same safety flags as the SDK trees (`-fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks`, the equivalents of what SoulSilver's pspoke needed for its decomp under -O2).
- Audit at -O2 with GCC 16.1 (`-Wuninitialized -Wmaybe-uninitialized -Wreturn-type`): all 591 files in the three trees compile. 1 `-Wreturn-type` (`CreateGameEntryPointEvent`: only an invalid entry point falls off the end). 126 `-Wmaybe-uninitialized`; the ones checked are guarded locals or original-game bugs the decomp already marks under `BUGFIX` (e.g. `SpawnZoneNPCByUID` returns an unset actor when no NPC matches). Those read a stale value at either level, but a *different* stale value at -O2, which is why the playtest compares against a `PBW2_GAME_OPT_SRC=none` build when something looks wrong (hazard fixes: grok/o2-hazards). No call-free busy-wait loops exist in these trees, so nothing waiting on an IRQ-written flag can be hoisted.
- Size: `.3dsx` 9,970,208 -> 8,873,596 bytes with `field`.
- Emulator smoke (Azahar, same keys): title and professor intro render the same at both settings; the only pixel differences are animation phase (title shimmer, text-arrow blink), as between two identical builds.
- Hardware A/B: build main (default -O2) and main with `PBW2_GAME_OPT_SRC=none`, walk the same field route, compare `[PERF2] main-loop update=` and `[PERF] LCD`; also check scripted events, NPC spawns, map changes, a battle and a save.

### grok/mega-perf (one PR, stacked)

1. **All of `src/` at -O2 by default** (`PBW2_GAME_OPT_SRC` default `all`; `field` = #40's set, `none` = -O0). Audit of all 1,218 `src/` files at -O2: all compile; every `-Wreturn-type` fixed (6 functions get a `PBW2_N3DS` return); the `-Waggressive-loop-optimizations` loops (original one-past-the-end loops in battle/pokedex/musical/wifi code) are neutralised by adding `-fno-aggressive-loop-optimizations` to the -O2 flags. `.3dsx` 8,873,580 -> 6,411,664 bytes.
2. **-O2 hazard fixes:** decomp-marked uninitialized reads take their `BUGFIX` value under `PBW2_N3DS`: `SpawnZoneNPCByUID` (actor NULL when no NPC matches), `fieldmap_chunk_rd` propCount (0 when the chunk has no props), script actor "self" lookup, walk-route destination Y, the trigger direction compare, the ripple height, the comm-battle-demo ball start delay. At -O0 or -O2 these read whatever was on the stack or in a register; the BUGFIX value is the deterministic one. No save-format change.
3. **Affine matrix concat** in the GX intercept (`concat_affine`): every MULT command except 4x4, and the vector-matrix update, use a 36-multiply concat instead of the general 64-multiply one. Output-identical (proof in the comment; 20M random matrices bit-equal on the host).
4. **GPU 2D compositor, stage 0** (`gpu_compose`, SYSTEM tab, default off): eligibility census against SoulSilver/Platinum gpucomp.c's stage-1 subset. Emulator intro sample: main engine 0-163/240 frames eligible (vetoes: master brightness during fades, BG modes with ext palettes in the intro, capture/effects in the 3D intro), sub engine 90/240 (brightness). The field and battle counts from a hardware log decide what stage 1 must cover.

**GPU compositor plan (next rounds):** stage 1 = SoulSilver's tile atlas (content-validated 8x8 tile cache, 512x1024 RGBA8, Morton order) + quads in DS priority order onto a 256x192 target with the 3D layer *taken directly from the PICA render target* (no readback), main engine only, for census-eligible frames; CPU compose remains for everything else. Stage 2 = brightness/alpha blends via the TEV (SoulSilver gpu_blend), which the census says covers fades. Stage 3 = wide margins/native text. Each stage behind `gpu_compose` levels, off by default.

### Readback conversion off the game thread: not this round

The resolve's fence is `C3D_FrameBegin` on the game thread, and citro3d is single-threaded; a worker would need its own wait on the transfer, and the converted frame is published (memcpy to `s_display` under the display lock) immediately after the resolve in `publish_swap`. Overlapping the convert with the next frame's work therefore means publishing after `render_with_pica` of the next frame, i.e. reordering the publish. Not clearly safe in one round; it belongs with the GPU 2D compositor, which removes the readback outright.

### Cheaper 3D command decoder: no clear hot spot yet

The FIFO decoder (`PbW2_G3FifoWord`) is a table lookup per word; the per-command cost is in `g3_command_impl` (matrix concat via fx, now -O2) and the raster's vertex path. A specialised 4x3/3x3/scale/translate concat would be output-identical but its size is unmeasured. Wait for `[PERF2] gx per frame` from a field hardware log; if `fifo us` is several ms, that is the next pure-speed change.

## Run 31 (hardware, #41 build: all of src/ at -O2) vs Run 29

**-O2 breakage check:** none found. No assert, `Log_Error` or fault line; run summary `errors=0`; every boot in the health file since the -O2 builds is clean; field, map changes (445/444), a full battle and the return to the field all ran. The exit hit `game side did NOT park in 2 s ... (render (C3D frame fence))`, the GPU-fence starvation path the exit code has handled since Run 25 (teardown skipped, OS reclaims); it is not new with -O2.

| Measure | Run 29 (lib -O2 only) | Run 31 (src -O2) |
|---|---|---|
| Field main-loop `update=` | 9.1–12.9 ms | 8.6–12.0 ms (same route: 8.6–9.1 ms in the steady windows) |
| Field `render=` (readback resolve) | 5.0–8.6 ms | 5.0–7.5 ms; `frame and readback avg` 7.4–9.4 ms |
| Field `[PERF2] gx per frame` fifo | n/a (added in #39) | 6.7–10.8 ms for 2,900–4,200 vertices, 1,500–2,200 triangles in |
| Field LCD / GX swaps | 15–25 fps | 15–25 fps; GX swaps 17–27 fps |
| Battle phases total | 8.7–11.5 ms | 9.7–11.9 ms |
| Battle drawstage (two grounds) | 6.3–6.8 ms (3.0–3.4 ms per ground) | 6.6–7.5 ms (3.2–3.9 ms per ground) |
| Battle stage gx-fifo, 1,411 vtx / 685 tris | 5.95–6.42 ms | 6.29–7.10 ms |
| Battle LCD | 30 fps | 28–30 fps |
| GPU refusals / CPU fallbacks | none | none (`fallback 0x00`, every swap GPU) |
| Audio | clean | clean: 47 sequences with 0 dropped notes, 2 with 1–2, no stream or DSP errors |

What it says:

1. -O2 of the game code bought ~0.5–1 ms of `update=`. The field's update is not game logic: **the GX command execution (`fifo us`) is ~7 of its ~9 ms**, about 2.2 µs per vertex in the field and ~4.6 µs per vertex in the battle grounds (lit, bone-matrix heavy). That code (n3ds/nitro, always -O2) did not change, which is why the battle numbers did not move.
2. `g3_tex_cache` was switched on mid-run (line 616): 93% hits, but the per-vertex fifo cost stayed at 2.2–2.4 µs. The texture-state rebuild is not the hot spot on hardware.
3. **GPU present never ran:** PICA init saw `linear free 18827 KiB` (Run 29: 22412 KiB) and the lane declined (needs 20499 KiB). Same settings; the .3dsx is 3.45 MiB *smaller*. This PR logs the heap split at boot (`[3DS] memory:`) so Run 32 can tell a launcher/memory-mode difference from a build one.
4. GPU compositor census (switched on mid-run): see grok-gap-audit.md. Clean field windows are 240/240 eligible; battle and most later field windows are vetoed by blending (`effect`).

**This PR's instrument for the next step:** `[PERF2] gx split est us/frame: vtx= lit= mtx= tri= (tex+material=)` (field) and `battle draw <phase> gx split est` (battle): one call in 64 of each kind is timed with the tick-read cost subtracted (`bias=` ticks); verbose log mode only, so normal play pays one counter increment per call. The emulator cannot rank these (its tick counts follow JIT blocks, not ARM11 cycles); Run 32 picks the target. Candidates already ruled out: the s64-to-float conversion trick (3DS threads start with FPSCR 0x03C00000, round toward zero, as Citra/Azahar mirror; a VFP double-to-float step would then round differently from libgcc's round-to-nearest `__aeabi_l2f`).

## Linear memory: why GPU present declined in Run 31 (grok/linear-budget)

**Cause (from the logs, not a guess):** the gap is the wave player's per-voice PCM buffers, not the build.
- Every wave voice slot (16 DS-mapped + 7 overflow) took a fixed 512 KiB (+3 bytes) linear buffer on its first note and kept it until exit (`wave_out.c`, `linearAlloc(WAVE_PCM_CAPACITY + 3)`). That is up to 11.5 MiB, allocated whenever the music first reaches a slot.
- Both runs boot the same way, but before the 3D path came up (PICA init), Run 29's title seq 1004 played 15 notes (137 ticks) and Run 31's played 398 notes (1,239 ticks): the player sat on the title screen. The extra notes reached more voice slots.
- 3,585 KiB = 7 x 512.1 KiB (linearAlloc's 128-byte granule on 524,291 bytes): seven more slots. The .3dsx got 3.45 MiB *smaller* between the builds, and no other linear allocation runs before PICA init (gfx framebuffers, the 24 KiB stream buffer, C3D's command buffer: all fixed).
- So whether present fits was down to how long the title screen was left running, and the buffers kept growing during play, squeezing the texture cache.
- Second problem found on the way: those lazy allocations ran on the audio thread while the game thread allocates textures from the same heap, and libctru's linear allocator has no lock (`linear.o` references no lock symbols).

**Fix:** one 2 MiB wave arena reserved at audio start (main thread, before the game thread exists). Each slot holds a block sized to its current wave (128-byte granular) and reuses it while the next wave fits. When the arena is full, the blocks of slots the DSP has finished reading are reclaimed. Only if that still fails does a slot fall back to its own 512 KiB linearAlloc (the old behaviour, logged as `[AUDIO] wave arena: full`). PCM bytes, loop layout, rates and NDSP calls are unchanged.

**Budget:**
- Wave sizes, from the ROM's SDAT: 8,714 waves; median 33 KiB decoded, 99% <= 67 KiB, 8,709 <= 256 KiB, largest 452 KiB (GF logo).
- Linear free at PICA init is now fixed rather than set by playtime: Run 31's 18,827 KiB + 7 x 512 + N x 512 - 2,048.
  - N = the slots Run 29 had already filled; N >= 1, because seq 1171 played 18 notes before PICA init.
  - That gives >= 20,876 KiB against present's 20,499 KiB requirement, from its first boot on.
- Audio linear use is capped at 2 MiB instead of growing to 11.5 MiB.
- `[AUDIO] wave arena: peak N KiB` logs each new 256 KiB high-water mark, so a hardware run shows the real peak.

**Tests:**
- `make test-wave`, run in Azahar: PASS. The new case runs 23 voices of 200,000-sample waves: the arena overflows and the fallback is taken; each voice is checked for exact PCM and for having its own buffer; a 300,000-sample wave is then served by reclaiming idle blocks.
- The game build can't exercise audio in the emulator: ndspInit fails without the DSP firmware, which is not on the box. Hardware run needed.

## GX stage candidates (ready for Run 32's `gx split est`)

Run `python3 n3ds/tests/gx_split_report.py LOG.txt` on the Run 32 log; it prints the median us/frame, us per vertex or triangle and share for each stage. Only the stage it ranks first gets worked on. What each stage contains, and the output-identical changes available. Status: vtx, lit, mtx, tri (material memo) and rest are all built in mega-perf-3 behind `gx_fast` (see the next section); Run 32 compares gx_fast on and off:

| Stage | What is timed | Candidate (bit-identical) | Expected scale |
|---|---|---|---|
| vtx | `emit_vertex` up to assembly: 4 s64 dot products, 4 `__aeabi_l2f` calls, Vertex build, clip classification | inline exact round-to-nearest int64->float (clz/shift/round in integer ops; a VFP path is not identical because 3DS threads start in round-toward-zero); skip the texcoord matrix when TEXGEN is off (already) | ~4 libgcc calls per vertex |
| lit | `lit_color` per NORMAL: 3 s64 dots + per-light loop | memoise the last (normal word, vector-matrix revision, light/material state) -> colour (strips repeat normals) | battle 706 lit normals/frame |
| mtx | matrix commands + clip-matrix rebuild (`MTX_Concat44`, 64 MACs) on the first vertex after a change | per-stack-slot clip cache: RESTORE of a slot whose position matrix and projection are unchanged since it was stored reuses the stored clip | battle 1,112 matrix commands/frame (skinned models restore per bone) |
| tri | `submit_triangle`: clip, viewport, parallax, `draw_triangle` | GPU frames: build only the PICA key instead of the full 224-byte `Texture` by value; copy triangles into the batch without the intermediate Vertex copies | 1,500-2,200 triangles/frame in the field |
| tex | `texture_state` + `gpu_material` (inside tri) | Run 31: `g3_tex_cache` gave 93% hits and no gain, so this is not expected to rank | - |
| rest | decoder dispatch (`PbW2_G3FifoWord`) and untimed commands | packet fast path for whole 4-command words (SoulSilver g3packet.c style) | words/frame 7,000-13,000 |

## Mega-perf-3: GX fast paths, button modes, wide survey, compositor atlas (grok/mega-perf-3)

### GX fast paths (setting `gx_fast`, SYSTEM tab, default **on**; off runs the reference code)

All five candidates from "GX stage candidates" are built. Each one gives exactly the result of the code it bypasses. They stack, and Run 32's `gx split est` / `gx fast per frame` lines will show what each one is worth.

| Stage | Fast path | Why the bits are identical | Proof |
|---|---|---|---|
| vtx | `g3_fx64_to_float_scaled` (g3_fast.h) replaces `(float)sum * 2^-24` | Integer round-to-nearest-even, like libgcc's `__aeabi_l2f`. The 2^-24 scale is folded into the exponent, which is exact because every result is a normal float. The FPU rounding mode is never consulted | Host: 50M random values + every power of two and rounding tie. ARM11: 4M random values against the real `__aeabi_l2f` |
| lit | 1-entry lighting memo on NORMAL | Keyed on the normal's 30 bits, the vector matrix's 3x3 part (compared in place) and the light mask. Dropped by every write to the other inputs (DIF_AMB, SPE_EMI, LIGHT_VECTOR, LIGHT_COLOR, SHININESS, Reset, snapshot restore) | Self-check + pixel fuzz |
| mtx | Per-stack-slot clip-matrix cache on RESTORE / POP | A slot's clip is tagged with an epoch. The epoch moves on any projection load/mult/restore, on replay begin/end (eye shift), on snapshot restore and on init. STORE/PUSH keep the slot's clip only if the current clip is up to date | Self-check (every reuse recomputed with MTX_Concat44) + pixel fuzz |
| tri | Material memo on GPU frames | Skips texture_state() (224-byte Texture) and gpu_material() when TEXIMAGE_PARAM, PLTT_BASE, VRAMCNT A-G, the global VRAM revision (read before the build) and the material generation all match the last lookup. The memo only learns from a Texture built after its inputs were read. Toon, shadow, fog and batch-full triangles still build the Texture | Self-check (index, s_lastMaterial and list unchanged) + pixel fuzz |
| rest | Whole-packet dispatch in `PbW2_G3RecordFifo` | While no packet is open, a packed word whose arguments are all in the send runs straight from the buffer. Same commands, same order, same argument words. Split packets use the word decoder as before | Host: 20,000 random streams cut at random points against a copy of the word decoder |

`make test-g3` (built with `PBW2_G3_SELFCHECK`, so every fast result is re-derived by its reference) adds random GX streams: bone stacks with STORE/RESTORE/PUSH/POP, lights, materials, repeated normals, textures, all four primitive types, cut into random sends. Each stream is drawn with gx_fast off and on, then compared frame by frame. Azahar result:
- CPU rasterizer: 4.70M drawn pixels equal, 68,470 self-checks, 0 disagreements.
- PICA200: 4.68M equal, 74,936 self-checks, 0 disagreements.
- Every path was taken: 18,560 whole packets, 3,382 clip reuses, 4,020 lit memo hits, 6,466 material memo hits.

A deliberately broken clip cache (projection epoch not bumped) fails the pixel compare on the first seed.

Note: `test-g3` did not link on main (missing log and park stubs). This PR adds the stubs. "PICA texture eviction re-init" fails on main and on this branch alike; it is not touched here.

Azahar intro scene, gx_fast on (emulator counts, not timings):
- 5,498 of the frame's packets went through whole-packet dispatch.
- The material memo served 2,018 of 2,038 GPU triangles.
- No lit normals or RESTOREs in that scene.

`gx_split_report.py` now prints these medians too.

### Button modes (PLAY tab, both default OFF)

- `zlzr_mode`: OFF / L-R (ZL acts as L, ZR as R) / B-Y (ZL acts as B, so hold it to run; ZR acts as Y, the registered item).
- `cstick_mode`: OFF / D-PAD (C-stick directions with the Circle Pad's 80 dead zone).

These only add the mapped DS button while the 3DS button is held, so nothing is ever pressed for the player. The settings menu's release-block covers them, and Pad_FromHid already dropped ZL/ZR. The SoulSilver run toggle / auto-run (buttons held for the player) are **not** included: they need the overworld/menu state in input.c (B held in a menu cancels).

`make test-input` adds "Button modes". It also needed two link stubs on main. Its "Display preferences" check fails on main and on this branch alike.

### Wide tables for menus / PC / Pokédex: survey instead of tables

There is no evidence yet for any Pokédex, PC box or other menu table. `wide_layout.c` says the facts are unestablished, the emulator cannot reach those screens without a save, and the hardware logs contain none of their overlays (Pokédex = overlay 302 + 299/300/303/304 sub-screens, from event_field_proclink.c / pokedex.c). So this PR adds a survey rather than guessed tables.

While wide is on and a non-declined 2D screen has no table, `PbW2_WideSurvey` checks whether the 8 edge columns of each row are uniform. It logs once per overlay/screen after 60 frames: `[WIDE] survey overlay N top|bottom (... no table): edge 8 columns uniform in rows L a/192 R b/192`.

A screen showing 192/192 on both sides can take the X menu's FILL table safely. Anything less needs the panel-split survey. The survey is diagnostics only and changes no pixels.

Azahar intro: overlay 264 bottom and overlay 162 bottom are 192/192; their tops are not uniform.

### GPU compositor stage 1 groundwork (no toggle change; gpu_compose is still the census)

- `n3ds/nitro/gc_atlas.[ch]`: a decoded 8x8 tile atlas (texels + opacity bits, de-duplicated per build by character address and 4bpp palette row). It also turns a text BG layer into one quad per 8x8 cell (scroll, 32/64-tile maps, 4bpp/8bpp, H/V flips), plus a reference quad raster (nearest, texel 0 transparent).
- `ds2d_compose.c` exposes the layer's inputs (`PbW2_ComposeTextBgSource`) and `compose_text_bg` alone as the reference (`PbW2_ComposeTextBgReference`). The compose path does not use either.
- `make test-g3`, "GPU compose atlas vs text BG": 160 random engine states x 2 engines x 4 BGs = 1,280 layers, 980,974 quads, 48.4M drawn pixels equal to compose_text_bg, 0 atlas overflows.
- Next (stage 1 proper, its own toggle level, off): upload the atlas as a texture and draw the quads in the game thread's gpu_present frame for census-eligible frames (clean field). Then blending, which battle needs from the start.

## Mega-perf-4: triangle setup, command split, GPU present findings, compositor pass (grok/mega-perf-4)

Run 32 (hardware, main 39ac1e2fc1) ranked the GX stages:
- Field: vtx 40%, tri 31%, lit 9%, mtx 3.5% of the timed 6.1 ms, plus 2.3 ms that no stage timer covers.
- Battle stage: tri 37%, vtx 26%, mtx 22%, plus 2.2 ms uncovered.

Mega-perf-3's paths cover vtx, lit, mtx and the texture part of tri. This round adds the triangle setup and measures the uncovered time.

### 1. Triangle setup: strip screen-vertex cache (gx_fast)

`submit_triangle` ran the viewport transform (one divide and ~12 multiply-adds) on all three vertices of every triangle. A strip or quad shares most vertices between triangles, so it recomputed the same vertex up to three times.

The transform is now one function, `viewport_vertex`. Both the reference loop and a 4-entry cache beside the strip ring (`s_stripScreen`) call it:
- An unclipped triangle takes each vertex's screen form from the cache when the entry was computed under the same VIEWPORT word and frame width. Otherwise it computes and stores it.
- A "w too small" result is cached as a rejection, and the triangle is dropped before `start_frame`, as in the reference.
- `emit_vertex` empties a slot when it rewrites it; snapshot restore and reset empty all four.
- Clipped triangles take the reference path unchanged.
- `draw_triangle` now takes its vertices by pointer instead of three 36-byte copies. This is a plain refactor with no arithmetic change.

**Proof (`make test-g3`, Azahar):**
- The fuzz streams now also change VIEWPORT before primitives and between their vertices.
- CPU: 3.30M drawn pixels equal with gx_fast off and on; 78,238 self-checks, 0 disagreements; 8,024 screen-cache hits.
- PICA200: 3.28M equal; 84,905 self-checks, 0 disagreements.
- A cache that ignores the viewport key fails at seed 1, frame 3.

The new `[PERF2] gx cmd est ... screen vertex reuse=N (tris in=M)` line counts the hits on hardware.

### 2. The uncovered ~2.2 ms: measured, not cut

Every FIFO command's whole execution is now sampled by class (1 in 64, verbose log only):
- `[PERF2] gx cmd est us/frame: mtx= vtx= other=` in the field;
- `battle draw <phase> gx cmd est` in battle.

FIFO time minus the three classes is the decoder and dispatch. `gx_split_report.py` prints that line per window type.

So Run 33 tells apart:
- dispatch overhead per command;
- the untimed parts of the commands (TEXCOORD's texture-matrix product, COLOR, BEGIN, the vertex-command switch);
- cache misses on the display lists.

The only cut this round is a PLD of the display list 128 bytes ahead in the whole-packet loop. It is a hint with no architectural effect, under gx_fast. Nothing else was cut without a measurement saying where the time goes.

### 3. GPU present: why it does not pay, and what would

Run 32 is the first run where the lane ran: 6,797 presents from the GPU, 982 on the CPU and 73 stale. Present-loop numbers:

| | Run 31 (lane declined, CPU scaler) | Run 32, windows >= 90% GPU-presented |
|---|---|---|
| `[PRES2]` leftdraw median | 3.28 ms (47 field windows) | 3.90 ms (42 windows) |
| of which the lane's stage + copy | - | 0.62 + 0.96 = 1.58 ms |
| compose median | 13.9 ms | 11.1 ms (different scenes) |
| game-thread readback resolve | 7.4 ms | 8.3 ms |

- The tiled CPU scaler (present_tiled) has become cheaper than the lane's two CPU copies. Staging the 320x192 picture and copying the 192,000-byte output back out of uncached linear memory costs more than scaling did. The lane also adds three GPU jobs to the game thread's frame.
- **The lane cannot skip the CPU compose or the readback.** It upscales the picture the CPU composed, and that picture needs the 3D layer's pixels (BG0 under the 2D layers, with priorities, blending and windows). Skipping both needs two things:
  - (a) the GPU composes the 2D layers over the 3D render target used as a texture. That is the compositor pass below; the 3D layer and OBJs are not in it yet.
  - (b) the composed picture reaches the framebuffer without a CPU copy. Today the game thread owns citro3d and the present thread owns the framebuffers and the swap, and every GPU result crosses back with a ~1 ms memcpy per eye. A display transfer straight into the framebuffer needs the top-screen swap handed to the game thread, or a handshake that tells it which buffer the next present shows. That is a present.c ownership change of its own, and it is the precondition for any GPU present or compositor win.
- **Recommendation:** keep `gpu_present` off (the default). Run 33 should run with it off. No code change this round.

### 4. Compositor stage 1 pass (not on screen; no setting)

`PbW2_PicaGcCompose` (g3_pica.c) draws mega-perf-3's atlas quads on the PICA200, giving the CPU compositor's exact pixels:
- One 256x256 RGBA8 atlas texture: RGB565 expanded by bit replication; texel 0 is alpha 0.
- Six vertices per 8x8 cell.
- Alpha test GREATER 0, no blending, nearest sampling.
- The backdrop is the clear colour.
- An RGBA8 readback truncated back to RGB565, which undoes the replication exactly.

**Proof (`make test-g3`, Azahar), "GPU compose pass vs CPU layers":**
- 48 random main-engine frames, each with 4 text BGs at random priorities, sizes, scroll, colour depth, flips and palettes over a random backdrop.
- 93,231 quads; all 49,152 pixels of every frame equal to compose_text_bg applied back to front; 1.97M layer pixels.
- A mutated tile row order fails.

**Why it is not wired to gpu_compose this round:**
- Run 32's census says the target frames are overlay 80's 46% eligible field frames, and every one of them has 3D on BG0 at wide width. So the pass needs the 3D layer as a texture and the wide side margins first.
- Its output would hit the same ~1 ms copy-back as the present lane, so on its own it would cost time.

**Memory:** 757 KiB linear (atlas 256 KiB, vertices 309 KiB, readback 192 KiB) plus a 192 KiB VRAM target, allocated only on first use. Only test-g3 uses it today, so the game allocates none of it.

**Next:**
- The 3D layer as a texture (the render target, no readback).
- OBJ quads.
- The wide margins.
- Then the framebuffer handoff from item 3.
- Blending (battle's veto) after those.

## Mega-perf-5: the GPU compositor on screen (grok/mega-perf-5)

**What it does.** Setting `gpu_compose` is now three levels (SYSTEM tab): OFF (default), CENSUS (mega-perf-1..4's measurement, unchanged) and DRAW. With DRAW, a native wide field frame (overlay 80's eligible frames: flat, wide field on, main engine on the top LCD, 3D on BG0, text BGs, ordinary OBJs, no effects/windows/brightness/mosaic/capture/extended palettes) is composed and presented on the GPU:

1. **Decision on the game thread** (`render_eye_with_pica`): the 2D state is read live when the frame's 3D is submitted (`PbW2_GpuComposeBuildFrame` -> `GcFrame`: atlas + quads in compose order, BG0's place recorded). No 2D/3D pairing problem: both come from the same game-thread instant.
2. **3D layer as a texture**: the frame's 3D renders into a 512x256 RGBA8 VRAM texture (a citro3d render target made from it, own depth/stencil) through the 400x240 viewport, instead of the wide target. *A `GX_TextureCopy` of the wide target was tried first; Azahar scrambles it, so it could not be verified off hardware.*
3. **Compose pass** (`gc_emit`, same C3D frame): into a 240x400 rotated target: backdrop clear; quads behind BG0, scaled 5:4 into the centre (scissored to the 320 centre columns); the 3D texture 1:1 over all 400 columns (alpha test > 3, premultiplied over); the front quads. Then one display transfer to a linear RGB5A1 output in framebuffer layout. **No 3D readback, no CPU convert** for that frame.
4. **Present**: if the published frame is GPU-composed and a finished output exists, `PbW2_ComposeMainScreen` skips the main-engine compose and `draw_gc_top` copies the output into the framebuffer with a per-word 5551->565 conversion (96,000 words). Otherwise the CPU path runs (3D at most one publish stale).
5. **Reused 3D frames** (identical triangles) re-compose the current 2D over the held texture (`PbW2_PicaGcRecompose`); if the frame is not eligible any more, the reuse is declined and the frame renders normally.
6. **Partial 3D alpha** (translucent polygons, fractional texels, translucent clear) kept the frame on the CPU (`cpu because: 3d-translucent`): the GPU's 8-bit "over" differed from the CPU's RGB565 one by up to 2 levels (measured below). *Mega-perf-6 removed this gate: the CPU blend now computes the GPU's.*

**Not done, on purpose:**
- *The screen-swap move* (rendering straight into the LCD framebuffer): the present thread owns the framebuffers and their swap; the game thread cannot write them without racing it. The present-side copy is the sound version.
- Blending/fades, affine OBJs, stereo, the bottom LCD and the 256-wide non-native path: all stay on the CPU.
- Dispatch cuts that need Run 33's numbers.

**Proof (test-g3, Azahar), all exact unless stated:**
- `GPU compose OBJs vs CPU`: 48 random OBJ-only states (1D/2D mapping, 32/64-byte boundaries, 4/8 bpp, all shapes/sizes, flips, palettes, wrapped positions, random priorities); 7,719 OBJ quads; 272,330 OBJ pixels; all 49,152 pixels per frame equal to `PbW2_ComposeScreens`.
- `GPU compose native frame vs CPU`: 12 random native frames (random text BG1 + OBJs at random priorities against the 3D layer's priority, three opaque 3D triangles reaching both margins). The GPU picture is taken the way present takes it (`PbW2_ComposeGcTop`) and converted like `draw_gc_top`; the reference is the shipping CPU native top (readback + `compose_engine`). **12 frames + 12 recomposed (reused-3D, BG scrolled) frames: all 400x240 pixels equal.**
- Mutation: a one-pixel BG scroll between the GPU frame and the reference is caught in 12/12.
- Blending stage (measured): forcing translucent 3D (polygon alpha 15) through the GPU path: 124,588 pixels differ over 12 frames, max 2 levels per 565 channel. Hence the CPU gate.
- Pre-existing: `PICA texture eviction re-init` fails on main 060b689d14 as well (same emulator run), not touched here.

**Budgets:** allocated only on the first DRAW frame, behind a gate like gpu_present's (the texture cache's unused budget, the wide buffers and 1 MiB must still fit): linear ~1.2 MiB (atlas 256 KiB, vertices ~384 KiB, three outputs 562.5 KiB), VRAM ~1.4 MiB (3D texture 512 KiB + its depth/stencil 512 KiB + the 375 KiB target). OFF and CENSUS allocate nothing. The game thread adds the frame build (logged as `build avg` us) and the compose draw calls; it drops the readback's invalidate+convert (Run 32: ~4,960 us) and the present drops the main-engine compose (Run 32: compose ~6.2-7 ms) on those frames. Hardware numbers are Run 34's job.

**Logs:** `[GPUC] draw (overlay N): B/A native frames GPU-composed (build avg U us); presents shown=S fresh=F cpu-fallback=C; cpu because: ...` every 240 asks; reasons `present` (stereo / wide field off / level), `blank`, `bottom-lcd`, `no-3d`, `subset`, `non-text-bg`, `atlas-full`, `sharp-text` (a text tile while sharp text is on), `3d-translucent`. `[GPUC] draw: buffers allocated` / `declined` once.

## Mega-perf-6: exact translucent blend, readback split, vertex memo, HOME exit (grok/mega-perf-6)

Run 33 (#46, DRAW on) showed DRAW never engaged in the field: 100% of the overlay-80 frames it asked about were `3d-translucent`. This build fixes that and takes the cheap, exact items from the Run 33 proposal.

**1. Exact 3D-over-2D blend (approved change; display path only).** `PbW2_G3OverFine` (g3_raster.h) replaces `PbW2_G3Over` on the native (400x240) top, both margins and centre (ds2d_compose.c). It computes what the GPU compositor's blend computes: the 3D pixel's full 8-bit colour (its RGB555 bits plus the 3 low bits per channel, now kept by `convert_frame` in a new per-native-frame "fine" plane), the layer under it widened to 8 bits as `gc_rgba` uploads it (r,b `x<<3|x>>2`, green from its 565 value `g<<2|g>>4`), then per channel `round(c + d*(255-a)/255)` clamped to 255, cut to 5 bits like the RGB5A1 output transfer (green's low 565 bit 0). Opaque pixels (alpha 255) give the same bits as before. Against the old CPU blend the picture changes by at most 2 levels per 565 channel, only where 3D is translucent. Game logic untouched.
- With the CPU equal to the GPU, the `3d-translucent` gate is gone (`PbW2_GpuComposeNoteTranslucent`, the reason name and the test-only force hook removed); translucent frames compose on the GPU when otherwise eligible.
- Proof (test-g3 `GPU compose translucent 3D vs CPU`, Azahar): 12 random native frames, polygon alpha 1/7/15/23 by state, GPU DRAW picture vs CPU native top: **all 400x240 pixels equal in 12/12**; 164,503 pixels differ from the same scene drawn opaque (the blend is really exercised). The mega-perf-5 measurement of the same stage was 124,588 differing pixels, max 2 levels.
- Caveat: Azahar's GL blend rounds `c + d*(1-a)` to nearest; real PICA rounding is unverified and could differ by 1/255 (an occasional 1-level difference after the 5-bit cut). A hardware screenshot compare is the check.
- Cost: `convert_frame` writes the fine plane for native frames (one more 16-bit store per pixel; a 192,000-byte plane x 3 buffers, 562.5 KiB bss); the per-pixel blend divides by 255 only on translucent pixels.

**2. Readback split (`readback_split`, SYSTEM tab, default OFF).** `convert_frame` (the 3D readback convert: native + alpha + fine + centre resample) converts the upper half of the rows on a core-2 worker (`readback`, prio 0x2C, above the compose worker) while the game thread converts the lower half; the call returns when both are done. Same rows, same code, same buffers: identical picture. Watchdog as the compose worker's: a job not claimed in 150 ms is converted inline and the split is off for the boot (`[GPU] readback split worker unresponsive`).
- Why a split and not the whole convert on core 2: the worker would need to know when the readback transfer finished. The only safe signal is citro3d's frame fence, which only the game thread may wait on; a marker command after the transfer is not ordered (libctru's gx queue runs up to 3 commands at once, `MAX_PARALLEL_CMDS`). A deferred convert (publishing one frame later) would add 3D latency. The split keeps latency and cuts the game thread's share to about half (Run 33 field: invalidate+convert 6,529 us).
- Proof (test-g3 `Readback split identical`): 12 translucent native frames converted split and unsplit compose to the same 400x240 picture; 12/12 converted split.
- Log: `[GPU] readback split worker: on/off`; the existing `readback split: fence ... invalidate+convert ...` line shows the saving on hardware.

**3. Clip-vertex memo (gx_fast, the "vtx" stage).** 64 direct-mapped entries keyed on the vertex's three coordinates, valid while the clip matrix content is unchanged (compared in full per vertex, like the lighting memo); a hit returns the 4 clip floats the transform would compute. Exact; test-g3 self-checks every hit (`GX fast paths ... vtx N`, the fuzz now resends recent vertices). `[PERF2] gx fast per frame: ... vtx memo=hits/vertices` gives the hardware hit rate; if field hits are low the memo is dead weight (a 64-byte compare per vertex) and should go. No NEON: the 3DS's ARM11 has VFPv2 only.
- Run 33 context: `gx split est` field vtx ~2,900 us/frame for ~2,550 vertices (the emit stage); the `gx cmd est` vtx 5,250 includes triangle submission.

**4. HOME exit.** Runs 31-33 ended every HOME close with `game side did NOT park in 2 s (render: C3D frame fence)`: the game thread sits in a frame fence whose GSP events no longer arrive. The exit now stops waiting after 300 ms of uninterrupted render phase with no thread parked (`game side held in the frame fence for 300 ms (no GPU events after HOME)`), then takes the same unparked teardown as before, 1.7 s sooner. No reset, no kill; parks that do happen are unchanged.

**Looked at, not changed:**
- *Texture-slot churn*: Run 33's field windows upload ~260-290 textures per 120 frames both before the slots filled (evictions 0, cache 2.6-3.7 MiB) and after (evictions = uploads, cache ~2.4 MiB). The uploads are new keys (streamed / animated textures), not slot thrash, so more slots would not cut them; the conversion is ~25 ms per window (~0.2 ms/frame).
- *GPU 2D alpha effect* (bldcnt 0x1148/0x0088, the other big DRAW veto in Run 33: 4,557 frames): not in this build.
- *Battle decode/dispatch*: no exact cut identified that is worth its risk without a per-command hardware split.

**Proof run (test-g3, Azahar):** see the PR. `PICA texture eviction re-init` FAIL is pre-existing on main.

## Mega-perf-7: GPU compositor effects + master brightness, wide edge screens (grok/mega-perf-7)

Run 33's census (overlay 80, main engine) names the DRAW vetoes after the translucent gate: mostly `effect` with BLDCNT 0x0081 or 0x0088 and BLDY 0, then 0x1b44 / 0x1148 (alpha), `bright` (fades), `window` / `obj-window`.

**1. No-op colour effects compose on the GPU (exact).** `classify` (gpu_compose.c) now vetoes an effect only when `compose_engine` acts on it: brightness up/down with a non-zero BLDY factor (its `layerBrightness` / `bg0Brightness` terms), alpha with both target sets (`layerAlpha`) or with BG0 in either set (`bg0Alpha`). Anything else composes exactly as with no effect on the CPU, so the GPU picture needs nothing more. This covers the field's steady state (0x0081 / 0x0088 with BLDY 0: `effect=240` windows in Run 33). The census line counts the same way now.

**2. Master brightness in DRAW (exact).** The frame records MASTER_BRIGHT (`GcFrame.bright`, carried by its output set); the present converts the GPU picture to RGB565 as before and then applies compose's own `apply_master_bright` (exported as `PbW2_MasterBright565`) to all 400x240 pixels, as compose applies it to the native top. Fades no longer drop DRAW frames back to the CPU.

**Proof (test-g3 `GPU compose effects and master brightness vs CPU`, Azahar):** 24 random native frames, each with a random no-op effect (brighten/darken with BLDY 0 and random targets incl. BG0, alpha without a second set, alpha without a first set) and a random MASTER_BRIGHT (all four modes, factor 0-19, 13 of them active); half with translucent 3D. All 24 are GPU-composed and **equal the CPU native top in all 400x240 pixels**; in each state an acting effect (BG1 brightened, BLDY 1-16) is kept on the CPU (24/24).

**Not handled, and why:**
- *Alpha effects touching BG0* (0x1148: BG3 over BG0+OBJ; 0x1b44: BG2 over BG0/1/3/OBJ): the CPU compositor itself builds no native frame then (`bg0Alpha` turns the native handoff off), so there is no native picture for DRAW to equal; they need the native path to learn the effect first.
- *Brightness effects with BLDY > 0 on layers other than BG0*: compose applies `apply_layer_brightness` to the 256-wide picture **after** the native top was built from it, so today's native top shows those layers unbrightened (a CPU-side gap worth fixing on its own). DRAW keeps such frames on the CPU rather than copy that.
- *Windows / OBJ windows*: per-region layer masks; a scissor-per-region pass is possible (the 5:4 column map is monotonic, so region edges map to exact target columns) but not in this build.

**3. Wide edge screens (`wide_field` on only).** `wide_layout.c` gives the default edge-extension table (each row's edge column repeats into the 32-px strips; the centre is untouched) to the screens Run 33's survey measured as uniform at both edges in every row of 60 frames: overlay 33 top and bottom, overlay 80 bottom, 162 bottom, 264 bottom (all with the main engine on top). Non-uniform screens (301 both, 74 bottom 29/37 rows, 162 top, 264 top) keep the centred picture: they need authored layout tables and their content is not established. With wide off, `apply_wide_layouts` returns before any table is looked at (unchanged). test-g3 `Wide edge layouts`: the five screens get the table and their 320x192 output equals the edge-extension reference; six other screens get none.

**Battle decode/dispatch:** no exact cut is identifiable from Run 33's estimate alone (decode+dispatch is fifo minus the sampled classes, ~2,970 us in battle); left for a per-stage hardware split.

## Mega-perf-8: Run 34 read-out and the "settings don't stick" fix (grok/mega-perf-8)

### Run 34 (build 47 = #47, hardware)

The run boots with `gpu_compose` 0 and `readback_split` 0. Both are switched on in Settings in the field (overlay 80), then the run walks, takes one wild battle (overlay 170), returns to the field and exits through HOME. The numbers come from `runsum.py` plus a split by overlay.

- **Field, DRAW on (overlay 80, 22 windows):**
  - LCD 39.6 fps (Run 33 DRAW: 16.2).
  - update+compose 12,999 us (Run 33: 19,587).
  - PRES2 compose 8,712 us. In the composed windows it is about 4,200 us, against 11-15 ms on the CPU path.
- **Field, before DRAW (20 windows):** LCD 12.2 fps, update+compose 24,825 us.
- **Battle (overlay 170, 13 windows):** LCD 25.9 / swaps 27.7 fps, update+compose 22,318 us, battle total 10,654 us.
- **`[GPUC] draw` before the battle:**
  - 949 of 960 asked frames were GPU-composed (240, 240, 240, 229).
  - Shown = fresh every window, cpu-fallback 0.
  - The only CPU reason was `present` = 11 frames.
- **`[GPUC] draw` in battle:** 129/240, then 0/240 with reason `subset`. The census names `effect`: battle BLDCNT 0x3d42 is a real alpha effect (BG1 over BG0, BG2-5).
- **`[GPUC] draw` after the battle (field):** 0/240 in all three windows, `subset`.
  - The census shows `effect` from BLDCNT 0x1b44 until the field menu was opened, then 0x0081 with BLDY 0.
  - #48 (mega-perf-7) already composes 0x0081/BLDY 0 on the GPU.
  - 0x1b44 is the register state behind the bug fixed below.
- **Readback split (`invalidate+convert`, 120-frame windows):**

  | Path | Windows | invalidate+convert avg | Range | Fence avg |
  |---|---|---|---|---|
  | Field, split off | 11 | 9,500 us | 7,356-12,823 us | 128 us |
  | Field, split on (CPU path after the battle) | 6 | 7,302 us | 6,727-8,654 us | 14 us |
  | Battle, split on | 12 | 7,818 us | 6,407-9,885 us | — |

  Run 33's field figure was 6,529 us. The split takes about 23% off the field average. The bigger lever is DRAW, which skips the readback entirely: no readback split lines appear in the composed windows.
- **Vertex memo hit rate:**

  | Overlay | Hit rate | Hits / vertices per frame |
  |---|---|---|
  | Field 80 | 18.9% | about 540 of 2,925 |
  | Battle 170 | 14.6% | — |
  | 162 | 35.2% | — |

  It is kept. Each hit skips a full clip transform, and the lookup is one compare against a short history. A drop needs a measured lookup cost, not just the rate.
- **Exit:** HOME → `exit: game side held in the frame fence for 300 ms`. Workers joined, GPU and audio down, summary `errors=0 dropped=0`. The boot history shows the previous run clean.
- **Glitches:** 31 software-fallback frames (`no-batches`, capture=1) in the encounter transition (overlay 149, 3.5 s), as designed for capture frames.
- **Wide:** the edge tables are #48's, so this run has none. The survey adds 149 bottom and 170 bottom as uniform in one 60-frame window each. No table is added: the battle bottom screen changes with the menus, so it needs more windows first.

**Ranked next steps:**
1. Hardware-check this PR: after battles and doors, the native top and sharp text should stay on, with no Bag needed.
2. DRAW for acting alpha effects (battle 0x3d42, field 0x1b44): this is the largest remaining CPU share. Battle is 0/240 composed.
3. Battle-bottom wide table, once a few more 170-bottom survey windows agree.
4. Add a vertex-memo lookup cost counter, then decide keep or drop.
5. Readback split: keep it. It only matters on the CPU path, which DRAW keeps shrinking.

### The bug: "settings don't stay applied after menus/transitions until I open the Bag"

**Root cause (from the Run 33 and Run 34 logs).** The settings are not lost: `Settings_DisplayFlags()` is read live every present, and the setters (`PbW2_G3SetWide`, `PbW2_PicaSetOptions`, ...) are only ever called from Settings. What drops is a **gate inside the compositor**.

- After battles and some transitions, the game leaves BLDCNT = **0x1b44** armed in the field: alpha, BG2 first, BG0/BG1/BG3/OBJ second, BLDALPHA 0x0410.
- It stays until the field menu (Bag/X menu: overlay 80 → 74 → 80) rewrites BLDCNT to 0x0081.
- `compose_engine` treated any alpha effect touching BG0 as a veto for the **native 400x240 top** (`bg0Alpha` included BG0 as a second target).
- It treated any alpha effect at all as a veto for **sharp text** (`nativeText` required `!layerAlpha`).
- So both silently fell back to the DS-resolution picture ("wide sides") until the menu reset the register. That is exactly "open the Bag to refresh".

**Log evidence:**
- Run 34, the PRES variant after the battle:
  - Line 1218: `wide sides ... bg0Alpha=1` while the battle starts.
  - Line 2087: back in the field; the census at line 2120 shows `last effect bldcnt=1b44`.
  - Lines 2137/2154: menu, overlay 74 → 80.
  - Line 2157: `native held=1889`, i.e. 1,889 presents without the native top.
- Run 33 shows the same pattern three times: lines 1494 → 1580, 1940 → 1983 and 3043 → 3069.

**Fix (exact, general, no per-screen code).**
- **BG0 as first target:** only this vetoes the native handoff now. BG0 as a second target changes only pixels where a first-target layer sits in front of the 3D layer.
- **The `planes[]` problem:** the native top already takes every "something in front of the 3D" pixel from the DS composite. The handoff used to clear `planes[]`, which also stopped later layers from blending against BG0. With an alpha effect armed it now keeps `planes[]` and marks front layers in a separate `cover` mask (BG and OBJ writes). The native top and the sharp-text checks read that mask.
- **Without an alpha effect:** the code path is the old one (planes cleared, no mask).
- **Sharp text under an armed alpha effect:** it stays native. Only the glyph pixels the effect actually blended, or whose stamp target it blended, keep their DS rendering. This is a per-pixel `blended` mask set where `put_bg_pixel` blends.
- **Unchanged:**
  - BLDY>0 brightness still vetoes, as before.
  - DRAW still vetoes 0x1b44, so those frames take this CPU path.
  - Game logic, save and settings storage are untouched.

**Proof (test-g3 `Armed alpha keeps native top and sharp text`, Azahar):**
- With 0x1b44 armed, the native top and the 256x192 composite are **identical** to no effect.
- With BG1 first over BG0 second (eva = evb = 8):
  - The DS composite blends the covered tile correctly.
  - The covered native pixel equals that blend.
  - Uncovered native pixels equal the no-effect native top.
  - Nothing outside the tile changes.
- BG0 as a first target still drops the native top.
- Sharp text stays native under a no-op armed effect. A glyph the effect blends onto the backdrop loses its native stamp and has the DS blend colour.
- **Mutation:** restoring the old `bg0Alpha` term fails the check ("0x1b44 dropped the native top").

## Mega-perf-9: GPU 2D alpha blends, exit crash fix (grok/mega-perf-9)

### Run 35 crash.dmp (battery fell out mid-run)
- Luma3DS ARM11 dump, process "Black 2": **data abort** (type 3), DFSR 0x805 (translation fault, write), fault address `0x0800b454` = sp - 4 (sp `0x0800b458`).
- PC `0x00668dd0` = libctru `syncArbitrateAddress` (`push {lr}`, the first stack write); LR `0x00670628` = libctru `gspEventThreadMain` (`gspgpu.c:395`). The 96 code bytes in the dump match the 8a14530b38 ELF exactly.
- **Real code path, not random power-loss corruption.** The unparked exit path (game thread never parked: HOME/power/shutdown while the GSP is starved) skips `gfxExit` to avoid its vblank wait, which also skipped `gspExit`. libctru's GSP event thread kept running while `__libctru_exit` released the heap its stack lives in; the next GSP interrupt woke it on unmapped memory. The battery dropping out most likely started the system shutdown that took this exit path (the logger had already closed, so the log ends "clean").
- **Fix:** that path now calls `gspExit()` (it wakes the event thread with its own signal and joins it; no vblank or GX wait), bracketed by exit milestones. `gfxExit` stays skipped.

### GPU compositor DRAW: real 2D alpha blends
- **Gate (`alpha_plan`):** the alpha blends DRAW takes:
  - Exactly one shown first-target BG among BG1-BG3, not also a second target.
  - BG0 (3D) not a first target.
  - This covers battle 0x3d42 (BG1 over BG0/BG2/BG3/OBJ/backdrop) and field 0x1b44 (BG2) / 0x1148 (BG3).
  - Anything else still vetoes. Alpha with no shown first target or no second target is a no-op, as before.
- **GPU pass:** per-layer runs carry "is a second target". The stencil (the held 3D target's depth/stencil buffer, borrowed after the 3D layer is done, cleared to the backdrop's flag) holds "top pixel is a second target":
  - The first-target layer draws twice: over stencil 1 with `src*eva/16 + dst*evb/16` (constant blend factors), marking those pixels (INCR); then over stencil 0 plainly.
  - Frames without an alpha blend use the old pass unchanged.
- **CPU native top made to match:**
  - A first-target BG pixel drawn straight over the 3D layer's level is now re-blended per native pixel over the native-resolution 3D (or over what was behind it where the native 3D is clear).
  - Before, it copied the DS-resolution blend. The DS 256x192 composite is unchanged.
- **Proof (test-g3 "GPU compose alpha blend vs CPU", Azahar):**
  - 20 frames, including the literal 0x3d42: random second-target sets (incl. 3D, OBJ, backdrop), random EVA/EVB, BG1 in front of or behind the 3D layer, opaque and translucent 3D.
  - All GPU-composed. 521,324 blended pixels; 194,827 differ by rounding, max 1 level. Every non-blended pixel is identical.
  - All earlier GPU-compose checks still pass, and so does "Armed alpha keeps native top and sharp text".
- **Not done this cycle:** window / OBJ-window clipped passes (windows still veto); brightness effects (BLDY>0; the field's 0x0081 has BG0 as the target, so it stays CPU anyway); further battle decode/vertex wins.

## Mega-perf-10: GPU windows, lighting memo table, battle-bottom wide edge, low notes (grok/mega-perf-10)

### GPU compositor windows (setting `gpu_compose_windows`, SYSTEM, default **off**)
- **Why:** Run 34-36 census: overlay 149's main engine (3D on BG0 in 214/240 frames) vetoed `window=146 obj-window=118`. Field spotlights, menus and OBJ-window effects all fell to the CPU compose.
- **Pass:** stencil bits 2-3 = window region (0 WINOUT, 1 OBJ window, 2 WIN1, 3 WIN0; later wins, as `build_window_mask`):
  - OBJ-window quads (mode-2 OBJs, built by `PbW2_GcBuildObjWindow`; affine OBJ windows veto) and the rectangles (wrapping split into up to four) are drawn stencil-only first.
  - Each BG/OBJ run, the 3D quad and the first-target blend then draw once per region whose WININ/WINOUT bits enable them, testing bits 2-3 and writing only bit 0. The first-target BG blends only in regions with the effect bit.
  - A region touching DS column 0 or 255 with a BG0 bit unlike WINOUT's vetoes (`window-edge`): compose's wide margins follow the edge pixel's window.
  - Without windows the pass is mega-perf-9's, test for test. With the setting off windows still veto.
- **Flush audit (#51 lesson):** the window pass adds no split; it runs inside `gc_emit_blend` after its `C3D_FrameSplit(GX_CMDLIST_FLUSH)`, and the window vertices are in the same flushed vertex buffer. Every `C3D_FrameSplit`/`C3D_FrameEnd` in g3_pica.c flushes.
- **Bug found on the way:** citro3d marks a TexEnv stage dirty only in `C3D_GetTexEnv`; restoring the stage through the pointer fetched before a draw silently kept the constant-colour source (the whole picture came out white in test-g3). The restore re-fetches the stage.
- **Proof (test-g3 "GPU compose windows vs CPU", Azahar):** 24 random frames (wrapping rectangles, OBJ windows in 7, a BG1 alpha blend in 12, random WININ/WINOUT incl. the effect bit), all GPU-composed; every non-blended pixel identical, blended pixels within 1 level. An edge window with its own BG0 bit, and windows with the setting off, stay on the CPU.

### Lighting memo: 256 entries (gx_fast)
- Run 36 battle: `lit memo=0/658` per frame. Smooth-shaded models never repeat the previous NORMAL, which was all the one-entry memo could hit.
- Now a 256-entry direct-mapped table keyed on the normal word and light mask, under a generation that moves when the vector matrix changes or any lighting input is written. Same `lit_color` result (test-g3 self-check: 0 disagreements).
- Gain: unmeasured in Azahar (no lit battle scene). The hardware `[PERF2] gx fast per frame ... lit memo=H/N` line shows the hit rate; each hit skips 9 64-bit products plus the per-light loop.

### Wide edge: battle bottom and overlay 149 bottom
- `[WIDE] survey` in Runs 34-36: overlay 170 bottom and overlay 149 bottom both "uniform in rows L 192/192 R 192/192" every time. Added to `kEdgeScreens` (main engine on top). test-g3 "Wide edge layouts" checks them.
- Overlay 74 bottom (L 29/192) and 301 bottom (L 11/192) are not uniform; they would need a real layout table, not done.

### Sound: `audio_low_notes` (SYSTEM, default **off**)
- wave_out's 4 kHz floor made 111 SE notes in 49 SEs play over 100 cents sharp (section below). With the setting on the floor is 256 Hz (the DS timer minimum is 255.7 Hz), at note-on and on every pitch update.
- Not touched: `seq_player.c` (Ghost/Muse's SE-rate lane) and the 48 kHz ceiling (bends after note-on decimation need re-decimation mid-note).
- test-wave: off keeps 4 kHz; on plays 2 kHz at 2 kHz and floors 200 Hz at 256 Hz.

## Run 37 bug-fix pass (grok/bugfix-run37)

- **Frame pacing** (`frame_pacing`, SYSTEM, default on): one present per finished game frame. Run 37 field: LCD 60 distinct pictures vs main-loop ~46 game frames/s (l.1467-1535), so presents were not tied to game frames. Cost: the host sleeps (LightEvent) up to 12 ms after a vblank for the frame's transfers and render (field render ~3.4 ms); no game-thread wait. `[PACE]` line every 8 s.
- **Bottom fill** (`bottom_fill`, LOOK, default on): 256x192 to 320x240 in every scene; the wide-bottom 1:1 blit is skipped while it is on.
- **Wave arena** 2 to 3 MiB (Run 37 l.293: one fallback on the title screen).

## Sound: independent findings, measured (no fix, per steering; Ghost's round 6 owns the SE-rate fix)

Measurement script: `n3ds/tests/se_rate_clamps.py`. It reads the ROM's own SDAT from `extract/` plus `res/sound`.

1. **The sequencer rate is not the cause.**
   - `seq_player.c` advances sequence ticks on wall clock: `chunk × tempo × 0.8 × tempoRatio/256`, with dt taken from the ARM11 tick counter. The pump period (about 5 ms) therefore does not enter the rate.
   - The genuine driver rate is tempo / (240 × 2728·64/33513982 s) = tempo × 0.79982/s.
   - The port / driver ratio is **1.00023** (0.023%), not 4%. A constant ~4% duration ratio on SEs cannot come from here.
2. **Every sampled note is +2.09 cents sharp.**
   - `seq_player.c:651` uses `16777216 / timer`. The DS SPU clock is 33513982/2 = 16756991, which the repo's own `tools/data/swar.py` uses (`TIMER_CLOCK`).
   - The PSG/noise synth uses an exact 440 Hz reference, while the DS's `SOUND_FREQ` uses 2^24 against the 16756991 clock, so synth voices are also about +2.09 cents.
   - This is constant and inaudible on its own (about 0.12%). It is not the cause.
3. **The four brief SEs, by instrument kind:**
   - `SELECT1` is a sampled ADPCM wave: timer 523, which gives 32040 Hz on DS and 32079 Hz in the port.
   - `DANSA` and `WALL_HIT` are **PSG square** voices on `PLAYER_SE_PSG`.
   - `FLD_09` is **noise**.
   - Three of the four never touch `wave_out.c`'s rate path. Their timing and pitch come from the synth bake in `seq_player.c` (step clock, 32 kHz bake, sweep and bend rendering). That is where the SE-rate measurement should look.
4. **wave_out rate clamps (4 kHz floor, 48 kHz ceiling at the decimation chosen at note-on):**
   - Static model: note key, bank base key, and track bends during the note; calls, jumps and random are ignored, so this is a lower bound.
   - The genuine DS timer range is 255.7 Hz to 1.047 MHz.
   - **118 of 3,774 sampled SE notes (in 53 of 1,066 SEs) play more than 10 cents off the driver**, and 111 notes in 49 SEs are more than 100 cents off. Examples: `shinka_*` evolution sweeps, `sw_kyurem_*`, `be_se_025`, `exp`, `fld_81`, `fld_128`.
   - **None of SELECT1, DANSA, WALL_HIT or FLD_09 hit a clamp.**
   - The 48 kHz ceiling's evidence in `wave_out.c` is an emulator (LLE) probe. A hardware probe of NDSP's maximum rate would settle whether the ceiling can rise.

## Run 38: Pokémon Center interior (zone 446), ~27 fps (grok/deep-audit, analysis only)

- **The game loop is CPU-bound in update.**
  - `main-loop` runs 145-157 samples per 4 s, about 37-39 loops/s.
  - Each loop is: update 12.8-15.8 ms, wait+irq 8.6-9.4 ms, render 2.3-2.8 ms.
  - The GX swap rate is 19 fps. The field swaps 3D every second loop, so the 3D rate is half the loop rate.
  - Getting update under about 14 ms per loop would let loops land on every vblank (60 loops/s, 30 GX fps).
- **Where update goes: the GX FIFO, at 8.6-10.3 ms per loop.**
  - Per loop: 3,000-3,600 vertices and 1,560-1,850 triangles in, of which only ~250 reach the GPU (the rest are clipped or culled). 102-118 sends.
  - `gx cmd est`: vtx 7.9-9.7 ms. `gx split est`: vtx stage 4.2-4.9 ms, triangle setup 1.0-1.2 ms, lighting 0.3-1.0 ms.
  - The vertex memo hits only ~18% (550/3,000), against ~30-40% outdoors. The Center geometry shares fewer corners under one matrix.
- **Texture uploads are not the cost.**
  - Uploads run 280-320 per window (~70/s, mostly <16 KiB; animated actor/sprite banks), with 25-30 ms of conversion per 4 s (≈0.4 ms per loop).
  - The `evictions` count equals uploads because it counts empty-slot evicts too, so it is not churn.
  - The texture-state cache misses almost always here (9 hits in 100k). It is cheap, but useless in this scene.
- **Candidates (not done; each needs a hardware profile first):**
  1. A larger, or 2-way, vertex memo for interiors.
  2. Skip the s64 transform for vertices whose primitive is already trivially rejected.
  3. Measure how much of the ~6 ms of non-GX update is game logic and how much is port hooks.

  None is a safe change without a Center capture to self-check against.
