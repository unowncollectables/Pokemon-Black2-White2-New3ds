# Handoff

Self-contained notes so another agent can take over this New 3DS port.
Phases: [PLAN.md](PLAN.md). Build extras: [BUILDING.md](BUILDING.md).
Short rules pointer: [AGENTS.md](../AGENTS.md).

## 3D look

LOOK > 3D look defaults to CLASSIC. With stereo parallax and the slider up,
DEEP places the near field at the screen and POP uses the screen centre.
The raster builds a reciprocal-W histogram during the field frame and
uses the previous frame's anchors for both eyes. Shallow or inconsistent
samples cannot set a new curve. Bad samples can retain a good curve for
30 frames, then use classic depth. Leaving the field clears the curve.
Battles retain their platform depth lock. Check the PERF field depth count,
walking, warps and sprite feet on hardware. See n3ds/tests/field_depth.c.

## Battle notebook

BATTLE > Battle notebook (off) extends Battle Y info. Enable both before
entering a normal offline wild or trainer battle. The game thread samples
setup parties once after successful initialization. Party reads use local
copies. No live game pointers cross into the LCD thread. The battle proc
clears the data on exit. The menu displays ASCII nicknames with a question
mark for unsupported glyphs. The chart uses the Gen 5 battle functions
against the opponent's entry types. It cannot predict ability or move effects.

Left/Right or L/R cycle the hunt (wild only), opponent list, type chart
and own-party IV/EV pages. Up/Down changes the selected member. Check single,
double and two-trainer battles, a party with eggs, the exit from battle with
Y open and the 3D slider. Verify that the notebook stays unavailable for
recordings, link play and facilities.

### Catch page

In single wild battles the server takes a fresh snapshot just before
SELECT_ACTION. The preview mirrors CheckBallCapture, reuses the actual
ball and dark grass modifiers and applies Pass Powers. The estimate mixes
the one-shake and three-shake probabilities without calling BattleRandom.
It assumes the throw is allowed. The page opens once a snapshot exists.
Check Quick on turn one, Timer later, Repeat on a caught species and
low HP with sleep. Compare the same fight with the notebook off.
The host test in n3ds/tests/catch_odds.c checks the final probability
calculation separately from the server snapshot.

## Settings navigation

AUDIO holds sound options. PERF holds frame pacing, 60 fps, prefetch,
worker and renderer options. Older log messages may still say SYSTEM.
Export, wireless, battery and the existing reset setting remain in SYSTEM.
Keys, defaults and apply-on-close are unchanged. ZL and ZR move seven
rows, Y restores the current row's value at menu open, and tapping the
rail scrolls without changing a value. A tab keeps its place during the
current visit. Check all controls with native text on and off.

## Hunt history and persistence

BATTLE > Hunt history (off) adds a read-only species browser to the
ZR hunt page. Use Left and Right to move between recorded species, A to
return to the active target. The cursor never changes the recorded target.
The hunt sidecar and overlay share a lock initialized before the game thread.

The previous reader consumed the first numeric count as a name, shifting
every following column on reload. The reader now distinguishes the numeric
format from older named rows, checks bounds and accepts missing trailing
fields. Already overwritten counts cannot be reconstructed. Repeated
encounters of the same species retain elapsed time. Failed sidecar commits
keep the dirty state and replacements can recover from hunt.txt.prev.

Check `n3ds/tests/hunt_record.c` and test a new hunt, a second encounter,
a relaunch and a different species on a throwaway SD directory. Check both
eyes, the FPS counter and the ZR remap. No cartridge save code is involved.

## Bottom menu blends (SoulSilver parity branch)

PERF > Bottom menu blends (`gpu_b_alpha`, off) allows one shown first-target
BG among BG1–3 on the GPU bottom path. Each output set used for a blend gets
one lazy 150 KiB snapshot. Bits in the two RGB5A1 transfers mark the first
and second targets. The present thread applies the same five-bit arithmetic
as the software compositor and flushes once for repeated acquisitions.
Insufficient linear memory, windows, sharp glyph tiles, unsupported layer
combinations and unsupported sprites keep CPU composition.

Run `n3ds/tests/gc_bottom_alpha.c` for coefficient, channel and mask checks.
Compare GPUC bottom reasons and PERF bottom blend times with the setting
off and on during Fight, move selection, Bag and battle fades. Check the
backdrop, transparent holes, cursor, foreground sprites and repeated frames.
Hardware transfer ordering, alpha tags and timing still need a console test.

## GPU halfway frames (SoulSilver parity branch)

See [the work order](SOULSILVER_PARITY.md). L+R+Y > PERF > GPU halfway frames
(`fps60_gpu`, off) reuses the real frame's vertex buffer. The shader receives
four dot-product rows per span. The batch table, texture state, game clock
and stereo path are unchanged. A frame with mixed runs in a triangle, a
partial viewport, unsupported W depth or more than 96 matrix spans uses the
existing CPU halfway walk. An unavailable shader also uses that walk.

On hardware compare the same walk with the slider down and GPU composition
set to DRAW. Check [PERF] GPU halfway for the accepted fraction, [FPS60]
for shown frames and step-downs, and the triangle walk and game tick times.
Verify camera turns, warps, fog, translucent geometry, battles and the slider
transition visually. A shader plan alone does not prove a frame reached the LCD.

## Sharp text reuse that reuses (claude/project-thread-sm39kp-inkmiss)

- Symptom (build 122): with `text_reuse` on, every `[PRES] sharp text over the GPU top` line read
  `240 passes, 0 reused, 240 drawn`, in the Floccesy Pokémon Center and with a text box resting for 30 s.
- Cause (inferred from the code, not proven on hardware): `PbW2_TextUpload` (`n3ds/nitro/game_text.c`, called from
  `BmpWin_FlushChar`) bumped `s_vramRevision` on every tile upload with ink, even when the tile was identical, and
  the ink cache in `ds2d_compose.c` keys on that revision, so a window that re-flushes each frame (cursor, key-wait
  arrow) misses every time.
- Fix: `PbW2_TextSetKeepSameUploads(on)` (set with `PbW2_ComposeSetInkReuse`) makes an upload that matches the tile's
  record (address, ink, signature, details) skip the record write and the revision bump; it is counted.
- Diagnosis: with reuse on, every 240 passes a second line `[PRES] sharp text drawn because: ...` counts why each
  drawn pass was drawn (resting cooldown, screen mode, nothing cached, other 2D compose, registers, text, palette,
  sprites, BG) and how many text uploads were unchanged. If reuse still misses, that line names the input.
- Setting off: nothing changes (the keep flag stays off, the new line is not logged). Save format unchanged.
- Can it break: if two different glyph tiles ever had identical record fields, sharp text could show the old tile
  until the next real change; the record includes the full details block, so this should not happen.
## Core layout GAME+SOUND 2 (claude/project-thread-sm39kp-audiogame)

- Symptom (build 122 log, GAME CORE 2): field frames ran ~20 fps on route zone 439 (1,600-1,900 triangles) and the
  3D worker was busy ~31-39 ms a frame with ~16-25 ms of game-thread frame waits. Build 117 (also GAME CORE 2, audio
  then on core 3) ran ~27 fps on zone 446 with 1,700-1,900 triangles, worker ~24 ms, waits ~8 ms. The only change
  on core 0 between them is #117, which moved the audio worker (priority 0x20) beside the 3D worker (0x31) and the
  present loop (0x30), so both higher-priority threads now preempt the worker there.
- Fix: `core_layout` value 2, GAME+SOUND 2. Same as GAME CORE 2 except `Workers_AudioCore()` returns the game
  thread's core 2. The game thread spends most of a field frame waiting on the 3D worker, so the audio worker
  fits in its gaps, and core 2 is not the system-shared core 3 that made audio late in build 117.
  `Workers_CoreLayoutName()` names the layout in the boot lines; the core layout line now prints the audio core.
- Risk: CLASSIC (0) and GAME CORE 2 (1) behave exactly as before. GAME+SOUND 2 preempts the game thread for audio
  blocks (~170 samples each, slowest ~2 ms in build 122), which can lengthen a game tick that is not waiting on
  the 3D worker; if core 2 is refused, `Workers_Start` puts audio on core 0 as GAME CORE 2 does.
- Inferred, not measured: that the worker's extra ~7 ms a frame in build 122 is the audio worker. The log has no
  audio CPU total, only its slowest block.
- To check on hardware: boot line `core layout GAME+SOUND 2: game thread core 2, 3D worker core 0, audio core 2`;
  on a route compare `[G3THR] ... worker busy` per 600 frames and `GX swaps` fps against GAME CORE 2, and check the
  `[AUDIO] mixer` "slowest block" stays near 2 ms with 0 underruns.

## Logger keeps the failed run's log (claude/project-thread-sm39kp-logfix)

- Symptom (build 117 `log_health.txt`): seven runs ended `[exit] result=failed errors=1`, but every boot after
  any failure reported `prev=failed`, and the `log_crash.txt` on the card held a clean run's log, so the error
  lines were gone.
- Cause: `rotate_previous` (`n3ds/source/log.c`) marks the previous log failed if any line contains a failure
  keyword ("failed", "crash", "exception"). Each log's fourth line is the logger's own
  `[LOG] previous run: failed (boot N)`, so once one run failed every later run matched, and each boot renamed a
  clean log over `log_crash.txt`.
- Fix: the scan skips lines that start with `[LOG] previous run:`. A run that logged an error (`log_failed.flag`)
  or wrote a real failure keyword is still kept as `log_crash.txt`, and the clean runs after it go to
  `log_prev.txt`. `Log_Error` lines now read `[TAG] ERROR: ...` (they were indistinguishable from info lines).
- Risk: none to the game; no setting. Only the logger's choice of file name and the error lines' text change.
- Host test: `n3ds/tests/log_rotate.c` (all checks pass for both games; the old `log.c` fails six of them).
- To check on hardware: after a run that ends `result=failed` in `log_health.txt`, the next boot's
  `log_health.txt` line says `prev=failed` once, the boot after says `prev=clean`, and `log_crash.txt` holds the
  failed run with its `ERROR:` line.
## Audio off the system core with GAME CORE 2 (claude/project-thread-sm39kp-audiocore)

