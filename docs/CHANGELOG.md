# Changelog

What changed in the New 3DS port, newest first, one line per merged pull
request. Earlier work (before #50) is in the git history and in
[archive/HANDOFF-2026-12-02.md](archive/HANDOFF-2026-12-02.md). Player-facing
notes: [RELEASE_NOTES.md](RELEASE_NOTES.md). Add a line here with every PR.

## 2026-12-15

- Sharp text reuse never reused on hardware (build 122: every pass drawn, in Pokémon Centers and with a text box
  resting on screen): the game re-sends the same window tiles every frame, and each upload with ink moved the
  text revision the reuse is keyed on. With Sharp text reuse on, an upload identical to what that tile already
  holds no longer moves the revision, and a second `[PRES]` line says why each drawn pass was drawn. Setting off:
  no change.
- Core layout: new value GAME+SOUND 2 for `core_layout` (SYSTEM "Core layout (exp.)", next launch). It is GAME CORE
  2 with the audio worker on core 2 beside the game thread instead of on core 0 beside the 3D worker. Build 122
  (GAME CORE 2, audio on core 0 since #117): routes ran ~20 fps with the 3D worker busy ~31 ms a frame, where
  build 117 ran ~27 fps at ~24 ms with similar triangle counts. CLASSIC and GAME CORE 2 are unchanged; the boot
  log's core layout line now names the audio core separately.
- Logger: every log begins "[LOG] previous run: <fate>", and the boot-time failure-keyword scan matched the word
  "failed" in that line, so after one failed run every later run was classified failed and each boot moved a clean
  log over `log_crash.txt` (build 117: seven runs that logged an error lost their logs). The scan now skips that
  line, and error lines read `[TAG] ERROR: ...` so the line that failed a run can be found. No setting: it changes
  only which file the previous log is kept in and the text of error lines. Host test `n3ds/tests/log_rotate.c`.
- Core layout GAME CORE 2 moved the audio worker to core 3 with the other helpers, and the 3DS system takes about
  20% of core 3 in gaps up to 7 ms (boot `[PERF] core steal`). Build 117 logs: the mixer's slowest block grew from
  1-2 ms (CLASSIC, audio on core 2) to 9-23 ms, and up to 12% of the 10-second blocks came late, which Nathan
  heard as a small audio stutter. The audio worker now runs with the 3D worker in both layouts (core 2 CLASSIC,
  core 0 GAME CORE 2). CLASSIC is unchanged.
- Slider-up 3D in one pass: with the 3D slider up and the GPU compositor on DRAW, the 3D worker drew and composed
  the left eye, waited for the GPU to finish it, then walked and drew the right eye (build 117: worker busy
  ~22 ms per frame with the slider up against ~19 ms down, routes 21-25 fps). New setting `stereo_one_pass`
  (SYSTEM "Slider-up 3D in one pass (exp.)", off by default): the right eye is walked straight after the left into
  the same vertex arena and one GPU frame draws and composes both, with no wait between the eyes. A `[GPU]` window
  line counts the frames that drew both eyes at once and the ones that took two passes.
- Sharp text reuse: while sharp text is up over a GPU-composed field frame (nurse, mart or PC menus, text boxes),
  the port drew the whole main-engine 2D again on the CPU at every present to get the text ink (build 117, Floccesy
  Pokémon Center: 2-6 ms per present, on core 0 beside the 3D worker in GAME CORE 2). New setting `text_reuse`
  (SYSTEM "Sharp text reuse (exp.)", off by default): when every 2D input (registers, palettes, VRAM banks, OAM,
  text revision) is the same as the last ink pass and the game composed nothing new, the last pixels and ink are
  reused. A PRES line every 240 ink passes counts passes, reuses and draws.
- 3D frame draw timing and faster triangle setup: the game thread draws each GPU 3D frame after the VBlank wait,
  and in the Floccesy Pokémon Center (about 1,250 GPU triangles a frame, routes 250-290) the main loop's render
  time was 10-14 ms against 4-6 on routes while the 3D worker's wait stayed the same (build 117). New `[PERF]`
  line every 240 drawn frames: setup, textures, triangle walk and finish time per frame. New setting
  `gpu_walk_fast` (SYSTEM "Faster triangle setup (exp.)", off by default): the walk multiplies by reciprocals
  instead of doing five of its six float divisions per vertex.

## 2026-12-14

- Faster 3D slider: with the 3D slider up, the stereo recorder used to record every frame for a right-eye replay that
  only CPU-drawn frames can use, and while a frame records the 3D hand-off and the queued swap stand down, so the
  game waited for the 3D worker at every swap (build 116: map draw 14-18 ms instead of ~3, most ticks 2+ VBlanks
  late). New setting `stereo_fast` (SYSTEM "Faster 3D slider (exp.)", off by default): a frame records only when
  the last publish could have been replayed. The `[G3THR]` hand-off line counts the slider frames not recorded.
  Host test `n3ds/tests/stereo_fast.c`.

## 2026-12-12

- Field stutter: new setting `core_layout` (SYSTEM "Core layout (exp.)", off by default, next launch). GAME CORE 2
  runs the game thread alone on core 2 instead of core 3, which the 3DS system shares (build 110: core 3 lost
  ~9% to other threads and hitch frames ran the same work 2-3x slower); the 3D worker moves to core 0 and the other
  helpers to core 3. New `[PERF] game ticks` line every 4 s counts main-loop ticks that ran one or more VBlanks
  late, and `[3DS] core layout` at boot says which core runs what.
- 3D queue fast path: with the 3D worker thread ON, the game thread and the worker stop taking the queue's
  counters from each other on every 3D command (own cache lines, tail read and published in batches), and the
  vertex's VRAM bank check reads two words. Same picture. Setting `g3_queue_fast`, SYSTEM "3D queue fast path
  (exp.)", off by default. New `[PERF] map draw 4 s` line: map draw time per drawn frame and game-thread time
  per 3D command, to compare off and on.
- Bigger texture cache: 4096 PICA texture slots instead of 1024, found through a hash index and a use-ordered
  list instead of scans, and keyed by texture content, so a texture whose VRAM was written again with a
  picture already loaded is reused instead of converted again. Setting `tex_cache_plus`, SYSTEM "Bigger
  texture cache (exp.)", off by default. New `[GPU] texture misses this window` line says, in both modes, how
  many uploads were the same picture under an older VRAM write and how many were textures evicted lately.
- Fewer 3D waits on VRAM writes: with the 3D worker thread on, a VRAM write that no queued 3D record can read
  (2D graphics, or a bank the 3D does not map) goes ahead without draining the queue first; writes to the 3D
  texture banks still wait. Setting `g3_vram_skip`, SYSTEM "Fewer 3D waits (exp.)", off by default. New
  `[G3THR]` line counts, in both modes, the writes made with 3D queued by kind and how many went ahead.

## 2026-12-13

- Build fix: main from PRs 108-112 stopped compiling `src/system/main.c` (Builder: game 1217/1218, missing
  `game_main.o`), because the game's C is compiled without `PBW2_LINK_GAME` and `PbW2_G3QueueFast()` was declared
  only inside that block of `g3_intercept.h`. Its declaration now sits outside the block. No behaviour change.
- 3D hand-off: with the 3D worker thread on, the game thread follows only the matrix commands and box tests
  and hands every FIFO send to the worker as it came (whole packets), instead of decoding and recording each
  command with its matrices; the worker keeps its own copy of the matrix state, checked against the game
  thread's every 32 records. Setting `g3_handoff`, SYSTEM "3D hand-off (exp.)", off by default; not used while
  the 3D slider is up. New `[G3THR]` hand-off line. Host test `n3ds/tests/g3_handoff.c`.

## 2026-12-09

- Stock defaults are now the owner's everyday config, for the public release: fit + sharp scaling, stereo
  parallax, GPU compose 3D/blends/effects, 3D worker thread, 60 fps field, CPU mixer with the original sound
  driver (Loudness CLEAN, DS voice limit), following and overworld Pokémon, C-stick as D-pad, hunt counter and
  page, Battle Y info, zone and boot prefetch, low battery warning and the online check. `battle60` stays off.
  Settings already in a `config.txt` keep their values. README rewritten for players.

## 2026-12-08

- 60 fps battles: battles run at the DS's 60 ticks a second by drawing their 3D on every second tick, with the
  in-between 3D picture between (setting `battle60`, SYSTEM "60 fps battles (exp.)", off by default).

## 2026-12-03

- #85 Keep the encounter transition's screen capture under the GPU compositor (the swirl into
  battle drew nothing, in software at ~9 fps).
- 3D slider in the field on the GPU: stereo pairs with blends, brightness or translucent 3D compose on the GPU
  (`gpu_compose_stereo_blend`, SYSTEM "GPU compose 3D blends", off by default; needs `gpu_compose_stereo`).
- #79 Draw rain and haze fog on the GPU fog unit (rain fell to ~5 fps).
- #83 60 fps field: an in-between 3D picture between field frames (setting
  `fps60`, off by default; needs the GPU compositor on DRAW).