- Symptom (build 117 logs, `core_layout` GAME CORE 2, his report: "the audio also gained a tiny stutter after a
  bit"): `[AUDIO] mixer 10s` "slowest block" was 9-23 ms and "blocks" fell from 1920 to as low as 1684 per 10 s;
  the underrun count stayed 0-1. Build 116 (CLASSIC) had 1-2 ms and 1919-1921 every window.
- Cause: `audio.c` started its worker on `Workers_HelperCore()`, which GAME CORE 2 sends to core 3. Boot
  `[PERF] core steal` on that log: core 3 lost 39 ms of 200 in 65 gaps, longest 7.2 ms; cores 0 and 2 lost none.
- Fix: new `Workers_AudioCore()` returns the 3D worker's core (2 CLASSIC, 0 GAME CORE 2), the pairing that ran
  clean through build 116. The boot core-layout line names it ("3D worker and audio core N").
- Risk: none with CLASSIC (the core is 2 as before). With GAME CORE 2 the audio worker (priority 0x20) shares core
  0 with the present loop and the 3D worker; it takes a few percent of that core.
- To check on hardware: with GAME CORE 2, `worker audio on core 0` at boot, "slowest block" back near 1-2 ms and
  "blocks" near 1920 in every `[AUDIO] mixer 10s` line.
## Slider-up 3D in one pass (claude/project-thread-sm39kp-stereo2)

- Symptom (build 117 logs, Faster 3D slider and 3D hand-off on): with the slider up the route ran 21-25 fps
  against ~30 down. `[G3THR]` worker busy was ~13.2-13.7 s per 600 frames with the slider up against
  ~11.2-11.9 s down, and the game waited on the worker's frame ~3.8-4.3 s per 600 frames.
- Cause: a GPU-composed stereo frame (`gpu_compose_stereo`) ran two full passes. `render_eye_with_pica` walked the
  left eye, `PbW2_PicaFinish` drew and composed it, then `gc_stereo_left_wait` waited for the GPU to finish it
  (the right eye's walk reuses the vertex arena and the held 3D texture), then the right eye began again: texture
  bind loop, walk, finish.
- Fix, setting `stereo_one_pass` (SYSTEM "Slider-up 3D in one pass (exp.)", off by default, applies at once): when
  the left eye's walk stays composed, the raster calls `PbW2_PicaMarkRightEye` and walks the right eye straight
  after it into the same arena (as the 60 fps in-between picture does before the real one: half the arena each,
  a fresh batch at the split). `PbW2_PicaFinish` then draws the left eye's batches into the held texture,
  composes them, draws the right eye's batches into the same texture and composes them into the same set's right
  picture, all in one GPU frame. The GPU runs the list in order, the same sequence the in-between picture already
  uses on hardware. No wait between the eyes, one texture pass, one frame begin.
- Falls back to the old two passes, per frame, when the eyes would not fit half the arena each, when the left eye
  is not taken as a composed eye (no free set, translucent 3D with `gpu_compose_stereo_blend` off), or when the
  left eye's walk fails. A `[GPU]` window line counts "N frames drew both eyes at once, M took two passes".
- Off: exactly the old behaviour. With the slider down nothing changes.
- Checked in the cloud only: clang ARM syntax check of `g3_pica.c` (citro3d stubbed), `g3_raster.c`, `settings.c`
  and `config.c` for both games, no new errors against main; `check_style.py` clean. No devkitARM here, so no full
  build or emulator run.
- To check on hardware: slider up on a route with this on. The window line should count nearly every slider-up
  frame as one pass, `[G3THR]` worker busy should drop toward the slider-down figure, and the picture in each eye
  should look the same as with it off.
## Sharp text reuse (claude/project-thread-sm39kp-inkreuse)

- Symptom (build 117 log, zone 443 = Floccesy Town Pokémon Center): 17-21 fps even with the slider down. Two
  causes: about 2,600 visible triangles per scene frame (routes ~250-290), so the 3D worker is busy ~21 ms a frame,
  and `[PRES2] compose split main=` at 2,230-6,025 us with 2D draw split runs on nearly every present (routes:
  main about 3, runs 0) while GPUC says the frames were GPU-composed.
- Cause of the second: with sharp text up (`s_gcTopText`), `PbW2_ComposeMainScreen` runs an ink-only
  `compose_engine` of the whole main engine on the CPU at every present (about 40 a second) to fill `topInk`,
  even when nothing on the 2D layers changed. The main compose cache (`s_mainCache`) does not cover it.
- Fix, setting `text_reuse` (SYSTEM "Sharp text reuse (exp.)", off by default, applies at once): `ink_pass_cached`
  in `ds2d_compose.c` snapshots the same inputs the main cache uses (`main_inputs`, now shared through
  `ComposeCache`, `same_cache_inputs`, `snapshot_inputs`) plus the text revision and a serial that every main
  `compose_engine` bumps, and reuses the last pixels and ink when all match. Inputs are checked again after the
  draw; three misses in a row pause the cache for six passes.
- Off: the ink pass draws every time, as before. The main compose cache behaves as before (refactor only). New
  PRES line every 240 ink passes: "sharp text over the GPU top: N passes, N reused, N drawn".
- Not fixed: the Pokémon Center's 3D load. The worker's per-triangle emit does several float divisions per vertex;
  a cheaper path for dense scenes is a possible next step.
- To check on hardware: in a Pokémon Center with a menu up, the PRES line should show most passes reused and
  `compose split main=` should fall to a few microseconds.
## 3D frame draw timing and faster triangle setup (claude/project-thread-sm39kp-triemit)

- Symptom (build 117 log, zone 443 = Floccesy Town Pokémon Center): `[PERF2] main-loop ... render=` 9.9-14.3 ms
  against 2.5-7.7 ms on routes, while `[G3THR] waits frame` averaged 3.9 ms a frame there and 2.3-5.7 ms on routes,
  and `worker busy` was about 20 ms a frame everywhere. `[PERF2] gx per frame ... gpu=` was 1,160-1,256 against
  250-290 on routes. So the extra time is the game thread's own GPU draw of a frame with about 5x the triangles:
  `publish_swap` -> `render_with_pica` -> `render_eye_with_pica` runs on the game thread after the VBlank wait.
- Measurement: `render_with_pica` and `render_eye_with_pica` read the system tick at each part's edge and add a
  drawn frame to `s_drawProf`. Every 240 drawn frames: `[PERF] 3D frame draw on the game thread, N frames: T
  triangles avg, X us a frame = setup + textures + triangle walk + finish`. Setup is material binding, the reuse
  check and W-buffer scan; textures is the upload batch; the walk includes the 60 fps in-between walk; finish is
  the clear colour, compositor arming and `PbW2_PicaFinish` (or the pair stage).
- Setting `gpu_walk_fast` (SYSTEM "Faster triangle setup (exp.)", off by default, applies at the next eye): the
  walk's vertex build uses `2/width`, `2/HEIGHT` and `1/31` computed once an eye instead of dividing per vertex;
  1/W stays a division. A host check of 6 million values: 27% differ in the last bit of a 32-bit float, 0.7% after
  rounding to the GPU's 24-bit floats (by one step of 1/65536). A rare triangle edge pixel can differ.
- Off: the walk is as before. New with it off too: the timing (a few tick reads a frame) and the `[PERF]` line.
- To check on hardware: the `[PERF] 3D frame draw` line in a Pokémon Center with the setting off and on; if the
  triangle walk is small, the cost is elsewhere in the line's parts.

## Faster 3D slider (claude/project-thread-sm39kp-stereo)

- Symptom (build 116 log, 3D slider up in the field): the `[G3THR]` hand-off line counted frames "on the old path
  for the 3D slider", map draw went from ~3 ms to 14-18 ms, the game waited on the 3D worker's frame 733 times in
  600 frames (8.3 s), and most game ticks ran two or more VBlanks late. `record/replay active` never appeared in
  any log: no frame was ever replayed.
- Cause: present.c arms `g3_replay.c` whenever the slider is up, and the recorder records every frame. Only a
  synchronous, CPU-drawn, non-reused, non-capture publish can be replayed (`g3_raster.c`, `replayEligible`); with
  GPU geometry on, field frames are GPU frames. While a frame records, `g3_intercept.c` keeps the 3D hand-off off
  (`hand_active`) and does not queue the swap (`defer_queue_swap`), so the game thread waits for the worker.
- Fix, setting `stereo_fast` (SYSTEM "Faster 3D slider (exp.)", off by default, applies at once): `NotePublish`
  remembers whether the last publish was replay-eligible, and `FrameSwapped` opens the next recording only if it
  was. After a GPU publish nothing records until a CPU publish; that first CPU frame shows its right eye by the
  reprojection every GPU frame already uses, and the frames after it record and replay as before.
- Off: exactly the old behaviour. The `[G3THR]` hand-off line now ends with "N slider frames not recorded".
- Host tests: `n3ds/tests/stereo_fast.c` (the gate, off and on) and `n3ds/tests/g3_handoff.c` (stub added) both pass.
- To check on hardware: slider up on a route with `g3_handoff` and `stereo_fast` on; the old-path count should
  fall to about 0 and `[PERF] map draw` should stay near the slider-down figure.

## Build fix for main.c after PRs 108-112 (claude/project-thread-sm39kp-buildfix)

- Symptom: the Builder stopped at `game-objects` with game 1217/1218 for both games and
  `build/n3ds/<game>/obj/src/system/game_main.o` missing (that is `src/system/main.c`).
- Cause: PR 109 made `src/system/main.c` call `PbW2_G3QueueFast()` for the `[PERF] map draw 4 s` line, but
  `n3ds/nitro/g3_intercept.h` declared it inside `#if defined(PBW2_LINK_GAME)`. `scripts/n3ds_game_objects.py`
  compiles the game's C without `PBW2_LINK_GAME`, so GCC 14 refused the implicit declaration. The cloud clang
  checks compiled with the n3ds flags, which define it, so they missed this.
- Fix: the declaration moved above the block. The definition in `g3_intercept.c` stays where it was; game
  objects are linked only into the `PBW2_LINK_GAME` build.
- Check for successors: compile any `src/` file you change with the game-objects flags (no `PBW2_LINK_GAME`,
  `-std=c99`, the include list from `n3ds_game_objects.py`), not only the n3ds ones.

## Core layout for field stutter (claude/project-thread-sm39kp)

2026-12-12. The owner's build 110 log (commit 0a36fdafd, stock config,
verbose, several hours of play) showed routes at 24-29 fps with about 1,100
`[SPIKE]` frames of 50 ms or more. In those frames the work was the same as
in normal ones (same 3D command counts, no SD fills, no LZ, ~1 KiB VRAM, 3D
worker waits ~0), but the game thread took 2-3 times as long: median spike
update 17-21 ms and map draw 16-19 ms against 4 ms and 3 ms normally. The
boot probe in the same log says why the game's own core is the suspect: core
3, where the game thread has always run, is ~15% slower than cores 0 and 2
on the same jobs and loses 18.6 ms of every 200 ms (73 gaps, longest 1.9 ms)
to other threads at priority 0x30; cores 0 and 2 lose nothing. Core 3 is
shared with the 3DS system. SoulSilver runs its game on core 0.

Setting `core_layout` (SYSTEM "Core layout (exp.)", default **0 CLASSIC**,
takes effect at next launch; `n3ds/source/workers.c`):
- CLASSIC (0): unchanged. Game thread core 3; 3D worker and every helper
  (audio, io, prefetch, compose, rowsplit, readback, texconv2) core 2;
  texconv0 and netcheck core 0.
- GAME CORE 2 (1): the game thread runs alone on core 2 (falls back to core 3
  if refused). The 3D worker (`g3`, 0x31) moves to core 0, below the present
  loop, which sleeps in `gspWaitForVBlank`. Audio, io, prefetch, compose,
  rowsplit, readback and the first texture lane (named `texconv3`) move to
  core 3. Under `PBW2_N3DS` the DS sound thread runs inline, and only the
  network libraries create real DS OS threads (core 0, 0x31-0x3F), so
  nothing offline competes with the 3D worker on core 0.
- `Workers_GameCore` / `Workers_HelperCore` / `Workers_G3Core` read the key
  once (first call is `PbW2_SpeedCheck` in `main()`, after `Settings_Init`).
  Every worker creation site asks them instead of a literal core.
- Locks between the moved threads are LightLocks (build 98), so they are
  safe across cores; no thread assumes it shares a core with another.

Logs to compare CLASSIC against GAME CORE 2 (tag `PERF`, so quiet mode
keeps them):
- `[3DS] core layout ...: game thread core N, 3D worker core N, other helpers
  core N` once at boot, and `[3DS] worker ... on core N` for each worker.
- `[PERF] game ticks 4 s: A on time, B one VBlank late, C two or more late;
  longest X ms (game thread core N)` every 4 s from `LogFramePhases`
  (`src/system/main.c`): main-loop iterations by VBlanks taken (16.715 ms
  each, rounded). B and C are the stutter.
- `[PERF] GX swaps` fps; verbose only: `[PERF2] main-loop` update/render,
  `[SPIKE]` count, `[FPS60]` frames over 36 ms and resting.

Unknowns: whether core 3's steal hurts audio (0x20, highest there) or the
compose/readback helpers the game waits on; whether the 3D worker keeps up
on core 0 next to texconv0 and the present loop. If GAME CORE 2 proves
better on hardware, the owner can make it the default.

## 3D queue fast path for map drawing (claude/project-thread-sm39kp-mapdraw)

2026-12-12, from the owner's build 110 log (hours on routes, 24-29 fps):
the field map's draw (`alt draw [map ...]` in `[PERF2] update split`)
took about 8 ms per drawn frame, and almost all of it was the GX decoder
recording about 8,200 records a frame for the 3D worker (`g3_thread`=2),
about 1 us per record on the game thread. Reading the queue code, every
record moved the queue's cache line between the two cores: `s_qHead`,
`s_qPub` and `s_qTail` shared one line, the game thread wrote the head
and read the tail (with a barrier) on every record, the worker wrote the
tail (with a barrier) after every record and polled the published head
while idle, and `PbW2_G3Prof` mixed decoder-written and raster-written
counters on the same lines.

What changed (`n3ds/nitro/g3_intercept.c`, `btl_prof.h`):

- Always (layout only, no behaviour change): the counters are `s_q.head`
  (+ `tailSeen`), `s_q.pub` and `s_q.tail` (+ the worker's `busyUs`),
  each on its own 64-byte line; the runner's matrices `s_run` are on
  lines of their own; `PbW2_G3ProfCounters` is regrouped by writer, the
  rasterizer's counters starting on their own line (all access is by
  field name; struct copies still work).
- Setting `g3_queue_fast` (SYSTEM "3D queue fast path (exp.)", default
  0, read live): `defer_reserve` reads `s_q.tail` only when the free space
  last seen (`tailSeen`, which only lags) is too small; `defer_run_until`
  publishes the tail every `DEFER_TAIL_BATCH` (2048) words and at the end
  of the run, which is all `defer_wait_empty` waits for; the per-vertex
  VRAMCNT check reads 0x240 and 0x244 as two words (0x247 WRAMCNT masked)
  instead of seven byte reads and a `memcmp`. Records, order and payloads
  are identical, so the picture is the same. Off runs the old code.
- New quiet-mode line every 4 s (`src/system/main.c`):
  `[PERF] map draw 4 s: N draws, avg X ms, worst Y ms; 3D commands C per
  draw, Z ns each on the game thread (3D queue fast path on|off)`.
  Compare a stretch of the same route with the setting off and on.

Not built in the cloud (no devkitARM); syntax-checked with clang for
ARM, and the queue logic was stress-tested in a host model
(producer/consumer threads, wrap and full queue, fast path toggled every
round). Unmeasured on hardware: the gain is a guess until the owner's
log shows the `[PERF] map draw` line both ways. Separate from PR 108
(`core_layout`); both touch `settings.c`, `config.c` and these docs, so
whichever merges second needs a small conflict fix.

## Bigger texture cache (claude/project-thread-sm39kp-texcache)

2026-12-12, from the owner's build 110 log (hours on routes): every 4 s
window uploaded 350-385 textures to the PICA cache and evicted exactly as
many, with the cache at about 2.2 MiB of its 16 MiB budget. Every one of
the 1024 slots was live, average texture about 2 KiB: slot-bound, the
same picture the 256-slot cache showed before it was raised to 1024. The
cache key (`texture_cache_key` in `g3_raster.c`) carries VRAM write
stamps (`revision[0..3]`) as well as FNV hashes of the texel and palette
bytes (`revision[4..5]`), so a texture whose VRAM is rewritten -- even
with bytes it showed before, as animated tiles do -- gets a new key and
is converted again. Uploads are about 0.4 ms of conversion per 3D frame
plus a linear alloc/free each.

Setting `tex_cache_plus` (SYSTEM "Bigger texture cache (exp.)", off by
default), in `n3ds/nitro/g3_pica.c`:

- Off: 1024 slots (`PICA_TEXTURE_SLOTS_STOCK`), the slot hint and scans,
  the full key -- the same slots chosen as before. The arrays are sized
  for 4096 (`PICA_TEXTURE_SLOTS`), about 0.5 MiB more BSS.
- On: 4096 slots; lookups go through a hash index (`s_texBucket`, top
  12 bits of the tag, chained through `s_texChain`), the lowest free
  slot comes from a used-slot bitmap, and the least recently used
  texture is the tail of a list ordered by last use (hits and uploads
  move a slot to the head, so a pinned tail means all are pinned). The
  key drops the write stamps and keeps the content hashes, param,
  palette and bank mapping. The risk: two different pictures at the
  same address, format and palette whose 32-bit texel (and palette)
  hashes collide would share one cached texture.
- Switching is applied at the next `PbW2_PicaBegin`: fence, evict all,
  reset the index (`tex_plus_switch`, logged as `[GPU] bigger texture
  cache: on/off`). One frame converts every texture again.
- Both modes log `[GPU] texture misses this window`: misses, how many
  were the same picture still cached under an older VRAM write (hits
  with it on), and how many were textures evicted lately (a 512-entry
  ring of content tags; hits with more slots). Compare a walk off and on
  with the `uploads this window` line.
- A host model of the index (hash, bitmap, list against brute-force
  scans, both modes, pinned overflow) passed; not yet run on hardware.
- `MAX_ROWS` in `settings.c` is 40 (was 32) so the SYSTEM tab has room
  for this and the other open setting PRs.

## Fewer 3D waits on VRAM writes (claude/project-thread-sm39kp-vramwait)

2026-12-12, from the owner's build 110 log (hours on routes, `g3_thread`
ON): the game thread's waits for the g3 worker are almost all `raster`
drains, about 2 a frame, 0.63 ms a frame at the median of the 1,378
`[G3THR]` windows, 1.8 ms at the 90th percentile and 7.7 ms at the 99th;
`frame` and `begin` waits are near zero. A raster drain comes from
`PbW2_G3RasterBeforeLcdcWrite`, which every VRAM DMA copy, fill and
`MI_` copy calls before writing (`vram_dma.c`, `mi_host.c`), so records
queued before the write run on the bytes that were there when they were
recorded. That is only needed for bytes a queued record can read.

Host VRAM is flat: BG and OBJ memory (`s_bg`), palettes and OAM are
separate arrays from the LCDC banks A-I (`s_lcdc`), and the 3D reads
only the LCDC banks (textures and texture palettes, the clear image).
`PbW2_VramLcdcBankMask` is 0 for a write outside banks A-G.

- Setting `g3_vram_skip` (SYSTEM "Fewer 3D waits (exp.)", off by
  default). `PbW2_G3DeferVramWrite(banks)` in `g3_intercept.c`, called
  first by `PbW2_G3RasterBeforeLcdcWrite`: with records queued, on the
  recording thread, it returns true (no drain) when the write's banks
  miss `s_deferTexBanks` and the live VRAMCNT's 3D banks.
- `s_deferTexBanks` is set in `defer_reserve` when the queue goes from
  clean to dirty (the worker is idle then) to the raster's GPU frame
  source banks (`PbW2_G3RasterGpuSourceBanks`) and the live VRAMCNT's
  3D banks (MST 3 with the enable bit: texture image A-D, texture
  palette E-G), then widened by each VRAMCNT record's and each BEGIN
  register record's 3D banks. It only grows until the next drain.
- The CPU-replay check after the drain (`s_gpuSourceBanks & banks`)
  cannot fire for a skipped write: the GPU frame's source banks are in
  `s_deferTexBanks`.
- Off: every write drains, as before; only the counting runs.
- `[G3THR] 600 frames: VRAM writes with 3D queued: N to 2D memory, N
  to banks the 3D does not use, N to 3D texture banks (waited); N went
  ahead without waiting`. With the setting off, the first two counts
  are the writes it would skip; compare the `raster` wait in the line
  above it with the setting on and off.
- Risk: a write that the 3D does read but the mask misses would show
  old or new texture bytes for one frame. The masks cover every 3D
  bank mapping the queue saw; turn the setting off if a 3D texture
  flickers.

## 3D hand-off to the worker (claude/project-thread-sm39kp-handoff)

2026-12-13, from the owner's build 110 log (hours on routes, `g3_thread`
ON): with the worker on, the game thread still decodes every 3D command
and records it with its inputs, about 8 ms of a field frame's ticks
(about 18 FIFO sends, 14k words) on the game core, while the worker is
busy about 14 ms. The game thread only needs the matrix state for itself
(`G3X_GetClipMtx`, `G3X_GetVectorMtx`, the box test's GXSTAT answer).

- Setting `g3_handoff` (SYSTEM "3D hand-off (exp.)", off by default,
  live). Active only with `g3_thread` ON (mode 2), and not while stereo
  replay records or replays a frame (`s_recActive`, `s_replaying`): the
  replay re-runs recorded commands on the game thread's state.
- Game thread (`hand_fifo`, `hand_command` in `g3_intercept.c`): runs
  only the matrix commands (0x10-0x1c) and BOX_TEST through
  `g3_command_impl`; a FIFO send goes to the queue as `DEFER_HFIFO`
  blocks of whole packets (at most 8,192 words), with the VRAMCNT and
  frame register records before the block when it has a vertex or a
  BEGIN; a direct command goes as `DEFER_HCMD`. A packet with
  SWAP_BUFFERS, or a BEGIN while a swap is held, goes through
  `PbW2_G3Command` as before; a packet a send ends inside of finishes
  through `PbW2_G3FifoWord` (counted as split).
- Runner: keeps its own `InterceptState` (`s_hand`) and runs every
  command on it (`hand_run_command`, the matrix arithmetic of
  `g3_command_impl` without the clip cache; the clip matrix is
  `MTX_Concat44(position, projection)` on the first vertex after a
  change, as `G3X_GetClipMtx` builds it).
- Staying in step: `DEFER_HSYNC` copies the game thread's state into
  `s_hand` whenever they may differ (first record, after the old path
  ran a matrix command, after a replay's state restore, after init).
  Every 32 hand-off records `DEFER_HCHECK` sends the game thread's four
  matrices, mode and depth; a difference is counted and the next record
  resends the state.
- Off: the old path, unchanged; only the frame counter for the log line
  runs.
- `[G3THR] 600 frames: 3D hand-off on|off: N FIFO blocks (N words) and
  N single commands handed over; N state copies, N checks, N mismatches;
  N packets split across sends; N frames on the old path for the 3D
  slider`. Mismatches should be 0. Compare the `[PERF2]` gx and
  `[SPIKE]` lines with the setting off and on; `[PERF2]`'s fifo and
  command counters only count the old path.
- Host test `n3ds/tests/g3_handoff.c` (build line in its header): the
  real intercept with a real worker thread, a random field-like stream
  (FIFO sends with split packets, swaps and held-swap BEGINs inside
  sends, direct commands, box tests, VRAMCNT and register changes, swap
  windows, recorded and replayed frames) run with the hand-off off, on
  and switched at random; every rasterizer call (opcode, arguments,
  matrices read, VRAMCNT and frame registers in force) and every game
  thread read must match. 20 seeds of 400 frames match with 0
  mismatches; a one-character bug in the runner's PUSH is caught. On
  the PC the game thread spent about a third of the time per FIFO word.
  A third argument `fast` runs every case with the 3D queue fast path
  (`g3_queue_fast`) on too; after merging with PRs 108-111 both ways
  match on 20 seeds.
- Risk: a 3D command whose result the game reads back that the game
  thread no longer runs: none known. POS_TEST and VEC_TEST already ran
  on the worker before this.

## Stock defaults = the owner's config (claude/project-thread-c7nemg)

2026-12-09, for the public release (the port now has a Reddit page): the
owner asked that a fresh install be playable as he plays it, so
`kCfgDefaults` (`n3ds/source/config.c`) now ships his everyday
`config.txt`. Newly on: `lcd_fit`, `sharp_pixels`, `gpu_no_edges`,
`stereo_parallax`, `stereo_2d`=2 (was already seeded), `gpu_compose_stereo`,
`gpu_compose_stereo_blend`, `gpu_compose_bright`, `g3_thread`=2 (ON),
`fps60`, `audio_mixer`, `audio_driver`=1 (ORIGINAL), `audio_loudness`=1
(CLEAN), `audio_ds_voices`, `follower`, `wild_vis`=2 (WILD + TOWNS),
`cstick_mode`=1 (D-pad), `catch_overlay`, `hunt_counter`, `hunt_stats`,
`zone_prefetch`, `boot_prefetch`, `battery_warn`, `net_check`. Unchanged:
`top_fit` 0, `battle60` 0, `gpu_fog` 1, `cgear_radio` 1, `gpu_present` 0,
`zlzr_mode` 0, the text and auto-run options 0. Keys that were missing
from the table (`stereo_parallax`, `stereo_2d`, `follower`, `wild_vis`,
`zone_prefetch`, `boot_prefetch`) are in it now, and every caller's
fallback literal was changed to the same value, so code, table and menu
agree. A key already in a player's `config.txt` keeps its value.

## Settings menu "??" for é (grok/menu-e-acute)

The Settings card (L+R+Y) draws labels with native game glyphs when
`sharp_menu_text` is on (the default). Game fonts are Unicode (é is
U+00E9) but the card walked each label as raw UTF-8 bytes and only
cached ASCII 32-126, mapping every other byte to '?'. "Pokémon" is
`… 6B C3 A9 6D …`, so the PLAY / LOOK rows showed "Pok??mon". The same
would have happened for any non-ASCII label; the current strings also
use the em dash '—'. In-game menus, battle and overworld text were
never this bug: they already pass 16-bit charcodes to GFL_FontGetGlyph.
`sharp_text` (game text sharpness) is untouched, including the off path.
`sharp_menu_text` off is also unchanged (8x8 console font, still
byte-wise).

Fix (n3ds/source/settings.c only): decode UTF-8 to Unicode, cache ASCII,
the Latin-1 supplement (é, ñ, …) and a few extras (—, –, …, ♂, ♀) on
the game thread, and wrap descriptions on whole characters.

## 60 fps battles (claude/project-thread-m81w2z)

The user asked for full 60 fps battles, "i did notice when i attack and a 3d
move shows up it already jumps to 60". Finding: a battle is a 60-tick mode on
the DS. The field turns on the game's 30 fps mode (`fieldmap.c`
`GameData_Set30FPSMode(TRUE)`) and turns it off when it unloads; the battle
proc (`BtlMain_ProcMain`, `BtlvCore_Update`, `BtlvEffect_Main`) then runs once
per VBlank, logic and 3D draw together. On the 3DS one battle tick costs more
than 16.7 ms (build 107 log, 2026-12-08: `[PERF] battle phases` 8.7-14.4 ms
avg, `drawstage` 5.3-12.4 ms of it; `GX swaps` 23-30 fps, 120 battle frames per
~4 s), so the battle misses every other VBlank and plays at about 25-30 ticks
a second, slower than a DS. The jump to 60 during some moves is the port
keeping up for a moment, not a mode the game switches to. In-between pictures
alone would only smooth a battle that still plays at half speed.

Setting `battle60` (SYSTEM "60 fps battles (exp.)", default **off**, live):
- `n3ds/source/battle60.c`: `PbW2_Battle60SkipDraw`, called once per battle
  tick from `BtlvEffect_Main` after the 2D sprites. With the setting on, every
  second tick skips the 3D draw (stage, field, Pokémon, particle draw) and the
  swap request; the particles still update (`Particle_UpdateAll`, the update
  half of `Particle_DrawAndUpdateAll`). Logic, effect script, sprite
  animation, palette fades, gauges and 2D run every tick. The draw calls change
  no game state (checked: `BtlvStage_Draw`, `BtlvField_Draw`, `MCSSSys_Draw`
  read state only; nothing else in battle issues 3D commands), so battle logic,
  RNG, link battles, recordings and saves are as before. `[BTL60]` every 8 s:
  battle ticks/s (target 60), 3D draws/s, ticks over 20 ms.
- `fps60.c`: settings are now bits (field `fps60`, battle `battle60`);
  `PbW2_Fps60Prepare` takes the frame's scene (`PBW2_G3_SCENE_*`), so battle
  frames at the 30-a-second 3D cadence get the same in-between picture where
  the GPU compositor carries them. A scene change drops the step-down history
  and the previous frame's runs. Vertices are recorded only for a scene whose
  setting is on. `[FPS60]` names the last scene.
- Host test `n3ds/tests/fps60_host.c` adds battle-scene cases; passes.

Unknowns for the hardware log: whether a draw tick (logic + 3D draw) plus the
previous frame's render fits one refresh (`[BTL60]` ticks/s says); how often
battle frames are GPU-composed (`[FPS60] not GPU-composed`); pairing of the
Pokémon sprite quads and particles (wrong pairs show for one refresh). The
2D layers of the in-between refresh are the draw tick's (as in the field).

## Overworld Pokémon spawn on their own (claude/project-thread-ps6j40)

The user said the wild Pokémon "dont pop up unless im in the grass moving and
not just spawning like soulsilver does", and "i want it the same as my
soulsilver port". Before this change, a wild Pokémon only reached the map
when a step in the grass rolled the game's own encounter
(`PbW2_WildPlaceEncounter`). `ambient_spawn` in n3ds/source/field_wild.c now
works like SoulSilver's hook 0110:

- When it runs: every 90-150 frames, and 60 frames after a map change.
  `wild_vis` must be WILD or WILD + TOWNS, and the zone's encounters must be
  active. It does not run during a pair walk.
- How many: 1 + (grass, dark-grass and water tiles in the 17x13 view) / 20,
  with a cap of 5. One of the 6 slots stays free for a step encounter.
  SoulSilver uses the same formula.
- Where: a random tile within ±8 x ±6 of the player, 4-10 tiles away.
  `can_stand` must pass: same zone, no NPC, no warp, no other wild one, and
  within 8 units of the player's height.
- Which Pokémon: the zone's own table for that tile type (grass, dark grass or
  surf), rolled by the game's `FieldEncount_GenWilds` and
  `FieldEncount_CreateWildPkm`. Slot rates, season, swarms, Repel, lead
  abilities and the Shiny Charm all apply. If that species is already out, it
  re-rolls up to 4 times. These rolls draw the game's RNG (GFL_RandomLC/Alt),
  the same draws a grass step makes. The rest of this file does not touch the
  game's RNG.
- After it spawns: walking into it starts its battle, and a dark-grass one
  keeps the dark-grass flag. Walking 12+ tiles away lets it go.
- Steps in the grass: they still roll the normal encounters, and those still
  show up on the map.

Roamers, N's Pokémon and fishing never come from the ambient spawner.

Follow-up, same branch:

- SETTINGS > PLAY "Overworld count" (`wild_vis_count`) is SoulSilver's
  wild_vis_count. AUTO (default) is the area formula. 1-5 caps the count
  lower than that.
- In rain, a thunderstorm or gusty rain the cap halves, rounded up. In
  SoulSilver (0218), most of them take shelter in the rain.