- #82 Draw the 3D slider's two eyes on the GPU compositor (`gpu_compose_stereo`, SYSTEM "GPU compose 3D",
  off by default; needs Sharp scaling). Translucent 3D, blends and battle stereo_2d stay on the CPU.
  test-g3 "GPU compose stereo pair vs CPU".

## 2026-12-02

- Defaults: the owner's proven setup is the built-in default (GPU compositor
  on DRAW with windows, split readback, async readback); the texture-state
  cache row is removed. Short HANDOFF, this changelog and release notes.
- #76 Split the field's 3D draw and measure the game core at boot.
- #75 Convert a door's new textures on three cores at once.
- #74 Draw the bottom screen on the GPU compositor.
- #73 Shorten the in-game save pause.
- #72 Serve cached file reads without reopening files on the SD card (zone swap hitches).
- #71 Stop the follower feed reloading species data every second (overworld stutter).
- #70 Split the game update by subsystem in the stutter log.
- #69 Sound pass 3: Loudness setting with a look-ahead limiter.
- #68 Sound pass 2: CPU mixer with the DS sound chip's math.

## 2026-12-01

- #67 Sound pass 1: DS clamp, envelope decibels, proven pitch defaults.
- #66 Sharp text on the GPU compositor, and a stutter breakdown in the log.
- #65 Compose door transitions on the GPU.
- #64 Fix the flat Pokémon Center and the area preloader.
- #63 3D worker thread: finish the frame during the VBlank wait.
- #62 3D worker thread on core 2 (off by default).
- #61 Deferred raster submission, step 1 of the 3D worker thread.
- #60 Default shell links again; test targets build on their own.
- #59 Display defaults on (GPU geometry, widescreen 3D, sharp text) and port rules aligned with SoulSilver.
- #58 Interiors: texture-state diagnostics and texcoord hardening.
- #57 Deep audit: port-layer bug fixes, stub implementations (Mono, bag sort).
- #56 Run 37 bug-fix pass: frame pacing, full bottom screen, battle Y page.
- #55 QoL pack C: hunt sidecar, ZR hunt page, first Battle Y info overlay.
- #54 QoL pack B: DS soft reset, fast text, hold-B and auto-advance, auto-run.
- #53 QoL pack A: 3D strength, sharp menu text, follower slot, date effects, screenshot dump.

## 2026-11-30

- #52 GPU compose windows, lighting memo table, battle-bottom wide edge, low notes.
- #51 Fix a battle hang from #50: flush the command list before the alpha-blend compose split.
- #50 GPU 2D alpha blends and an exit crash fix in the GSP thread.