- SoulSilver's "only visible battle" (`wild_vis_replace`) is not ported. It
  turns off step encounters, which the must-not-copy list forbids ("no
  encounter removal", docs/perf/grok-gap-audit.md).

## Overworld Pokémon closer to SoulSilver (grok/follower-ss)

The user: the overworld Pokémon "are not quite as matching soulsilver as i would
like". The SoulSilver New 3DS port (hooks 0110-0304) is the reference. Setting
unchanged: SETTINGS "Overworld Pokémon" (`wild_vis`: OFF / WILD / WILD + TOWNS).
OFF returns before any of this runs. Port RAM only: no game call changes, no
game RNG draw, no save write. The ambient generator is still its own LCG, now
also mixed with the console clock on every zone entry (was a fixed seed, so a
reloaded save replayed the same spawns and moods).

Gap list, SoulSilver vs this port, and what this PR does:

| SoulSilver behaviour | Here before | Now |
| --- | --- | --- |
| Soft ground shadow on land, none in grass or water (0111) | none | done (`PBW2_FSPR_SHADOW`) |
| Lower 30% hidden in tall grass (0110) | full sprite on top | done, when standing still (`PBW2_FSPR_GRASS`) |
| "!" and a hop when one notices you, cry (0111, 0218) | no signal | done; one shared cry cooldown |
| Notice range 3 tiles, +2 running or biking, -1 standing still (0218) | fixed 4 tiles on each wander roll | done (position-derived, no feed change for speed) |
| Naps wake for a loud player or when you are right there, startled hop, Zz (0218) | woke at 2 tiles, no mark | done |
| Sizes up your lead on notice: 25+ levels higher scares it off, 15+ half the time, 5+ weaker may come bold, same species comes curious (0301) | random temperament | done (movement only; needs the lead level, added to the feed) |
| Per-spawn pace quirks, unbothered ones stop and look around (0283) | one pace | done (steady, lazy, energetic, watchful) |
| Idle hops, water ones jump (Magikarp a lot), ambient calls (0218, 0282) | none | done (hops and calls; no ripples) |
| NPC walks onto a wild one: it steps aside or slips away (0281) | drawn through the NPC | done |
| Shiny sparkle and a cue (wild_vis_shiny) | none | sparkle, "!", hop and the follower hops; no chime, no extra shiny roll |
| Follower hops when a wild of its own species comes over or a shiny appears (0302) | none | done (`PbW2_FollowerCheer`) |
| Ones you ran from stay after the battle, others scatter (0111, 0281) | field unload clears all | left: the field is torn down for a battle and the sprite slots would need rebuilding; not testable without hardware |
| Solid wilds, A/bump/charge battle (0217) | step into one or press A | left: contact already works; charge would start a battle from the update path |
| Herds, young with a parent, tag-along, parades, rain shelter, dusk and dawn swaps, species lore (Abra, Diglett, Sudowoodo...), shooting stars, flyers, bug flyers, rustles, ripples, town schedules (0217-0304) | none | left: each is a separate feature; SoulSilver's tables are its own species and maps |
| Dark caves hide them until Flash (0220) | n/a | left: no Flash gate in B2W2 |

Followers (the "Following Pokémon" row): the render-only trail already follows
the same Platinum model SoulSilver uses (breadcrumb trail, ball pop, idle
respawn, ledge hops, talk reactions, gap push-back, draw-behind-player). The
real gaps are the sprite source (SoulSilver reads HGSS's own overworld sprites
from its ROM; B2W2 has native TPoke art plus the converted floor tier) and the
emote bubble art (SoulSilver `fuki_*`; here the hop language stands in).
`follower_items` (bag writes) is not ported on purpose.

Code: `n3ds/source/field_wild.c` (notice, quirks, step aside, track_player),
`n3ds/source/follower.c` (`PbW2_DrawFieldSpriteFx`, shadow, "!", Zz, sparkle,
grass crop, `PbW2_FollowerCheer`), `include/pbw2_follower_feed.h` +
`src/field/map/fieldmap.c` (`level` in the party snapshot).
Test: `make -C n3ds GAME=BLACK2 BUILD=build/wild-test test-field-wild` now also
checks facing, the hop arc and the walk/run/bike reading. Built only; not run.

Hardware checks: (1) a shadow under wilds on dirt, none in grass or water, and
no flicker or z-fighting with the ground; (2) wilds standing in tall grass look
sunk; (3) walking toward one: "!" and a hop at about 3 tiles, running notices
from 5; (4) a night nap shows Zz, tiptoe up vs run at it; (5) a much higher
level lead scares them off; (6) a wild never overlaps an NPC; (7) no stutter
when a cry plays; (8) `[WILD] ... noticed you` and `steps aside` lines.

## DS Protect answers like a genuine cart (grok/dsprot-genuine)

Before: `DSProt_CallRunChecks1-4` were void link stubs. Every call site
(GameSystem_Init x2, EventBattleCall_Callback x2, EventMapChangeCore_Callback
x2 through DSPROT_CHECKED_CALL) first checksums the first 37 words of the
function against `DSPROT_CHECKSUM`; a stub never matched, so each site took
its tamper callback. Effects on this port: a `get_mt` vblank task (2 MT draws
per vblank, never removed) at boot, one more per badge (`seed % 0x12af`),
two per battle (`seed % 0x1933`), and 2 x 4 KiB leaked from the GAMEEVENT heap
per map change. The vblank TCB pool holds 16, so a long session could fill it.

Now (`n3ds/nitro/dsprot_host.c`, always on, no setting): each stub is a fixed
38-word pattern. Words 0-1 jump through a literal at word 37 to
`PbW2_DSProtGenuineRun`; words 2-35 are nops; word 36 is solved so the
37-word checksum equals `DSPROT_CHECKSUM` (the literal is outside the
checksummed words, so loader relocation cannot change it; verified on the
built b2 and w2 ELFs). `PbW2_DSProtGenuineRun` is what the real
`DSProt_RunQueueMulti` does once its checks pass: it calls the "nop" callback
`DSProt_Callbacks[DSProt_NopIndex]` with the caller's arguments and returns
its result. `DSProt_Init` re-checks the four sums once and logs a kept
`[DSPROT]` error if one ever differs. Nothing else changed: the game's tamper
callbacks stay in the source and just never run.

Genuine results per call site (seed values are multiples of the later tests,
so no get_mt is ever added; checked arithmetically):
- game_system.c RunChecks2 -> Nop1 (child heap create/size/delete), RunChecks1
  -> Nop2 (returns arg0). Seed stays 0xc35ffb, `% 0x12af == 0`, no badge loop.
- event_battle.c RunChecks1 -> Nop1 (2 MT draws, as a real cart), RunChecks3
  -> Nop3 (none). Seed stays 0x13a1ab5, `% 0x1933 == 0`, no get_mt.
- event_mapchange.c RunChecks2/4 -> Nop (returns arg0), no heap leak.
- pokelist.c DSPROT_CHECKED_RUN (already host-direct) and
  `DSProt_CallRunChecks` (link_stubs.c) run the callback, as genuine.
- `DSProt_CallCrash` / lib/dsprot/src/dsprot_detect*.c are not linked.
RNG: the battle-return pair draws 2 MT at the end of a battle (Nop1) instead
of 4 (Tamper1 + Tamper3) plus 2 per vblank per get_mt task. Draws in the
battle-return event differ from earlier builds by design (the real cart's).

## Cave freeze (build 100): logging round, cause not pinned (grok/cave-freeze)

Report: walked into a cave, screen went black (not Flash darkness), game
froze. `[HANG] ... last seen in update; present loop alive (in
gspWaitForVBlank) ... TCB running=00000000 last=005771c8`, no `[PRES]`
lines, LCD fps 16 just before, and on exit the game side never parked.
- `005771c8` = `get_mt` (src/system/game_system.c) in a box build of main
  4ec899eeb9 (devkitARM gcc 16.1.0; may not match the patch-builder
  toolchain). It is a priority-0x7f vblank TCB, so it runs last in every
  vblank, and "last" only means vblank tasks ran. The DS Protect stubs
  can't pass their code checksum on this port, so the game's own tamper
  branch adds one at boot and two per battle (each skips 2 MT randoms per
  vblank). Each map change also leaks 2x4 KiB from the GAMEEVENT heap tail.
  That is retail behaviour. It is not fixed here because it changes
  RNG/heap logic; it needs the user's call. The vblank TCB pool is 16.
- "update" phase means no card read started since the loop top (FS_READ
  is only reset at the next loop top) and not in the vblank wait.
- #97 is not a likely regression: the two LightLocks are non-recursive,
  as the old spins were (re-entry would have hung both). Neither section
  takes the other lock. Neither is used from an interrupt (vblank tasks
  run on the game thread outside them). No section waits on a worker.
- Best suspects: a stop-in-place (`OS_Terminate` after a heap allocation
  failure, or `OS_ResetSystem`). Its `[OS]`/`[heap]` lines were
  quiet-dropped, and its sleep loop never parked, which matches "never
  parked in 2 s". Or a game-thread host wait / loop in the zone load.

Added (logging only; game logic, RNG, timing, save untouched):
- `os_stop_here`: Log_Error with the caller address, phase "stopped in
  place", and park-aware (exit parks).
- Heap allocation-failure lines are Log_Error.
- A second `[HANG] game thread detail:` line: the current/last GameEvent
  callback + state, the GameProc step, the zone, the host wait the game
  thread is in (g3 display lock, text tile lock, g3 queue drain, texture
  upload helper, readback split helper), and both LightLocks' value
  (1 free, -1 held, < -1 waiters) with the last owner's caller address.
- `[3DS] map change: zone A -> B` on every zone load.

## Move list freeze root cause: spinlocks on core 2 (build 98, grok/compose-hang)

The #95 watchdog caught the freeze on hardware. The game thread was stuck in
the vblank phase with TCB `0x005354b0`. A box build of main 43e9645b47
(devkitARM gcc 16.1.0) resolves that to `BtlvEffect_VBlankTask`
(btlv_effect.c). The box toolchain may not match the patch-builder exactly,
but the TCB table entry fits. Its OAM/palette DMA goes `GXi_DmaCopy ->
PbW2_TryDmaCopy32 -> PbW2_G3RasterBeforeLcdcWrite -> PbW2_G3DeferDrain`, which
waits for the g3 worker (core 2, prio 0x31) to empty its queue. The present
loop was stuck inside GxShim_Present.

Root cause: two locks were bare `__atomic_test_and_set` spins shared by
threads on the same core:
- `game_text.c` `s_vramLock` (sharp-text tile rows): taken by the compose
  worker (core 2, 0x30, sub screen = move list text) and the row-split
  helper (core 2, 0x2C, top screen bands), plus the game thread and gc_atlas.
- `g3_raster.c` `s_displayLock` (published 3D frame): taken by the g3
  worker (core 2, 0x31) in publish and by the compose worker for the
  stereo right eye (`PbW2_G3RasterCompositeStereo`).

The 3DS kernel never runs a lower-priority thread while a higher one on the
same core can run. So a higher-priority core-2 thread spinning on a lock
that a lower one held spun forever. Then the present loop waited forever on
the job/band (`U64_MAX`), and the game thread waited forever on the starved
g3 queue. The move list opening means a burst of new sharp text on the
sub screen while the top screen is split, which is the s_vramLock window.
Stereo on (including the slider-down "3D turns on by itself" report,
investigated separately) adds the s_displayLock window: right eye on the
worker vs g3 worker publish. `gfxSet3D` itself takes no lock, so a stereo
flip mid-frame is not a deadlock by itself.

Fix: both locks are libctru `LightLock`s (waiters sleep in the kernel, so the
holder gets its core back). No other bare spin-waits remain in n3ds/ or src/.
Guard: `ComposeJob_Join` and `RowSplit_Run` now wait at most 150 ms + 2 s /
2 s. On expiry they log `[PRES] ... stuck for 2 s` (Log_Error, kept in quiet
mode), present what is there and go serial for the rest of the session.
Game logic, timing, RNG and save are untouched, and no GPU command-list
hand-off changed. Verified by building b2 and w2 only (no emulator runs, per
the user's rule).

## 3D turning on with the slider down (build 98 report)

Owner report: "the 3D kept turning on when the slider was down". The build 98 log has no stereo evidence either way: hardware builds log in quiet mode, which dropped the `[GX] stereo on/off` line, and `[PRES2]` is verbose-only. So this is a code review, not a log finding.

Cause (`n3ds/source/present.c`, `GxShim_Present`): stereo was `osGet3DSliderState() > 0.0f` with no deadzone. The slider's lowest position can read a few percent on hardware, and that was enough to call `gfxSet3D(true)` and start the right-eye path. A second bug: a present with no top screen (bottom-only) read the slider as 0, so with the slider really up it turned stereo off and then on again at the next top present (`gfxSet3D`, depth publish and the GX recorder arm all toggled).

Fix: `stereo_slider()`. On needs the slider at 0.08 or above for 3 presents in a row; off is immediate at 0.03 or below (hysteresis); the strength is re-mapped from that deadzone so the picture doesn't jump; a bottom-only present holds the state. Slider down is the flat mono path as before. New quiet-mode log line `[STEREO] on|off slider=0.xxx`, at most 8 per 10 s window (a count of dropped ones is appended). `log.c` keeps the `STEREO` tag in quiet mode. Game logic, timing and saves untouched.

Test: slider fully down (and nudged to the lowest notch) in the field and in battle: no 3D, no `[STEREO] on` line. Raise it: one `[STEREO] on`, depth as before. Lower it: one `[STEREO] off`. Build checked with b2 and w2 compiling, 0 warnings; not run in the emulator.

## Battle move list hard hang (build 96 Yanma report) + hang/crash watchdog

Hardware log (build 96, Overworld Pokémon Yanma, touched into battle):
FIGHT opened the move list, `[BTL] input screen=2` reached `busy=0
subTasks=0`, one PERF block followed, then log.txt just ends (no apt, no
exit). The #93 stall guard never fired (it only watches a closed gate).
Root cause NOT found yet:
- Emulator: the same path (a contact-started wild battle from this save,
  FIGHT, move list, pick a move, second turn's move list) works.
- `field_wild.c` contact setup matches the normal encounter path
  (`BtlSetup_SetWildNormal`, same heap, flags copied, PartyPkm copied by
  value). #93's new code only runs when the gate is closed or a TCB is
  missing; nothing in it loops.
- The log can't tell a game-thread wedge, a crash, a GPU/system hang, or
  a soft-lock where the user powered off within ~10 s (the io drip
  interval) apart. Hence this round is diagnostics.

Added (`n3ds/source/hang_watch.c`, logging only; game logic, RNG, timing
and save untouched):
- io worker (core 2) watchdog: no finished game frame for 6 s →
  `[HANG] game thread: ...` (Log_Error, flushed at once) with the game
  phase, the present loop's phase, the battle lower-screen gate, battle
  input polls, and the innermost/last TCB task address (resolve with
  `arm-none-eabi-addr2line -f -e black2_3ds.elf 0x...` from the same
  commit's build). Present loop stuck 6 s → `[HANG] present loop ...`.
  `HANG over` if it resumes. Paused in HOME/sleep, stopped at exit and
  soft reset.
- libctru exception handler on the main, game and io threads (main's is
  the default for the rest): a data/prefetch abort or undefined
  instruction logs `[CRASH] <thread>: <type> at pc= lr= sp= far= ...` plus
  8 stack words, instead of a silent freeze.
- `tcb.c`: breadcrumb of the running task; a task list that never
  returns to its head (cycle) logs `[HANG] TCB task list ...` and ends that
  update instead of spinning forever (only reachable on a corrupt list).
- `btlv_input.c`: `[BTL] input deaf: ...` once per screen when command /
  move / target select has its gate open and 6 A/B/touch presses get no
  answer; `polls since open=0` means the battle stopped reading the screen.

Verified in Azahar with a local-only forced spin (not committed): the
`[HANG]` line was written and flushed 6 s after the freeze.

To check on hardware: battles as usual (overworld wild and normal grass).
If it freezes, wait 15 s before powering off, then send log.txt: look for
`[HANG]`, `[CRASH]` or `input deaf`.

## Battle command select stall in weather (build 95 Audino report)

Hardware log (build 95, shaking-grass Audino): command select took no input.
`[BTL] input` sat at `busy=1 subTasks=1 fadeMask=0x0` for the rest of the run.
Every earlier hardware log opens command select with `subTasks=0` and goes
2→1→0. This one opened with `subTasks=1`. That extra count is the weather
icon slide (`BtlvInput_CreateBallSlideActors`, `ballSlide` = the battle's
weather), so this was the first logged battle with weather on the field.
The two VBlank animations finished (3→2→1). The count that never cleared
belongs to the weather slide, or to a counted animation whose TCB could not
be created (a NULL TCB is counted but never ends). The log can't tell those
two apart. Overworld Pokémon is not involved: shaking grass doesn't go
through that path.

Fix (`btlv_input.c`, PBW2_N3DS only; lower-screen bookkeeping, battle state,
RNG and timing untouched):
- A counted animation with no TCB is not counted. It jumps to its end state
  and logs `[BTL] input <anim>: no free ... TCB`.
- The weather slide ends at `x <= 224` instead of `== 224`. That's the same
  10 frames on a normal run.
- Stall guard: if a screen change waits on the count with no fade running for
  60 frames, it logs `[BTL] input stall: ... tasks=[...] slideX=.. inputTcb=..
  vblankTcb=..`. At 90 frames it ends the counted animations still
  registered, each at its end state, drops any count no task backs, and logs
  `stall recovered`.
- `[BTL] input weather slide start index=N tcb=1` is logged once per command
  screen in weather.
- `GFL_TCBMgrGetUsedCount/GetCapacity` were added to tcb.c (port-only, for
  the log).

To check: start a battle in rain or sandstorm (or anywhere with field
weather). Commands should work. If a stall line shows up, send log.txt: the
task list names which animation hung.

## Original sound driver: setting audio_driver (branch grok/original-sound-driver)

**What it is.** SYSTEM "Sound driver (exp.)": PORT (default, unchanged) or ORIGINAL. ORIGINAL plays sequences (music and sound effects) with the real Nitro sound code instead of seq_player.c. It is read once at audio start, so it takes effect at next launch. The save format is not touched; game logic and frame timing do not change (the driver runs on the audio worker, and the game only posts commands and reads status, as on the DS).

**What the decomp has.** pokebw2 has the ARM9 side only: NitroSDK `lib/nitro/src/snd` (commands, shared work, bank and wave-arc linking) and NitroSystem `lib/nnsys/src/snd` (NNS player, archive player, fader, seq data). The ARM7 driver is only machine code in this game. The same NitroSDK ARM7 driver is decompiled to C by pret/pokediamond (`arm7/lib/src/SND_*.c`), so that is vendored in `n3ds/nitro/snd7/` (see its README and THIRD_PARTY.md). No code from any other port of this game was looked at.

**Path in ORIGINAL.** game -> ld `--wrap` dispatchers in `nitro/snd_driver7.c` -> the decomp's own NNS player, archive loader, resource manager and wave-out objects linked a second time as `OrigNNS_*` (objcopy `--redefine-syms=nitro/snd7/orignns.syms`) -> the decomp's ARM9 SND command library -> `pxi_host.c` sound tag -> ARM7 driver message queue -> audio worker, once per 5.21 ms tick: `SND_UpdateExChannel, SND_CommandProc, SND_SeqMain, SND_ExChannelMain, SND_UpdateSharedWork, SND_CalcRandom` (the decomp's SndThread order) -> 16 channels of DS register state -> software DS sound unit (`snd7_host.c`) at 32728.5 Hz -> NDSP channel 23. Cries (`NNS_SndWaveOut*`) also go through the driver in ORIGINAL, so they lock their channel (`SND_LockChannel`) as on the DS. Streams keep the port's path in both modes.

**Round 2 (all five gaps).**
1. Single-load wave archives: `NNS_SndArcLoadGroup/LoadSeq/LoadSeqEx/LoadWaveArc` go to the decomp's `snd_arc_loader.o`, which loads single-load archives wave by wave (`SND_GetWaveDataAddress` absolute addresses; `SND7_ADDR_MASK`). Archive info and file reads come from `snd_arc.c` (new `SndArc_GetWaveArcInfo/GetSeqArcInfo`, additive). Note: all 2290 wave archives in this game's SDAT have flags 0, so B2W2 itself never uses single-load; the path is covered by test-snd7. After each load, banks are checked and `original driver: bank N wave archive U not linked` / `wave W not loaded (silent instrument)` is logged (max 16 each).
2. Alarms and capture: OS alarms run on the host sample clock (16 OS ticks per sample) and reply through PXI as on the DS; both capture units are modelled from GBATEK. The decomp `SND_capture.c` literal-address writes go through the register array (marked edit). This game never calls `NNS_SndCapture*` (no reverb/surround module is used), so capture is ready but idle in normal play.
3. Cries: routed through the driver (above), so the channel lock is the DS one, not a model.
4. Output stage: GBATEK pipeline: channel 16.8 (volume/pan 127 = 128), mixer 20.8, SOUNDCNT output selects and ch1/ch3 mute, master volume N/128, 10-bit quantisation, SOUNDBIAS (200h after `SVC_SoundBiasSet`), clip 0..3FFh, output `(out10-200h)<<6`; start delays PSG 1/PCM 3/ADPCM 11, one-shot Hold. No filter is invented.
5. Tables: pitch table is data (`snd7_bios.c`) checked entry for entry against DeSmuME's HLE BIOS table and GBATEK's range; the volume table is the ARM9 copy, identical to DeSmuME's. test-snd7 checks known entries.

**Build notes.** The ARM7 code builds with its own headers plus shims (`nitro/snd7/include`: OS, PXI, registers as an array, BIOS calls) and `-include snd7_rename.h`, which prefixes every ARM7 global with `Snd7_`. `OSTick` is 4-byte aligned so `SNDWork` (0x1180) and `SNDDriverInfo` (0x11E0) keep their DS sizes (static asserts). `SND_command.c` builds with `HW_MAIN_MEM` = 0x00100000, because the ARM9 command lists live below the DS main-RAM base. Two marked edits to vendored files: `SND_capture.c` (register array) and `SND_command.c` (`SND7_ADDR_MASK`).

**Tests.** `make -C n3ds test-snd7` (Azahar, writes `sdmc:/snd7-driver-test.txt`, PASS): PCM8 and PSG notes, sequence end, release, silence; plus tables (pitch 0/1/2/3/100/384/767 = 0/3B/76/B2/182E/6A0A/FF8A, monotonic; volume 0/100/300/500/600/700/723), output stage (full-scale left, 10-bit steps, master 64, clip, bias 180h), capture (PCM16 loop from the mixer, PCM8 one-shot stop, ch1 addition mute), alarms (one-shot reply after 100 samples, periodic repeat, cancel), channel lock (all but ch7 locked -> sequence uses ch7 only), single-load (absolute heap wave plays, 0 entry stays silent). test-seq-voices and test-wave still pass. b2 and w2 build with 0 warnings.

**Azahar (dummy `dspfirm.cdc`, HLE DSP, scratch copy of a save).** ORIGINAL: title intro (16 channels, DS-level peak about 37k), title cry (species 646) through the driver (1 channel, peak 15296, no port wave-out lines), continue into the overworld town: music on 14 channels (peaks 20-24k), field SEs; ticks about 1920 per 10 s; no `not linked` or `silent instrument` warnings. A battle was not reached in the emulator run (town start, no grass nearby). PORT: title and cries unchanged.

**Not done / known differences.**
- No PWM/oversampling DAC and no speaker/amplifier response (output is the 10-bit value held at 32728 Hz); no FIFO capture delays; the bias ramp is instant.
- Streams stay on the port's path. Fades in NNS count game frames as on the DS.

**Hardware A/B.** SYSTEM -> Sound driver (exp.) = ORIGINAL, relaunch; play the title, a route and a battle; then PORT, relaunch, same scenes. Optionally with CPU sound mixer on and off. The log has `sound driver ORIGINAL` at start and `original driver 10s: ticks, channels max, peak, clamped` every 10 s (ticks should be about 1920).

## Overworld Pokémon (visible wild encounters)

Play → Overworld Pokémon (`wild_vis`): OFF (default), WILD, WILD + TOWNS.
OFF returns before any game call, so encounter rates, the game RNG, scripts
and timing are unchanged. Started by Codex; finished on `grok/visible-wild`.

- `src/field/encounter/field_encount.c`: when a normal single grid encounter
  passes the game's own rate, Repel and roamer/N rolls, `PbW2_WildPlaceEncounter`
  puts that exact Pokémon on a free matching tile (grass, dark grass, water,
  cave) 1-3 tiles from the player instead of starting the battle. If no tile
  fits, the battle starts as before. Doubles, partner multis, fishing, Sweet
  Scent and effect encounters are untouched.
- `src/field/map/fieldmap_event.c`: stepping onto a wild, or pressing A at
  one, starts the battle with the stored Pokémon and its original battle flags
  (roamer, N's Pokémon, dark grass) and N index. Repel blocks contact with
  weaker wilds. No contact while a story partner walks with you.
- `n3ds/source/field_wild.c`: wandering, curious/shy temperaments, regrouping,
  naps at night and in rain, despawn past 12 tiles, cleared on map unload.
  Ambient movement has its own LCG and never draws game RNG. WILD + TOWNS adds
  one day/night resident per Unova town; A turns it and plays its cry, no
  battle. Sprites share the follower loader and draw path (slots 1-6 of the
  field sprite table in `g3_raster.c`; slot 0 is the follower).
- Follower changes in the same round: talk and grass-find reactions read the
  tile the follower is actually on; it notices nearby wilds; it hides while a
  story partner follows; a same-zone reload resets its trail; after a warp it
  reappears behind, beside or in front of an idle player on a free tile.
- Test: `make -C n3ds GAME=BLACK2 BUILD=build/wild-test test-field-wild`
  writes `sdmc:/field-wild.txt`.

Hardware checks: Route 19/20 grass, a cave, surfing, Repel on, dark grass,
a town at day and night, a door warp with a wild on screen, and one battle
started by stepping and one by pressing A.

## Map-load cache and threaded 3D queue

NitroFS groups only the blocks the current read spans. Small requests no longer grow a speculative
run at a block boundary. Reopened SD handles reuse the logical file length. The block index keeps
LRU behavior and separates cache metadata from the 8 MiB of file data. The prefetch worker checks
the same index without waiting on a foreground read. Frame I/O metrics are per-thread so audio and
loader reads cannot distort a game frame’s profile. The spike log names the slowest fill from the
worst frame itself, including the archive, block, bytes read, and elapsed time.

After switching the 3D worker to deferred execution on the game thread, the game thread can advance
the queue tail past the worker's last published head. The worker now checks the signed distance
before reading a record, including after waking. This prevents replaying stale records from a prior
mode. The reported intermittent flipped frame during steady-state worker rendering still needs a
hardware reproduction. The game thread now waits on a completion event when the 3D queue is busy.
It rechecks the queue after a wake and falls back to the old poll if the event cannot be allocated.

At presentation join, an unclaimed 2D compose job is reclaimed immediately and drawn inline. A
claimed job is still joined before its buffers are read. This avoids waiting for a busy helper to
start work after the presenter has finished its own half.

Hardware checks: walk through several doors and back, then compare frame fill time and the slowest
card read in the log. Switch between Worker, Deferred and Off while walking and entering a battle.

## Audio transition and channel behavior

Pausing a sequence lets its sounding notes release quickly while the sequence position stays frozen.
The track mute mode used by the game leaves notes already playing alone. Tied notes release when
tie mode changes. A zero-volume note stays timed and can fade in midway through the note, as with
layered field music around Skyarrow Bridge or interactive sound areas.

Envelopes use the driver's integer attenuation steps. The 16-channel setting uses the DS allocation
order and compares packed channel volume when priorities match. Expanded mode keeps its overflow
policy. Both paths use the same pause, mute and envelope behavior. A sound effect whose usual
channels are all occupied can use an idle compatible DS channel or replace a fading tail outside
its player mask. A blocked synth effect can also use an idle PCM lane within the 16-channel cap.
This covers the overlapping noise notes in `SEQ_SE_FLD_144`. Both modes submitted all 18 PC chime notes in 24 phase offsets over Pokémon Center
music and the stairs effect. The 16-channel mode previously dropped chime notes in four offsets.

## Sound effect duration and heap lifetime

Long PSG and noise notes play a looping oscillator with the sequence player's live envelope and pitch.
The eight effects that exceeded the old 8.192-second synth buffer limit use this path. Short synth
notes still use their pre-rendered buffer.

On sound-heap rollback, active sequences share a retained copy of any reclaimed bank or wave archive
they still reference. Each sequence releases its reference when it finishes. In the ARM replay,
reclaiming the stairs effect's bank and wave archive after the first note caused three missing notes
with retention disabled. With retention enabled, the effect submitted all four notes even after the
original buffers were overwritten.

Hardware checks: repeat the stairs transition with music playing, check the PC chime during busy music,
and listen for continuity through long field ambience and the Riz demo. Check Pokémon Musical playback
and the ending effects. Both ship scene scripts use the silent sequence 1228 as a BGM cue. Its
original sequence selects program 81 and the original bank contains only program 0. The scripts
start three separate ambience effects. Notes with no instrument in their bank are counted separately
from missing wave data.

## 3D slider with blends on the GPU (branch claude/project-thread-pg2wc4)

Base: main 702d368 (#81). Nathan's build-47 log (2026-12-03, PRs 77-83, `gpu_compose_stereo` on): with the 3D slider up in Floccesy (overlay 80) the field fell from 59-61 to 15-18 LCD fps for as long as the slider stayed up. `[GPUC] draw ... stereo pairs 0/155; cpu because: stereo-blend=155`: the field's haze is an acting alpha blend in every frame, so no stereo pair was GPU-composed; each eye went through readback (4.3 ms convert) and the CPU compose (12 ms, `PRES2 compose=12071`), the game thread waited 16 ms a frame on the 3D worker (`submit=16374`), worst frames 95 ms, and fps60 skipped every frame (`not GPU-composed`).

- **Setting** `gpu_compose_stereo_blend` (SYSTEM "GPU compose 3D blends (exp.)", default **off**, live; needs `gpu_compose_stereo`). On: a stereo pair with an acting alpha blend, a brightness effect or translucent 3D composes on the GPU like a flat frame (gpu_compose.c `build_frame`, g3_raster.c's translucent check). The GPU blends in 8 bits, the CPU stereo path in 5: pixels can be one level apart, as the flat path already accepts. Off: exactly as before.
- **Test:** test-g3 "GPU compose stereo pair vs CPU" also checks that a translucent pair composes on the GPU with the setting on.

Hardware to check: SYSTEM -> GPU compose 3D on, GPU compose 3D blends on; walk the field with the slider up. `[GPUC] draw` should show `stereo pairs N/N` with no `stereo-blend`, and LCD near the flat field's rate.

## Rain fog on the GPU (branch claude/project-thread-gitwkn)

Base: main 04cbd76 (#76). Nathan's rain log (build 47, 2026-12-02): when the field fog came on, every 3D frame fell to the software rasterizer (`software geometry fallback: fog`, `GX swaps ... 0 GPU, 17 CPU ... fallback 0x02`), 200-280 ms a frame and LCD 5-9 fps for the whole shower; field fades ran at that rate too. Battles (no fog) stayed at 30 fps.

- **Fix** (`gpu_fog`, SYSTEM "Fog on the GPU", default **on**): fog frames stay on the GPU, as in SoulSilver (`fog3d=1`). g3_raster.c samples the DS density table into the PICA's 128-entry fog LUT, indexed by the stored depth (the DS Z: entry i is 24-bit depth i << 17); each triangle carries its polygon's fog bit and each batch turns the fog unit on or off (g3_pica.c `emit_eye`, which leaves it off for the compositor passes); a fogged clear plane is fogged on the CPU as one colour, alpha included. The frame-reuse key includes the fog.
- **Kept in software:** alpha-only fog (DISP3DCNT bit 6; the unit fogs colour only) and W-buffer frames (other depth units; a swap that turns W on after the frame started refuses with `fog-wbuffer`). Off is the old software fog.
- **Differences from the DS:** a fragment takes the fog by its own polygon's bit, where the DS ANDs the bits of a pixel's opaque and translucent polygons and fogs the blended pixel once; and the fog's alpha is not applied to polygons.
- **Log:** `[GPU] fog on the GPU: colour C alpha A, offset O, shift S, density D0..D31, clear fog F` per new fog setup (eight a boot), and a count every 600 fog frames.

Hardware to check: walk in the rain; `GX swaps` should show GPU frames and LCD near the dry field's rate, the rain haze should look as before, and fades should run at full speed.

## 60 fps field: in-between pictures (branch claude/project-thread-adqa29)

Base: main 04cbd76 (#76). Setting `fps60` (SYSTEM "60 fps field (exp.)", default **off**, live). SoulSilver's fps60 rebuilt on this renderer: the field still ticks 30 times a second, and the first of each tick's two refreshes shows the 3D world halfway between the previous tick and this one. Design and limits are at the top of `n3ds/nitro/fps60.c`.

- **Where:** field frames composed on the GPU only (`gpu_compose` = DRAW, wide field, 3D slider down), whose 3D picture changes every 24-45 ms. Battles, menus, 60-tick scenes, CPU-composed frames and stereo draw exactly as before.
- **How:** each vertex is recorded with its run (the vertices drawn under one clip matrix; g3_raster.c `emit_vertex`). At the next frame each run pairs with last tick's run of the same object-space hash, and gets K = (I + Cnow^-1 Cprev) / 2. The triangle batch is walked twice (in-between, then real) into one PICA arena; `PbW2_PicaFinish` draws and composes both in one GPU frame into two compositor sets, and the present shows the in-between set first (`PbW2_GcNewestDone`). The real picture reaches the LCD one refresh later than with fps60 off.
- **Step-down:** off when the last 60 new 3D frames average over 34.5 ms or 15 of them take over 36 ms; back after a rest of 90 frames (doubling to 1800) once they average 34 ms or less.
- **Memory:** a fourth compositor set (~340 KiB linear) on the first in-between picture.
- **Log:** `[FPS60]` every 8 s: new frames and their average interval, in-between pictures drawn / shown / dropped, cost, paired share, skip reasons, on/resting.
- **Tests:** `n3ds/tests/fps60_host.c` runs on the PC (no 3DS) and checks the pairing, the halfway vertex and the step-down. test-g3 compiles with the change and does not exercise it (the setting is off there).

## GPU compositor: brightness effects (branch claude/project-thread-6zhb5p)

Base: main 04cbd760c (#76). Census logs (build 47 onward) show the battle (overlays 87, 165, 33) vetoed on `effect` in nearly every frame with BLDCNT `00c1` BLDY 6: the 3D layer darkened during move animations. The field fades use `00c8` (BG3 darkened, BLDY 1-14).

- **Setting** `gpu_compose_bright` (SYSTEM "GPU compose effects (exp.)", default **off**). Off: both paths exactly as before.
- **GPU pass** (g3_pica.c `gc_draw_brightness`): a brightness frame goes through the stencil pass (`gc_emit_blend`). Stencil bit 0 holds "the pixel's top layer is a BLDCNT target" (the runs' `second`, `bg0Second`, `backdropSecond`, as alpha keeps "is a second target"); after every layer, the 3D layer's whole-screen quad in white (up) or black (down) is mixed in by BLDY/16 where the bit is set, and with windows only in regions whose WININ/WINOUT effect bit is set. Margins: the 3D layer or the backdrop, as the CPU's native loop.
- **CPU** (ds2d_compose.c `native_brightness`): with the setting on, a brightness effect no longer drops the native top (BG0 as a target used to veto it, so battle dimming fell back to the DS-resolution picture), and the native top is brightened per native pixel by its own top layer. This is the GPU pass's reference and the CPU fallback.
- **Stays on the CPU:** the bottom screen with an effect, a window touching the DS edge whose effect bit differs from the outside's, and frames with sharp-text glyphs on a brightened BG.
- **Rounding:** the GPU blends in 8 bits; brightened pixels can be one level apart per 5-bit channel (offline check of every colour and factor: max 1).
- **Test:** test-g3 "GPU compose brightness vs CPU" (24 states: the battle's literal 00c1/6, the field's 00c8, random up/down targets and factors, windows; setting off stays on the CPU with no native top).

Hardware to check: SYSTEM -> GPU compositor DRAW, GPU compose effects on; a battle with a few moves. The `[GPUC] draw` line should no longer list `subset` for most battle frames, and the census `effect=` count should drop.

## Sound pass 4: DS voice limit (branch claude/project-thread-uapcnt)

Base: main 702d368 (#81). Nathan's log with `audio_mixer=1`, loudness ORIGINAL (2026-12-03): no underruns after the title, slowest block 7-29 ms, but `voices max 22-23` in nearly every 10 s window, field and battle alike, and battles summing to 34-69k at DS level (up to 10,541 clamped samples in 10 s). The DS has 16 channels; the polyphony lift lets up to 22 notes ring, so release tails the DS cuts keep sounding and pile into the clamp.

- **Setting** `audio_ds_voices` (SYSTEM "DS voice limit", default **off**, live). On: seq_player.c `seq_alloc_channel` keeps to the DS channels the player's alloc mask names (the cry channel 15 included while no cry holds it), PSG notes to 8..13 and noise to 14..15 as the chip does, no overflow or spare voices and no tail truncation; when all sound, a note steals the lowest priority (released tails are priority 1), then the quietest, then the oldest, or drops. Off: the lift exactly as before.
- **Cries:** a game wave-out whose channel is busy already took another free DS channel; it now also takes a host overflow voice when all 16 are busy, since with the setting on the sequencer can fill them (the DS would lock the channel).
- **Test:** test-seq-voices "check_ds_voices" (PSG and noise channel sets, the mask, no overflow, drop below priority, released tail stolen first). Also passes built for the PC with stub 3ds.h.

Hardware to check: SYSTEM -> DS voice limit on, CPU sound mixer on; a battle and a busy route. The `mixer 10s` line should show `voices max` 16 or less and lower DS-level peaks; the `SeqPlayer ... finished` lines give dropped notes.

## Sound pass 3: Loudness setting (branch claude/project-thread-qm8xrd)

Base: main 6e68f59 (#68). First hardware log with `audio_mixer=1` (2026-12-02): 0 underruns in every window but one (zone entry), ~1,918 blocks per 10 s (191.9/s, as expected). DS-level peaks: field 7-17k, Floccesy Ranch 23-26k, battles 37-63k with up to 1,069 clamped samples per 10 s (the DS clips there too). Slowest block 10 ms in calm field and 64 ms once at the title.

- **Loudness** (`audio_loudness`, SYSTEM, live, needs the CPU mixer): ORIGINAL (default) = the DS output exactly; CLEAN = DS level with a limiter instead of clipping; LOUD = x2 (+6 dB); MAX = x3 (+9.5 dB). The limiter (wave_out.c `soft_loudness`) delays the mix 64 frames (2 ms), holds the gain at the smallest any of those frames needs to stay under 31000 (-0.45 dBFS), attack ~10 frames, release ~180 ms, one gain for both channels. ORIGINAL has no delay.
- **Log:** the `mixer 10s` line now also gives the output peak, the loudness level and the limiter's lowest gain.
- **Slow blocks:** the PSG/noise synth bake computed its envelope gain (a `powf`) for every sample; it now does so once per driver tick, same values. That was the ~10 ms slowest block.
- **Tests:** test-wave "loudness: ..." cases (LOUD doubles a quiet mix, the limiter holds the ceiling with no clamps, ORIGINAL is the DS clamp).

Field stutter seen in the same logs: the worst field frames are 40-60 ms of update with no file reads, LZ, VRAM loads or 3D work, with the mixer on and off alike, so they are not audio.

## Sound pass 2: CPU mixer with the DS sound chip's math (branch claude/project-thread-qm8xrd)

Base: main 36b0bc7 (#67). Setting `audio_mixer` (SYSTEM "CPU sound mixer", default **off**, read at launch).

- **What it does:** no voice uses NDSP. wave_out.c keeps each voice as a `SoftVoice` and steps it like a DS channel: a 16756991 Hz timer period per source sample, 512 timer ticks per output sample at 32728.5 Hz (the DS mixer rate, which is also NDSP's), nearest sample, `sample * (16/div) * volume * (128 - pan | pan) >> 10`, summed and clamped to 16 bits after `>> 8`. `WaveOut_SoftMixRender` produces one stereo block; audio.c queues it on NDSP 23.
- **Sequencer on the driver tick:** with the mixer on, audio.c runs `SeqPlayer_TickDriver` (one 5.21 ms driver tick) before mixing each 170/171-frame block, so notes, envelopes and LFOs change at their exact sample and tempo follows the output clock, as on the DS. Wall-clock ticking (`SeqPlayer_Tick`) is unchanged otherwise. Both now use the driver's tempo rate, tempo x 0.79982 per second (was 0.8, 0.023% fast).
- **Gone with the mixer on:** the 48 kHz cap and its box-filter decimation (high notes now skip samples like the DS), and the 4 kHz / 256 Hz floor.
- **Latency:** `audio_mix_lead` driver ticks queued (default 6, ~31 ms). If the audio worker does not start, the mixer turns itself off so cries still finish.
- **Log:** `[AUDIO] CPU mixer on ...` at start, then every 10 s `[AUDIO] mixer 10s: peak P of 32767, clamped samples C, voices max V, underruns U, blocks B, slowest block T us`. Underruns should stay 0; the peak and clamped counts are what the Loudness setting (pass 3) will be tuned from.
- **Tests:** test-wave "mixer: ..." cases (levels, PCM8, half and 4x rate stepping, one-shot end, loop wrap, volume shift, clamp and stats).
- The title stream stays on its own NDSP channel.

Hardware to check: SYSTEM -> CPU sound mixer on, relaunch, play a few minutes of field, a Pokemon Center and a battle; send `log.txt` (the `mixer 10s` lines).

## Sound pass 1: DS clamp, envelope decibels, proven pitch defaults (branch claude/project-thread-qm8xrd)

Base: main 2ecebc6 (#66). Goal: sound exactly like the DS, then a clean loud option. The plan (ranked): https://claude.ai/artifact/9HKngpWuSrka16Rtq9eZXd. Build-47 hardware logs show no underruns or sequence stalls.

- **DSP clipping** (`audio_dsp_limiter`, SYSTEM "3DS sound limiter", default off): libctru starts NDSP in `NDSP_CLIP_SOFT`, a limiter on the whole mix, so a loud sound turned the music down (SoulSilver found it on hardware; Azahar does not emulate it). The port now sets `NDSP_CLIP_NORMAL`, a plain clamp like the DS. On = the old soft mode, live, for comparison. Log `[AUDIO] dsp clipping NORMAL ...`.
- **Envelope in decibels** (seq_player.c `seq_apply_note_volume`): the envelope (`amp >> 7`) and the type-1 LFO term (tenths of a dB) are added to the decibel sum before `SND_CalcChannelVolume`, as the driver does. Before, they scaled the already-converted 7-bit volume, so quiet notes and release tails stepped coarsely and hit 0 early (a -40 dB tail: 1 step instead of 20 at shift 1/16). test-seq-voices "envelope level joins the decibel sum".
- **Defaults:** `audio_ds_clock` and `audio_low_notes` default **on** (the owner runs both in every build-47 log), and the PSG/noise synth follows the DS clock too (it used an exact 440 Hz, +2.09 cents).
- **Title stream level:** the archive volume and the fade go through `SNDi_DecibelTable` and `SND_CalcChannelVolume` as NNS's stream player does (the fade was a straight line in gain); a mono stream plays centred at half level per side, as on the DS.

Next: PR 2, a CPU mixer with the DS sound chip's math (setting, default off), which fixes note-start jitter (5.0 ms sequencer vs 4.9 ms DSP frames), the 48 kHz cap's duller high notes and the tempo's +0.023%; then PR 3, a Loudness setting (Original / Loud +6 dB / Max +9 dB) with a look-ahead limiter.

Hardware to check: battles and a cry over music; the music should no longer dip. Set "3DS sound limiter" on and off to compare.

## Display defaults and rules alignment (branch claude/project-thread-w35d58)

Base: main c1401a221 (#58). Goal: the SoulSilver port's standard.

- **Defaults:** `gpu_geometry`, `wide_field` and `sharp_text` now default **on** in `kCfgDefaults` (config.c), the owner's everyday setup in Run 38. A key already in `config.txt` keeps its value, and a migrated `display.cfg` writes every row, so only rows never set change. The interior flat-texture bug (#58) is on the GPU path, so until it is fixed SYSTEM → GPU geometry off is the workaround.
- **Rules:** AGENTS.md, PLAN.md and §1 here now say the repo is public on purpose, `soft_reset` (default on) is the player's reset, a toggle proven on hardware becomes the default, and White 2 playtesting follows Black 2's as HeartGold followed SoulSilver.

Hardware to check: on a fresh `config.txt`, the field draws on the GPU, wide, with sharp text; L+R+Y shows those three rows on.

## Playdoh interiors: diagnostics round (branch grok/playdoh-interiors)

Base: main d98c4b3130 (#57). Symptom: every building interior has looked flat or untextured since the port started. In Run 38's Pokémon Center photo, the Nurse and player sprites are also missing. Nate's clue: "I see them for a sec then it flashes away".

- **What the logs and the emulator show**
  - After a zone entry, scene frames 1-2 are drawn in software (`scene frame N: software`), and the GPU (PICA) path takes over from frame 3. So the textured look that "flashes away" fits the software frames being correct and the GPU frames going flat on hardware.
  - On the GPU path in Azahar, with Run 38's exact config (`gpu_geometry=1`, `wide_field=1`, async, `gpu_compose=2` …), the New Game route into the player's house (zones 427 → 428) renders correctly textured and stays that way: wooden floor, rug, furniture, player sprite.
  - Material keys are stable after load. The only "changes" are revision stamps with identical texel and palette hashes; they cost a re-upload but give the same pixels.
  - Texture coordinates are small: at most ~18 repeat periods.
  - So the bug does not reproduce in Azahar: it is hardware-only. Every deterministic part of the path (VRAM decode, cache keys, eviction, palettes, TexEnv) runs the same ARM code under Azahar and is fine there. What remains is something Azahar does not model: PICA precision, GPU cache coherency, or core/thread timing.
- **Change: texture-coordinate hardening** (GPU path only, sampling unchanged)
  - On repeating and mirrored axes, each triangle is now moved by whole periods so its smallest coordinate lies in [0, period). Before, only negative coordinates were moved.
  - It samples the same texel, but keeps far less magnitude for the PICA's limited-precision texture unit.
  - It is a candidate fix, **not proven**: Azahar renders the same either way.
- **Diagnostics** (on by default; they cost nothing outside the trace frames 1-4, 8, 60 and 300 of each zone):
  - `scene frame N: … max |uv| A periods as built, B sent`: the texture-coordinate range.
  - `scene frame N: Z|W-buffer W lo..hi …; triangles by mode modulate/decal/toon/shadow, untextured, translucent`.
  - `scene frame N: material i fmt=F WxH … texels K distinct (top P%)`: the larger textures' uploaded RGBA8 data. If a material **uploaded** flat (K = 1), its VRAM source was flat or zero at upload time; if K is large but the screen is flat, the GPU's sampling is at fault.
  - `scene frame N: X of Y textured materials uploaded as a single colour`.
  - `scene frame N: materials vs frame 4: same/changed/new`, plus up to four `material i changed since load` lines with their banks and texel/palette hashes. This is the before/after texture-state diff.
  - `scene frame N: 3D layer on screen has C colours …` for both software and GPU frames. A textured room shows hundreds of colours; a flat one shows a few dozen.
  - `s_sceneSwaps` now counts to 1000. It used to stop at 8, so frames 60 and 300 were never traced.
- **Perf (bit-identical):** the clip-vertex memo grew from 64 to 256 entries. The test-g3 self-checks still pass with 0 disagreements.

Hardware test (Nate):
1. Boot this build with your usual settings. Walk into the Pokémon Center, wait ~10 s, then walk into any house and wait ~10 s.
2. Note whether the textures are still flat. If they are now textured, the texcoord hardening was the fix.
3. Back in the Center, set SYSTEM → GPU geometry **off**, re-enter, and note the look. Then set it back **on**, set SYSTEM → async readback **off**, and re-enter.
4. Send `log.txt`. The `[GPU] scene frame` lines for zone 446 (frames 3, 4, 8, 60, 300) give the answer: `3D layer on screen has … colours`, `texels … distinct` and `uploaded as a single colour`.

## Current state (2026-12-02)

This file was cut from 1,679 lines to what a new session needs. The full
earlier text (the Nov 24 follow-up, deep audit, Run 37, QoL packs A-C,
library optimisation, logger, field timing, widescreen 3D, milestones
r18-r29) is in [archive/HANDOFF-2026-12-02.md](archive/HANDOFF-2026-12-02.md).
What changed, PR by PR: [CHANGELOG.md](CHANGELOG.md). Player-facing notes:
[RELEASE_NOTES.md](RELEASE_NOTES.md).

**Works on New 3DS hardware (Black 2, owner's build 47 and later):** boot,
intro, title, new game and continue, the overworld with GPU geometry and
widescreen 3D, interiors and the Pokémon Center (#58, #64), door fade-ins on
the GPU (#65), battles, sharp game text on the GPU path (#66), saves, soft
reset, the sound passes (#67-#69), the follower, hunt counter and catch
overlay. White 2 builds from the same tree but has not been played on
hardware yet (it follows Black 2, as HeartGold followed SoulSilver).

**Defaults:** one table, `kCfgDefaults` in `n3ds/source/config.c`. Since
2026-12-09 it ships the owner's everyday `config.txt` (see "Stock defaults"
at the top): on top of the build-47 setup (GPU geometry, widescreen 3D,
sharp text, the GPU compositor on DRAW with windows and the bottom screen,
split readback and texture convert, async readback, frame pacing) it turns
on fit + sharp scaling, stereo parallax, the compositor's 3D and effects
paths, the 3D worker thread, 60 fps field, the CPU mixer and original sound
driver, following and overworld Pokémon, the hunt tools and prefetch. A key already in `config.txt` keeps its value. The texture-state
cache row was removed (9 hits per 100,000 triangles on hardware).

**Speed today (owner's logs):** the game runs 30 ticks a second in the field
(two VBlanks per tick). The field holds 27-30 with stutter frames that the
`[SPIKE]` lines now split by subsystem (#66, #70); fixes so far: follower
species reloads (#71), file reopen per cached read (#72), save pause (#73).
The 3D worker thread (`g3_thread`, SYSTEM tab) gives 28-29 fps field and
22-29 in the Center. It is on by default since 2026-12-09 (the owner's
setup); the old report of one flipped frame about once a minute is not
yet explained.

**Open work (SoulSilver gap list, 2026-12-02), each its own thread and PR:**
1. 3D worker thread: find the flipped frame (default on since 2026-12-09).
2. Hand the 2D compose and present to another core while the game runs the
   next tick (about 20 ms of a 52 ms slow frame is on the game thread).
3. 60 fps in-between field pictures, like SoulSilver's `fps60`
   (game logic stays at 30 ticks).
4. Stereo (3D slider up) on the GPU compositor; today stereo forces the CPU.
5. Battle move-animation brightness and blend effects on the GPU compositor.
6. Wireless: Union Room, trades, GTS, Mystery Gift (Wi-Fi stage 1 only links
   the stack; see [wifi-stage1.md](wifi-stage1.md)).
7. White 2 on hardware, after Black 2.

**How the owner works:** he builds the `.3dsx` himself with his own Builder
from `main`, so every PR says plainly whether it can break anything, and
merges need his yes. Sessions compile on his PC in the scratch copy
`~/b2w2-claude` only (never his main checkout, SD card or saves) and do not
open an emulator there unless he asks. No DS ROM build or matching work in
this repo: the 3DS port is the product.

**Testing:** `PBW2_LINK_GAME=1 make -C n3ds b2` (and `w2`) must build with 0
warnings. The fidelity suites `test-g3`, `test-g3-defer` and `test-g3-thread`
compare the GPU and CPU paths (37 checks each at #66).

## 1. Goal and rules

A native New 3DS port of Pokémon Black 2 and White 2 (US/EU). The decompiled
C runs on the ARM11. A platform layer owns the 3DS GPU, input, audio, and
where the save file lives. Personal, experimental, GPL-3.0. Owner: GitHub
`unowncollectables`. The repo is **public** (since Nov 23, 2026).

Black 2 is the first game that should keep moving past the title. White 2 is
built from the same tree at every step. The byte-matching DS rebuild stays.

Hard rules (do not break these):

- Never commit ROMs, extracted NitroFS, assets pulled from a dump, saves,
  built binaries, logs, or personal information. `.gitignore` covers the
  common cases (`.nds`, `extract/`, `.sav`, `.3dsx`, `.cia`, `.elf`, staged
  nitrofs). Check `git status` before every commit.
- Never download a ROM. The user supplies their own dump and keeps it
  outside git.
- Save format is unchanged. Only the game writes a `.sav`. The platform
  must not create one and must not write one on boot, exit, or from a
  settings toggle.
- Every new gameplay feature is a toggle in the in-game Settings screen
  (L+R+Y). Risky ones default **off**; a toggle proven on hardware
  becomes the default. No randomizer, cheats, or fast-forward. The game
  never resets on its own; L+R+START+SELECT (`soft_reset`) is the
  player's reset.
- Credit reused GPL work in `n3ds/THIRD_PARTY.md`.
- Do not build or commit a CIA. The user builds installers with their own
  Builder (see §11).
- Do not force-push. Merges need the user's yes. Work on the
  branch your session names and open a PR to `main`.
- New 3DS only. CIA/RSF metadata requests 804 MHz, the L2 cache, and
  core 2. Do not design around Old 3DS memory or a missing extra core.

## 2. Base pins

From `upstream.lock`:

- Decomp **pokebw2** `345b790e6000869b481b79838bb5727309f832fb` (the
  matching tree is a separate checkout, not this `port/` worktree).
- Black 2 US ROM SHA1 `e51e6dfb8678a3d19dcd2a10691b96a569ca0abb`
- White 2 US ROM SHA1 `b5d7490be7b415b8f1e672a53e978a9cc667e56a`
- Sister ports: `unowncollectables/3ds-platinum` and
  `unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds@4d4d2cb`
- PC reference only (not vendored): `CallanCampos/Frigate`

Title IDs: Black 2 `000400000F7D4200`, White 2 `000400000F7D4300`.

## 3. Box layout

This machine's working tree (nothing here is committed except what lives
under `port/`):

| Path | What |
| --- | --- |
| `/workspace/b2w2-3ds` | Box workspace root |
| `/workspace/b2w2-3ds/port` | This git repo (branch `cursor/b2w2-n3ds-port-5254`) |
| `/workspace/b2w2-3ds/pokebw2` | Matching decomp checkout, pinned at `345b790` |
| `/workspace/b2w2-3ds/sd-stage/` | Staged SD tree `3ds/{black2,white2}_3ds/` (not git) |
| `/workspace/b2w2-3ds/smoke/` | Azahar smoke shots and logs, per round (not git) |
| `/workspace/devkitpro` or `/opt/devkitpro` | Toolchain (`DEVKITPRO`) |
| `/workspace/tools/estyseesghosts/azahar` | Azahar. Binary: `build/bin/Release/azahar` |

Smoke helpers (box, not all of them are in the repo):

- `/workspace/b2w2-3ds/scripts/azahar-smoke-wide.sh` — 90s Black 2 layout
  shots. Typical times: `3 6 9 12 15 18 20 25 30 35 40 45 50 55 60 65 70
  75 80 85 90`. Log filter: `*:Info HW.Memory:Critical`. Crops:
  TOP=(272,240,528,432), BOT=(272,480,528,672); stack to 256×384, then 3×
  nearest-neighbor for a readable still.
- In-repo: `tools/box/azahar-smoke.sh`, `tools/box/build-matching.sh`.
  Set `NITROFS_SRC` to the staged `nitrofs` directory and `SD_SUBDIR` to
  `3ds/black2_3ds` or `3ds/white2_3ds`.

`PBW2_LOCAL_SYSBASE=1` is only for a machine whose `arm-none-eabi-gcc` is
not devkitARM's. Leave it unset on a normal devkitPro install.

### How to bring a ROM in (never download one)

The user already has a dump, or they place one. Do not fetch a ROM from
the network or from another repo.

1. Confirm SHA1 against `upstream.lock` (`e51e6dfb…` / `b5d7490b…`).
2. Extract NitroFS locally (the matching `pokebw2` tree can do this when
   `orig/baserom_b2_us.nds` / `orig/baserom_w2_us.nds` are present).
3. Stage, writing **outside** this git repo:

```sh
bash scripts/n3ds_stage_nitrofs.sh b2 /path/to/extract/b2_us/files /workspace/b2w2-3ds/sd-stage
bash scripts/n3ds_stage_nitrofs.sh w2 /path/to/extract/w2_us/files /workspace/b2w2-3ds/sd-stage
```

Default destination if you omit the third argument is `$HOME/pbw2-sd`.
The script refuses to write inside the git worktree. Copy the resulting
`3ds/` tree onto a card so the game sits at
`sdmc:/3ds/black2_3ds/nitrofs` (or `white2_3ds`). The shell opens
`nitrofs/a/0/0/2` and logs the size. It does not write a `.sav`. The two
games do not open each other's files.

Matching DS rebuild (the only step that reads the ROM):

```sh
# orig/baserom_b2_us.nds  SHA1 e51e6dfb8678a3d19dcd2a10691b96a569ca0abb
# orig/baserom_w2_us.nds  SHA1 b5d7490be7b415b8f1e672a53e978a9cc667e56a
python3 configure.py && ninja
```

Header generation and the 3DS shell do not need the ROM file itself, only
staged NitroFS if you want in-game archives.

## 4. Build, checks, and golden default shells

Default shells (no game `main`, no `PBW2_LINK_GAME`):

```sh
bash scripts/n3ds_build.sh
# same as: make -C n3ds
# outputs (gitignored):
#   n3ds/build/b2/black2_3ds.3dsx
#   n3ds/build/w2/white2_3ds.3dsx
```

Golden default shells, last confirmed at r29 (`df983ab569`):

- Size **146976** bytes for both
- Black 2 SHA1 `b7c59f88f7fa17c5f534b759caf9bb676ea6cc05`
- White 2 SHA1 `fd82c6343651ba60694f7645d27b0797de198de1`

Re-check those after any change that can reach default `n3ds/` or a
non-`#else` path in shared `src/` / `lib/`. Docs-only changes cannot
move them.

LINK_GAME (links `Pbw2_GameMain` on a worker; this is what Azahar smokes):

```sh
PBW2_LINK_GAME=1 make -C n3ds b2          # lean: Black 2 only
PBW2_LINK_GAME=1 make -C n3ds b2 w2
python3 scripts/n3ds_check_3dsx_reloc.py n3ds/build/b2/black2_3ds.3dsx
```

`python3 scripts/n3ds_experimental_check.py` rebuilds the LINK_GAME Black
2 closure and **overwrites** `n3ds/build/b2/`. Copy default-shell
artifacts aside before you run it, then restore them (or rebuild default)
before you compare golden SHAs.

`git status` after a box build should be clean.
`build/n3ds/pbw2_build_status.h` is gitignored.

### Ifdef rules

- `PBW2_N3DS` — 3DS/GCC-only branches in `src/` and `lib/` so the decomp
  compiles with devkitARM. The matching MWCC build does **not** define it.
  The DS `#else` path must stay byte-identical to pokebw2. Audit that
  whenever you touch a shared file.
- `PBW2_LINK_GAME` — set only on the experimental game link. Host VRAM
  window, real `MI_UncompressLZ8`, compositor present path, and related
  runtime stay behind this flag so default shells remain golden.
- Do not change shared non-n3ds code unless the DS `#else` is untouched
  or you also re-verify matching.

Game C, both versions, no ROM: 1218/1218 (with
`-Wno-incompatible-pointer-types`). Library C is 514/572 (GCC 14.2) or
516/572 (devkitARM 16.1.0 / GCC 16). The gap is mostly `__memcpy` and
MWCC `asm` blocks.

## 5. n3ds runtime architecture

`src/` and `lib/` are pokebw2. `n3ds/` is the 3DS program.
`scripts/n3ds_game_objects.py` compiles game/SDK C for ARM11.
`n3ds/source/` is the shell (main, workers, log, input, settings, save
shim, NDSP streaming, present). With `PBW2_LINK_GAME=1`, `Pbw2_GameMain`
runs on a worker; overlays 12, 27, and 264 load from SD when staged.

This decomp speaks Nitro, not pspoke. SoulSilver and Platinum on 3DS
speak `psp_*`. Take their lessons (threads, present flags, save file,
804 MHz RSF, logging, Citro3D). Do not drop their renderer in as the GX
implementation.

Important host files under `n3ds/nitro/` and `n3ds/source/`:

| File | Role |
| --- | --- |
| `ds2d_compose.c` | Software 2D compositor (GPL-3.0, from Platinum `widecomp.c`) |
| `vram_host.c` | Host BG/OBJ/PLTT/LCDC/OAM; `PbW2_VramMap` / `PbW2_VramResolveArm` |
| `vram_dma.c` | DMA into host VRAM |
| `mi_host.c` | MI, including `MI_UncompressLZ8` (LZ10/LZ11) under `PBW2_LINK_GAME` |
| `affine_track.c` | Affine PA–PD / ref tracking for mode-5 bitmaps |
| `gx_host.c` | GX shims, DISPCNT/POWCNT, present hook |
| `g3_intercept.c` | 3D command intercept |
| `g3_gecom_host.c` | Real `NNS_G3dGeBufferOP_N` / flush / `NNS_G3dInit`; FIFO capture |
| `g3_pica.c` | Experimental Citro3D triangle batches, texture cache and readback |
| `g3d_glb_stubs.c` | First-call stubs: `NNS_G3dDraw`, TexLoad/Bind, GetMdlSet, MTX |
| `game_present.c` | LINK_GAME present; default path must stay r15-identical |
| `overlay_host.c` | Overlay load from `sdmc:/3ds/<game>_3ds/overlays/` |
| `fs_host.c` | Path FS under staged `nitrofs/` |
| `pad_host.c` | Input. Must not self-reset |
| `save_shim.c` | Stores cartridge flash ranges on SD when requested by the game |
| `settings.c` | L+R+Y Settings. No gameplay toggles yet; do not write `config.txt` until a real default-off toggle exists |

Display / POWCNT (keep this polarity):

- Official NDS and this port: `GX_DISP_SELECT_MAIN_SUB` (bit 15 set,
  `pow & 0x8000`) → main engine on the **top** 3DS LCD.
- `GX_DISP_SELECT_SUB_MAIN` (bit 15 clear) → sub engine on top, main on
  the bottom.
- Compose: `main_upper = (pow & 0x8000) != 0`.
- Copyright and CDEMO use `MAIN_SUB`. `Title_Init` uses `SUB_MAIN` (2D
  logo on the bottom). After 1740 frames the title
  switches to `MAIN_SUB` to put 3D on top.

Host BG window under `PBW2_LINK_GAME` is `PBW2_BG_SIZE=0x00680000`
(`0x06000000`–`0x06800000`), which includes sub BG `0x06200000` and sub
OBJ `0x06600000`, stopping just before LCDC. `PbW2_VramMap` returns the
raw ARM pointer if unmapped — that is silent data loss, not a crash.

`PbW2_VramResolveArm` must not compare a host `s_bg` pointer to the
literal `0x06000000` in a way that folds into a `R_ARM_ABS32` reloc
subtype 15. The compare uses a split `arm_base` (`0x05000000+0x01000000`).
Always run `scripts/n3ds_check_3dsx_reloc.py` after 3dsxtool.

The host keeps every bank's bytes behind the LCDC window (`s_lcdc`)
whatever VRAMCNT says, but a DS writes through `0x06800000+` only into
banks that are enabled with MST 0. CPU and DMA fills (`MIi_CpuClear32`,
`MIi_CpuClear16`, `MI_CpuFill8`, `PbW2_TryDmaFill32`) are split with
`PbW2_VramFillRanges` and skip banks whose window is closed, logging the
first 16 as `[VRAM] fill of N bytes ... skips bank X`. This fixed the flat
Pokémon Center: the building fade-in maps only bank D to LCDC and then
clears `0x06800000` (bank A's window), which wiped the room's textures
about a second after entering. Copies are not split, because the port's
own uploads and `g3_fidelity` write through closed windows.

CDEMO (overlay 264): display mode 5, BG2/BG3 16bpp DC bitmaps 256×256.
BG2 base `0x00000`, BG3 `0x20000`. Frames are LZ11 (type `0x11`),
uncompressed `0x20000`; `CDemo_LoadMovieFrame` DMAs the first `0x18000`
(256×192) at offset 0. Double-buffer via BG priority. Archives:
`ARCID_CDEMO_GFLOGO` 220 = `a/2/2/0` (151 frames); opening `a/2/2/2`.
`MI_UncompressLZ8` is a C translation of
`lib/nitro/src/mi/mi_uncompress.c` (LZ10 + LZ11), LINK_GAME only.

Title 2D: sub BG3 (`a/0/2/6` files 0/1/2) is the Pokémon Black 2 logo +
ice; sub BG2 (file 3) is scrolling ice; sub OBJ should be PRESS START;
main BG3 (files 8/9/10) is "Developed by GAME FREAK inc." Main display
mode is `GX_DISPMODE_VRAM_D` with `GX_SetCapture` of 2D3D+VRAM to bank D
for motion blur. Both geometry backends feed that capture in Azahar.

## 9. CI

Workflows:

- `.github/workflows/compile.yml` — "Compile src/ and lib/". No ROM.
  Must pass.
- `.github/workflows/standards.yml` — "Code standards". clang-format
  **23.1.1** on C/H files changed versus the PR base under `src/`,
  `lib/`, and `include/` only (not `n3ds/`). Then `check_style.py`,
  skill-copy diffs, `apply_names.py --dry-run`, and
  `check_nonmatching_rows.py`. Must pass. `n3ds/` is not formatted by
  this job.
- `.github/workflows/build.yml` — "Build b2_us", "Build w2_us", "Build
  both ROMs on macOS". These check out the private
  `fuddlesworth/pokebw2-roms` repo with `ROMS_DEPLOY_KEY`. They fail
  with **Not Found** in this environment. That is expected. Do not
  "fix" it by adding a ROM, a key, or a public ROM source.

On head `df983ab569`, the three ROM jobs failed as expected. "Code
standards" failed on clang-format in `lib/nitro/include/nitro/os.h`
(line 539) and `lib/nitro/src/gx/gx_bgcnt.c` (the `VRAM_HOST_PTR` /
`PBW2_N3DS` wrappers). Those are shared files: format only the 3DS
branches, keep the DS `#else` identical, and re-check default shells if
you touch them. "Compile src/ and lib/" was still running at the time of
that read.

`main` exists and is the default branch. Its tip was
`95883710aa` ("Initial commit") until the user merges PR #1
(https://github.com/unowncollectables/Pokemon-Black2-White2-New3ds/pull/1).
Merge with a normal merge commit only (no squash or rebase that
rewrites, never force), and only with the user's yes.

## 10. clang-format note for successors

CI installs `clang-format==23.1.1`. If "Code standards" fails, run it
on the files it names (`clang-format -i FILE`), or guard asm, hand-laid
tables, and `GFL_ASSERT` operator lines with `// clang-format off/on`.
Do not mass-format the decomp. A `check_style.py --diff` against `main`
can choke on binary paths in the huge first-PR diff; if you hit a
UTF-8 decode error, limit the diff to text C/H files rather than
rewriting matching sources.

## 11. Builder: B2W2 target (needed, not in this repo)

This repo must not produce a CIA. The user has their own Builder. That
Builder still needs a **B2W2 target** that:

1. Builds the New 3DS `.3dsx` / ELF for the chosen game (Black 2 or
   White 2) from this tree, with the same `PBW2_N3DS` / `PBW2_LINK_GAME`
   rules as `scripts/n3ds_build.sh` / `make -C n3ds`.
2. Stages overlays and NitroFS **data** onto the SD layout
   (`sdmc:/3ds/black2_3ds/` or `white2_3ds/`): at least `nitrofs/` and,
   for LINK_GAME, `overlays/arm9_ovt.bin` plus the overlays the boot
   path loads (12, 27, 264, and later field/battle overlays as those
   phases come online).
3. Does not invent a `.sav`, does not embed a ROM in the installer, and
   does not commit or upload dumps, saves, or logs.
4. Keeps Black 2 and White 2 as two outputs of the same source tree,
   with the title IDs above and New 3DS clock / L2 / core 2 flags.
5. Calls the [HOME Menu art helper](BUILDING.md#cia) with the matching
   ROM and passes the generated icon and banner to its CIA packaging step.

Coordinate the target's layout with the sister-port Builders so the
user is not maintaining three different SD conventions without a
reason.

## 12. Sister-port coordination

Quality features and 3D/2D host code should be mined from the New 3DS
sister ports **first**, then adapted:

- `unowncollectables/3ds-platinum` — `widecomp.c` (already the parent of
  `ds2d_compose.c`); G3 FIFO → GPU; movie overlays; followers as an
  idea only (Gen 5 data is different).
- `unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds` at `4d4d2cb`
  — Citro3D setup, `g3packet.c`, geometry queue, texture upload from DS
  VRAM keys, present integration, thread and save-file lessons.

Jules / estyseesghosts **kohjoh / sinjoh** are Old-3DS-only and
**secondary**. Do not design this port around them.

Frigate (`CallanCampos/Frigate`) is a PC port of this same decomp.
Useful as a map of which SDK modules a host has to replace
(`port/hal`). Its code is not vendored here.

Other agents may be working on those sister repos. Prefer reuse over a
new shim. When you copy GPL code, add the header and a
`n3ds/THIRD_PARTY.md` line in the same commit. Keep Black 2 and White 2
on one tree; a change that compiles only one of them is not done.

## 13. Extra technical notes (still accurate)

### Title-link closure

`python3 scripts/n3ds_link_closure.py` builds a boot/title
`game_objects.rsp` (~259 objects; includes `lib/nnsys/src/fnd/*`;
wifi/field/app trees excluded; `lib/nitro/src/spi/pm.c` and
`lib/nitro/src/pxi/*` excluded — host `pm_host.c` / `pxi_host.c`
instead). Stage overlays at `sdmc:/3ds/<game>_3ds/overlays/`. After
`SystemInit` expect `GFLAppInit enter`, working Fnd heaps (no
`0x02000000` writes from `OS_CreateExtraHeap`), then `GameInit enter`,
`GFL_OvlLoad id=12/27 ok` when overlays are staged. The shell stops
TitlePic after `pbw2_game_system_init_done`.

`HW_NVRAM_USER_INFO` is host `PbW2_NvramUserInfo` with DS-default touch
calibration. The linked game's backup calls use `save_shim.c` for its SD
save. The lower-level PXI test path still uses an in-memory shadow.

Experimental `OS_Init` on New 3DS (`PBW2_LINK_GAME` shell `OS_Init`):
`PbW2_OsThreadHostInit`, `PXI_Init`, `PbW2_RomHeaderHostInit`,
`PbW2_DtcmHostInit`, `PbW2_NvramHostInit`, `CARD_Init` (resource lock,
PXI FS callback, **no** CARD worker thread).

### Remaining compatibility work

- Timing parity for SDAT music and effects. (Instrument-envelope
  parity: the sequence player now steps the documented Nitro
  driver envelope — decibel-domain attack/decay/sustain/release
  on the driver's ~5.21 ms tick — instead of the placeholder
  linear model. See the SeqEnv block in n3ds/nitro/seq_player.c.)
- DS 3D dual-layer coverage and exact display capture blending.
- DSi/TWL and the two DSP firmware images (`rom/dsp/*.inc`, ROM-backed,
  not in git).
- A large set of later overlays (field, battle, comms). 344 overlays
  should eventually be linked statically or loaded from a native
  overlay table, not left as DS overlay files the ARM9 swaps by hand.

Library compile failures (see gitignored `build/n3ds/compile-report.txt`)
are mostly MWCC `asm { }` blocks, a few `SDK_VERSION` macros GCC parses
differently, `lib/nitro/src/mb/mb_wm.c`, and the missing DSP images.

Two game files have a `PBW2_N3DS` branch so GCC can compile them:

- `src/gfl/arc_tool.c`: the one MWCC asm function is C for the 3DS
  build. The seeks match the assembly.
- `src/field/script/trainer_script.c`: GCC rejects a file-scope array
  sized by a `const int`. The 3DS build uses a macro of the same value.

### Compositor logs

Useful Azahar / host lines when debugging 2D: `vram upload BG2/3`,
`vramcnt on/+60`, `mode5-on/+60`. Mode-5 16bpp DC bitmap: `BGxCNT` bit 7
set = bitmap, bit 2 set = 16bpp direct (bit 15 opaque). Direct-color
black with bit 15 set is visible. Indexed bitmaps use palette index zero
for transparency. Affine sampling uses BGx PA–PD and BGxX/Y (20.8).
PA/PD default to `0x100` until the game writes the transform.

CDEMO `boot_proc` queues overlay 264 twice (GF logo `demo=0`, then
opening `demo=2`). An immediate return usually means the script hit
`CDEMO_CMD_END`, not a missing overlay — check
`[overlay] GFL_OvlUnload id=264` spacing and `[GX] disp trace` for VRAM
growth during `CDemo_LoadMovieFrame`.

### Maintainer pointers

These name machine paths and public sources. They do not contain dumps,
saves, or keys.

- [docs/research/RESEARCH.md](research/RESEARCH.md)
- [docs/research/PLAN-initial.md](research/PLAN-initial.md)
- [docs/research/BOX-HANDOFF.md](research/BOX-HANDOFF.md)
- [tools/box/build-matching.sh](../tools/box/build-matching.sh)
- [tools/box/azahar-smoke.sh](../tools/box/azahar-smoke.sh)
- [tools/box/patches/pokebw2-345b790-delinks-rename.patch](../tools/box/patches/pokebw2-345b790-delinks-rename.patch)
  — the 66 delink renames, already applied in this tree

`scripts/check_delinks.py` reports 0 missing. Both arm9 `delinks.txt`
files name real sources (66 paths each under `src/system/savedata/`,
`src/system/iss/`, `src/pml/`).
