# Handoff

Self-contained notes so another agent can take over this New 3DS port.
Phases: [PLAN.md](PLAN.md). Build extras: [BUILDING.md](BUILDING.md).
Short rules pointer: [AGENTS.md](../AGENTS.md).

## GPU compositor: brightness effects (branch claude/project-thread-6zhb5p)

Base: main 04cbd760c (#76). Census logs (build 47 onward) show the battle (overlays 87, 165, 33) vetoed on `effect` in nearly every frame with BLDCNT `00c1` BLDY 6: the 3D layer darkened during move animations. The field fades use `00c8` (BG3 darkened, BLDY 1-14).

- **Setting** `gpu_compose_bright` (SYSTEM "GPU compose effects (exp.)", default **off**). Off: both paths exactly as before.
- **GPU pass** (g3_pica.c `gc_draw_brightness`): a brightness frame goes through the stencil pass (`gc_emit_blend`). Stencil bit 0 holds "the pixel's top layer is a BLDCNT target" (the runs' `second`, `bg0Second`, `backdropSecond`, as alpha keeps "is a second target"); after every layer, the 3D layer's whole-screen quad in white (up) or black (down) is mixed in by BLDY/16 where the bit is set, and with windows only in regions whose WININ/WINOUT effect bit is set. Margins: the 3D layer or the backdrop, as the CPU's native loop.
- **CPU** (ds2d_compose.c `native_brightness`): with the setting on, a brightness effect no longer drops the native top (BG0 as a target used to veto it, so battle dimming fell back to the DS-resolution picture), and the native top is brightened per native pixel by its own top layer. This is the GPU pass's reference and the CPU fallback.
- **Stays on the CPU:** the bottom screen with an effect, a window touching the DS edge whose effect bit differs from the outside's, and frames with sharp-text glyphs on a brightened BG.
- **Rounding:** the GPU blends in 8 bits; brightened pixels can be one level apart per 5-bit channel (offline check of every colour and factor: max 1).
- **Test:** test-g3 "GPU compose brightness vs CPU" (24 states: the battle's literal 00c1/6, the field's 00c8, random up/down targets and factors, windows; setting off stays on the CPU with no native top).

Hardware to check: SYSTEM -> GPU compositor DRAW, GPU compose effects on; a battle with a few moves. The `[GPUC] draw` line should no longer list `subset` for most battle frames, and the census `effect=` count should drop.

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

## Deep audit of the port layer (branch grok/deep-audit)

Base: main d09eb89205 (#56). Scope: n3ds/, the shims, and the PBW2_N3DS hooks. Hardware logs: Run 38 (`log.txt`, `small1.txt`, `small2.txt`, and a photo of the Pokémon Center).

- **Bug fixes**
  - `MI_CpuMove` was `memcpy`, which is undefined for overlapping copies. Its only callers, pokemontrade_3d.c's palette shift and wifilist.c's list insert, both shift up in place, so it is now `memmove` (same mapping and LCDC notes).
  - `PbW2_FollowerLoadFloor` closed two uninitialised `Narc`s on its early failure paths (a free of garbage); they are now zero-initialised.
  - `OS_Terminate`, and `OS_ResetSystem` with soft reset off, busy-spun a core at 100% with nothing logged. They now log `[OS] ...: game stopped in place` and sleep.
  - `PbW2_ConfigInit` leaked the previous config lines on re-init.
- **Stub implementations**
  - `NNS_SndSetMonoFlag` and `NNS_SndSetMasterVolume` were empty link stubs, so the game's Options **Sound: Mono** setting did nothing. They now set NDSP mono/stereo output and the master volume (audio.c), and are re-applied if NDSP starts later.
  - `MATH_QSort` returned without sorting, so the bag's sort buttons (bag_item.c, itemmenu.c) did nothing. It is now a C port of the SDK assembly (lib/nitro/src/math/math.c: same pivot shift, scan order and push order, so ties land as on the DS). It is generated by `scripts/n3ds_gen_nitro_stubs.py`; edit there, not nitro_stubs.c.
  - `SVC_GetCRC16` had the wrong signature and wrote 0. It now matches svc.h (CRC-16, poly 0xA001, seeded). There is no linked caller today.
- **Stubs left as they are, proved safe**
  - `MIi_UncompressBackward`: only the DS overlay loader/crt0 call it; neither is linked.
  - `NNS_SndStrm*`: voice chat only.
  - `RTCi_ReadRaw*`: only the TWL rtc_api_ex path, which is not linked.
  - Camera / WM / IRC / VCT / MB / NWM: no hardware.
  - The PXI, CP-divide and NVRAM stubs fail fast or are pure, and are logged once (`PBW2_STUB_LOG`).
  - There are no TODO/FIXME/HACK/XXX markers in n3ds/, and every config key is read.
- **Static analysis** (devkitARM gcc `-Wall -Wextra -fanalyzer` over the 75 port .c files)
  - The remaining reports are false positives: the fs_host probe "leak" (the file is closed), a g3_pica linker-symbol subtraction, and the mi_host NULL/overlap paths, where the DS copies are forward copies and the callers never pass NULL.
  - Game build: 0 warnings.
- **Tests: all 7 programs now pass** (test-g3 37/37, wave, present, input 3/3, rtc, seq-voices, follower). The four old failures were stale tests, not port bugs:
  - present "game fit" expected a blend column, but sharp scaling has been true nearest since the SoulSilver present.
  - input "Display preferences" used the old file path and semantics; it now covers the toggle round trip, staged `.tmp` migration and truncated files.
  - seq-voices "quiet mix" expected linear-era rounding. The DS sums decibels and clamps at -72.3 dB, which seq_player.c does; seq_player.c is unchanged.
  - g3 "PICA texture eviction re-init" expected a zone change to evict, but since Build 30 a zone change keeps the content-keyed cache. Whether it passed depended on the cache's state. It now checks both contracts: zone change = resident hit; `PbW2_PicaInvalidate` = fresh re-init.
- **Run 38 analysis**
  - `[PACE]`: 46 windows, 12,460 presents, 132 forced, 3,092 held vblanks and 328 timeouts. The timeouts and forced presents cluster in loading (up to 11 timeouts in a window); field windows show 0-4. Pacing behaved.
  - `bottom_fill=1`; the bottom layouts logged are none, battle-edge and edge, and nothing is refused.
  - Clean exit (`[LOG] errors=0`), and small1 shows boot 39 `prev=clean`.
- **Pokémon Center ("playdoh" interior, ~27 fps): investigated, not fixed in this branch.** See the perf catalogue.
  - The log shows every material textured in zone 446 (34/34, formats 0x5e), with no refusals and no upload failures.
  - The photo shows untextured-looking flat surfaces, **and no Nurse or player sprite**.
  - The old codex/muse-playdoh-v2 fixes (no in-place overwrite, prove the byte budget, invalidate on G3DSysCreate) are all in main in another form (delete+re-init; content-keyed cache).
  - This could not be reproduced in Azahar: there is no save near a Center on the box.

Hardware to check:
- In the Options menu, set Sound to Mono: the audio collapses to centre, and Stereo restores it.
- Sort the bag (Items/Medicine pockets, the sort button): the items reorder.
- The Pokémon Center A/B: look at the room with SYSTEM → GPU geometry on and off. Note whether textures and the Nurse/player sprites appear in either, and send a photo of each.
- Trade screen palette fade and the Wi-Fi list (the MI_CpuMove users), if reachable.

## Run 37 bug-fix pass (branch grok/bugfix-run37)

Base: main 2c8b2a8ffe (#51-#55). Hardware logs: Run 37 (`log_b.txt` in that drop is a byte copy of Run 36's log).

- **Frame pacing** (`frame_pacing`, SYSTEM tab, default **on**). The host used to present on every LCD vblank, whatever state the game thread was in. In Run 37's field scenes, `[PERF] LCD 60 fps` came next to `[PERF2] main-loop` 162-189 frames per 4 s (about 41-47 game frames/s). So half-updated and repeated states went out at an uneven cadence, and movement looked jittery at a high fps. Now the game thread marks its frame boundaries (`Pbw2_FramePace*` in game_present.c, called from `OS_WaitIrq` and the src/system/main.c loop; it never waits). The host presents each finished game frame exactly once, right after its vblank transfers and render are done (waiting at most 12 ms after the vblank). Vblanks with no new frame keep the picture. After 4 held vblanks a present is forced (loading screens). A `[PACE]` line every 8 s gives presents, forced presents, held vblanks, waits and timeouts. Off = the old loop. Note: the FPS counter now reads the real game rate (e.g. ~46 rather than 60).
- **Bottom screen fill** (`bottom_fill`, LOOK tab, default **on**). The bottom is always scaled 5/4 to 320x240 (full panel, true 4:3, like SoulSilver), in every scene. This includes those with a wide bottom table (battle 170, 149, 162, 264, 33, 80), which used to blit 320x192 1:1 and leave 24-row black bars. It also applies with LCD fit off. Touch mapping follows. Off = the old behaviour.
- **Battle Y page** no longer stays open after the battle ends. It used to cover the field and swallow every button until B. The hunt and battle pages now start below the FPS block when the counter is on, and draw in both eyes in 3D.
- **Wave arena** grew from 2 to 3 MiB. Run 37 filled 2 MiB once on the title screen (l.293), and a voice fell back to its own buffer, allocated on the audio thread.
- **Host tests now build again** (they did not on main): test-present (config/log stubs, a fill touch check, the failing check named), test-rtc (VRAM hook stubs; PASS), and test-seq-voices (current tie signature; checks of the removed envelope helpers dropped). The input test build no longer warns. Still failing, and pre-existing, left for a later pass: test-present "game fit", test-input "Display preferences" (the same failure on main), and test-seq-voices "quiet mix survives intermediate rounding". test-g3 is 34 PASS with the known "PICA texture eviction re-init" failure. test-wave and test-rtc PASS.
- **Removals** (separate commit): the unreferenced `Companion_NoteWild`, `Companion_ClearBattle`, `Companion_PageOpen` and `Present_Fps`, plus the write-only BG screen-upload offset tracking (`PbW2_NoteBgScrUpload`, `PbW2_BgScrUploadByteOff`, and its calls on every VRAM copy). `gpu_present` is kept: it is a live SYSTEM toggle, and its fence (`PbW2_PicaPresentIdle`) also guards the GPU compositor sets.

Hardware to check: walk in the field and on Route 19 with the FPS counter on (smooth steps, FPS = game rate), then the `[PACE]` lines. Check battle, menus, PC, Pokédex, bag, party and C-Gear for a full bottom screen with no bars, and that touch still lands. Close the battle Y page after a battle.

## Pack C — hunt + a first Battle Y page (branch grok/qol-pack-c)

Stacked on pack B (`grok/qol-pack-b` / #54). Do not merge.

Settings (all default OFF):

- `hunt_counter` (BATTLE): count wild encounters, shinies and soft
  resets in `hunt.txt` (sidecar, never the save). Off = no file I/O.
- `hunt_stats` (BATTLE): ZR opens a top-screen hunt page in the field.
  Ignored when `zlzr_mode` remaps ZR. Close with ZR or B.
- `catch_overlay` (BATTLE): Y in a wild battle opens a read-only info
  overlay (species, level, shiny flag, hunt counts). Off = Y is
  unchanged. Catch odds, damage check and trainer-party pages are
  deferred.

Mobile PC after the Hall of Fame is deferred: it needs a party-menu
chip, a box-app launch and a game-clear sidecar, which is too much
to invent safely in this pack. Type hints / IV-EV stay deferred
with that same feed work.

Hardware to try: turn hunt_counter on, enter a wild battle, confirm
`hunt.txt` appears and does not touch the `.sav`; ZR page in the
field; Y in a wild battle (and Y still unused in the field); soft
reset increments the hunt's reset count; every new row off leaves
battles and ZR unchanged.

## Pack B — soft reset and play QoL (branch grok/qol-pack-b)

Stacked on pack A (`grok/qol-pack-a` / #53). Do not merge. Audio rows
are left for Ghost. IV/EV overlay, ribbon checklist and move type
hints are deferred: they need a summary/battle publication feed and
new overlay UI (Gen 5 ribbon tables and type chart), which is too
much to invent in this pack.

Settings:

- `soft_reset` (SYSTEM, default ON): L+R+START+SELECT reaches the
  game and `OS_ResetSystem` asks the host thread to tear down and
  relaunch (CIA: `aptSetChainloaderToSelf`; 3dsx: hb:ldr), the same
  idea as SoulSilver's `P3DS_SoftReset`. Off = the historical hang.
  No SELECT=reset, no skip-intro, no automatic reset. The host parks
  the game thread, then runs the existing Shutdown path.
- `auto_run` (PLAY, default OFF): with the running shoes, B is
  inverted (run by default, B walks). Off = unchanged.
- `fast_text` (PLAY, OFF / FAST / INSTANT, default OFF): FAST is 4
  characters a frame (the game's fastest typable wait); INSTANT is
  64. Off uses the in-game text-speed option.
- `text_hold_b` (PLAY, default OFF): holding B prints the current
  box instantly and advances finished boxes. It does not pick
  yes/no or menu choices.
- `text_auto` (PLAY, default OFF): a finished box continues after
  a short pause (~0.5 s at 30 fps).

Hardware to try: L+R+START+SELECT from the title and the overworld
(and with the toggle off, confirm the hang); L+R+START still toggles
FPS and L+R+Y still opens Settings; auto-run on/off with shoes;
fast text / hold B / auto-advance on a NPC line, and confirm a
yes/no prompt is not auto-chosen; confirm every new row at default
leaves text and running unchanged.

## Pack A — look and feel (branch grok/qol-pack-a)

Ported from SoulSilver, all in-game Settings, no merge. Base is main
(72b97ca57c, after #52). Soft reset, overlays, Battle Y, hunt, Mobile
PC, quick menu, Tap to Fly, Day-Care and roamers are later packs.
Wide PC / Pokédex / summary / party / HP-box tables and compositor
stereo / remaining blends are deferred: no `[WIDE]` survey evidence
for those overlays, and no hardware go-ahead after the #50/#51
compose freeze.

Settings (LOOK / PLAY):

- `stereo_strength` (LOOK, 1X / 1.5X / 2X, default 1X = unchanged):
  multiplies the 3D-slider eye shift (historical 6 px at full slide).
  The slider still has to be up.
- `sharp_menu_text` (LOOK, default ON): documents the existing native
  Settings glyph path. Off forces the stretched 8x8 fallback.
- `follower_slot` (PLAY, LEAD / 1–6, default LEAD): which party member
  follows. Empty, egg, or fainted slots fall back to the published
  lead. Port-layer only; the feed is not written.
- `celebrations` (PLAY, default OFF): holiday and birthday particles
  on the overworld only (feed `valid` and not `scriptOwnsField`).
  Public holidays: Jan 1, Feb 14, Mar 17, Jul 1, Oct 31, Dec 25.
  Birthday dates are `birthdays=MM-DD,...` in config.txt (up to 32);
  the log records a count, never the dates. `celeb_test=1..7` in
  config.txt forces an effect for hardware checks. Credit:
  [THIRD_PARTY.md](../THIRD_PARTY.md). Hook is a weak
  `Celeb_DrawRgb565` on the 256x192 picture inside
  `PbW2_ComposeFinishWide` (both eyes, before wide layouts). test-g3
  does not link celebrate.c.

Screenshot dump is a chord, not a row: L+R+X+Y (Settings closed)
writes `shot_top.bmp`, `shot_top_right.bmp` (if the right eye exists)
and `shot_bottom.bmp` to the game SD directory, overwriting, and
swallows the chord so it cannot open Settings. The log records a
count, no dates.

Hardware to try: 3D slider at 1X vs 2X; Settings text ON vs OFF;
follower LEAD vs a later slot (and an empty slot falling back);
celebrations off vs `celeb_test=7` snow on the field, not in a menu
or battle; L+R+X+Y BMPs on the SD card; confirm L+R+Y still opens
Settings and the game is unchanged with every new row at default.

## Library and game-code optimisation (default on, awaiting hardware playtest)

GPU 2D compositor: stage 0 only (setting `gpu_compose`, SYSTEM tab,
default off) logs `[GPUC]` eligibility per 240 composes; it draws
nothing. See the perf catalogue for the plan and
[perf/grok-gap-audit.md](perf/grok-gap-audit.md) for the Run 31 census.

Run 31 (all of src/ at -O2) showed no -O2 breakage. The field's update
time is mostly GX command execution (`[PERF2] gx per frame` fifo ~7 ms);
`[PERF2] gx split est` (verbose log) splits it into vertex, lighting,
matrix and triangle work for Run 32. `[3DS] memory:` at boot logs the
heap split (GPU present declined in Run 31 on 3.5 MiB less linear).
Mega-perf-4: gx_fast also caches strip vertices' screen transforms;
`[PERF2] gx cmd est` splits the FIFO time by command class (the rest is
decode/dispatch); `PbW2_PicaGcCompose` is the compositor's PICA pass for
text BGs (test-g3 only). gpu_present costs more than the tiled CPU scaler
and cannot skip compose/readback; keep it off (catalogue "Mega-perf-4").
Mega-perf-5: `gpu_compose` is now OFF / CENSUS / DRAW (SYSTEM tab, default
OFF). DRAW composes eligible flat wide-field native frames on the GPU
(3D rendered into a texture, BG/OBJ atlas quads, margins) and skips that
frame's 3D readback and the present's main-engine compose; anything else
stays on the CPU. `[GPUC] draw (overlay N): built/asked ... cpu because:`
every 240 asks says why. Proof: test-g3 "GPU compose native frame vs CPU".
Mega-perf-6: the CPU's native 3D-over-2D blend (`PbW2_G3OverFine`) now
equals the GPU compositor's 8-bit blend, so translucent 3D composes with
DRAW too (the `3d-translucent` gate is gone; test-g3 "GPU compose
translucent 3D vs CPU"). `readback_split` (SYSTEM tab, default OFF)
converts half the 3D readback on a core-2 worker, same picture. gx_fast
adds a clip-vertex memo (`vtx memo=` in `[PERF2] gx fast per frame`).
HOME close stops waiting for a game thread stuck in the frame fence after
300 ms (catalogue "Mega-perf-6").
Mega-perf-7: DRAW also takes frames whose colour effect compose ignores
(BLDY 0 brightness, alpha without both targets / BG0; the field's usual
0x0081/0x0088) and frames under master brightness (the present applies
compose's function to the GPU picture); test-g3 "GPU compose effects and
master brightness vs CPU". Wide field adds edge-extension tables for the
surveyed uniform screens (overlay 33 top/bottom, 80/162/264 bottom).
Mega-perf-8: the "settings don't stick until I open the Bag" report was
the compositor's alpha gate, not lost settings: the game leaves BLDCNT
0x1b44 (BG0 only a second target) after battles until the field menu
writes 0x0081, and that dropped the native top and sharp text. Only BG0 as
a FIRST target vetoes now; front layers use a cover mask, blended glyphs
downgrade per pixel (test-g3 "Armed alpha keeps native top and sharp
text"; Run 34 read-out in the catalogue, "Mega-perf-8").
Mega-perf-9: GPU compositor DRAW blends one first-target BG (BG1-3)
over second targets with a stencil pass (battle 0x3d42, field
0x1b44/0x1148); the CPU native top re-blends those pixels over the native
3D so both agree within 1 level (test-g3 "GPU compose alpha blend vs
CPU"). Exit: the unparked path now stops libctru's GSP event thread
(gspExit) before the heap is released (Run 35 crash.dmp).
#51: the blend pass's split now flushes the command list
(`C3D_FrameSplit(GX_CMDLIST_FLUSH)`; flags 0 froze the first battle on
hardware). Every GPU hand-off must flush; Azahar cannot show a miss.
Mega-perf-10: setting `gpu_compose_windows` (SYSTEM, default off) lets
DRAW compose WIN0/WIN1/OBJ-window frames: stencil bits 2-3 hold each
pixel's window region (rectangles + mode-2 OBJ texels drawn stencil-only)
and every layer, the 3D quad and the blend draw once per region that
enables them (effect bit per region). A region reaching DS column 0/255
with a BG0 bit unlike WINOUT's stays on the CPU (`window-edge`), as the
wide margins follow the edge pixel. test-g3 "GPU compose windows vs
CPU". Off = mega-perf-9 exactly (windows veto). Also: the gx_fast
lighting memo is a 256-entry table (was one entry; battle hit 0/658),
battle bottom (overlay 170) and overlay 149 bottom get the wide edge
table, and `audio_low_notes` (SYSTEM, default off) lowers wave_out's
rate floor from 4 kHz to 256 Hz so sub-4 kHz notes (Kyurem, evolution
sweeps; `tests/se_rate_clamps.py`) stop playing sharp. The 48 kHz
ceiling (bends after note-on decimation) is not changed.
GPU bottom screen: setting `gpu_compose_bottom` (SYSTEM, default on, only
acts with `gpu_compose` = DRAW). A GPU-composed top frame also carries the
sub engine's frame (gpu_compose.c `build_bottom_frame`, same live state,
same text/bitmap BG and plain OBJ subset plus master brightness; windows,
acting alpha and sharp-text glyph tiles stay on the CPU). g3_pica.c's
`gc_emit_bottom` draws it at 5/4 over a 240x320 target (its own atlas
and vertices) and transfers it into the set beside the top picture. The
present takes the GPU top before kicking the sub compose; when the set
has a bottom it skips the sub engine's compose and the scaler and widens
the picture into the bottom framebuffer (`draw_gc_bottom`). Only with
`bottom_fill` and `sharp_pixels` on, where the CPU bottom is the same
nearest 5/4 map. `[GPUC] bottom` every 240 asks says how many and why
not. test-g3 "GPU compose bottom screen vs CPU".
GX fast paths (grok/mega-perf-3, setting `gx_fast`, SYSTEM tab, default on): exact
int64->float, lighting memo, clip cache on RESTORE, material memo,
whole-packet dispatch; `[PERF2] gx fast per frame` counts their use, and
`make test-g3` proves them (self-check + pixel fuzz). PLAY tab button modes
`zlzr_mode` / `cstick_mode` (off). `[WIDE] survey` lines measure screens
without a wide table. gc_atlas.c is compositor stage-1 groundwork (unused).
Wave player memory (grok/linear-budget): one 2 MiB linear arena at
audio start replaces the per-voice 512 KiB buffers that grew with
playtime (the Run 31 present decline); `[AUDIO] wave arena:` logs it.
Settings added in grok/mega-perf-2: `battery_warn` (SYSTEM tab, default
off). HOME / sleep / exit now flush the log ring (`[3DS] apt:`).

Game and library C was compiled at -O0. Now -O2 by default, with
-fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks:

- SDK trees NNS g3d/g2d/gfd/fnd, NITRO fx/gx/std/math/mi and SPL (#37, #39,
  grok/mega-perf-2; NITRO os/snd/card stay -O0: they poll hardware). Opt out with
  `PBW2_GAME_OPT_LIBS=none` (or empty).
- Game code: all of `src/` since grok/mega-perf (#40 had `src/gfl`,
  `src/field`, `src/system`). Opt out with `PBW2_GAME_OPT_SRC=none`
  (or empty); `field` = #40's three trees, or give an explicit comma
  list such as `src/gfl`. `-fno-aggressive-loop-optimizations` is added
  for the original loops that run one past an array.

The boot log lines `[3DS] optimised library trees:` and
`[3DS] optimised game trees:` record which build it is. Any bug that
appears only at -O2 (compare with an opt-out build) is a decomp UB
hazard: see the audit and the A/B in
[perf/grok-perf-catalogue.md](perf/grok-perf-catalogue.md).

## Logger (branch ghost/b2w2-logger-hwtest)

The logger is RAM-buffered for hardware testing: `Log_Line` formats
once into a 1 MB ring in memory and `log.txt` is written only at flush
points (clean exit, any `Log_Error`, an overlay-load safe point at
>= 50% full, or >= 7/8 full) — no SD I/O and no printf during gameplay.
The old logger `fflush`'d the SD file on every line (a 49,887-line
hardware log was 49,887 mid-gameplay flushes). Mode comes from
`logger.cfg` in the game dir (`mode=quiet|verbose`); default quiet on
hardware builds, verbose on `PBW2_NO_SPEEDUP` emulator builds. Quiet
keeps errors, `3DS` markers and `PERF` summaries and counts the rest
into one close summary. `Log_Error` (cold paths) marks the run failed
via `log_failed.flag` and flushes immediately; at boot the previous
`log.txt` is classified failed/crash/clean and renamed to
`log_crash.txt` or `log_prev.txt` before anything overwrites it, and
`log_health.txt` keeps an append-only boot/exit line per run. Design:
`~/workspace/b2w2-3ds-port/logger-hwtest-design.md`; verification is
REQ-15 in the test queue. Not on main until the tester passes it.

## Field frame timing

On the Nov 27 hardware run, the LCD reached 28-29 fps. Update and
composition averaged 24-27 ms in the later samples, while flush and
swap took about 0.2 ms. The handoff reports about 19 GX swaps/sec for
field GPU rendering with outlines and about 2.8 for software. The
existing LCD timer cannot attribute the game thread cost.

`PERF2` reports mean wall time for the host game update, GX submission,
the wait including the VBlank IRQ, post-IRQ transfers, and deferred
rendering in four-second windows. Match those windows with the GX
swap and fallback counts. Compare the same save, route and display
options, including outlines. Keep boot, zone loading and steady
walking samples separate. The first emulator run checked that the
counters emit through boot. Field timing still needs a route capture.

## Widescreen 3D

L+R+Y opens Display settings. Widescreen 3D defaults on. For a full top-screen
viewport it expands the horizontal clip volume by 25 percent. The CPU and
PICA200 renderers can draw 32 extra columns on each side. The compositor keeps
the original 256 columns for HUD placement and DS display capture. Eligible
PICA200 frames rasterize the world at the LCD's 400x240 resolution. The
compositor preserves foreground 2D layers over that geometry. The software
fallback scales a 320x192 picture with equal scaling on both axes.
DS window scenes keep native widescreen when a GPU image is available.
The compositor masks BG0 in the center and at the screen edges. Sharp
glyphs follow the same window visibility as their source layer.
Layer blending and capture can still
use centered 4:3 presentation. Display toggles are saved when changed.
The default-on Sharp game text option draws eligible glyphs in scaled DS BG windows at one LCD pixel per font pixel, including foreground
text over native 3D. It restores the recorded opaque background during
presentation and keeps DS window data intact. Glyph pixels with transparent
backgrounds, incompatible effects or clipping use the existing sampling path.
Text baked into OBJ sprites remains open.

PICA200 honors the GX swap command's Z- or W-buffer selection. W-buffer
frames project reciprocal W into the hardware depth range and transform
the GX clear depth the same way. The game publishes its depth mode before
submission so the software renderer can use the same depth for occlusion,
edge marking and fog. If the GPU falls back at swap time, software uses
the mode from the swap command.

Ordinary PICA200 frames use a 256x192 render target and readback.
Widescreen and wide capture share a separate 400x240 allocation. The LCD
compositor borrows the published native image while it blends the layers,
so it can skip copying all 400x240 pixels while the renderer starts the
next frame.
Texture and palette reads OR all VRAM banks mapped to the same slot.
Cache revisions include all banks contributing indices, descriptors or colors.
Texture addresses wrap across slot 3 and cache revisions include wrapped
texels. Identical LCDC uploads preserve existing textures and queued geometry. PICA
uploads write complete tiles contiguously. Evicted textures are always
deleted and re-initialised, never overwritten in place: the previous frame
is not fenced on every publish path, and in-place reuse rendered flat
single-colour materials (the "playdoh interiors" bug).
The main loop submits GPU swaps before VBlank and renders them after the
VBlank callbacks and transfers. Queued materials then resolve the current
texture and palette bindings and cache revisions. Software frames and
swaps with display capture armed still publish immediately. The first
four swaps and the eighth swap after a field zone opens log their render
path and, for deferred GPU swaps, the material bank changes.

When the GPU geometry, texture revisions, render settings and clear values
match the last GPU frame exactly, a GX swap reuses the published 3D image.
A CPU frame or scene reset invalidates reuse. The performance log separates
reused swaps from fresh GPU and CPU draws.

The LCD presenter retains an unchanged bottom image after both physical
buffers have received it. It skips the bottom redraw and data-cache flush
while the composed pixels, text metadata, and scaling options match.
Settings invalidates that reuse when it takes over the bottom LCD.

For ordinary sub-engine text modes, the compositor also keeps a snapshot of
the registers, palettes, OAM, relevant BG/OBJ VRAM and glyph metadata revision.
A matching snapshot skips 2D composition. Animated screens pause cache
attempts after repeated misses. The stationary 24-frame Azahar benchmark
used 86.6 percent fewer ticks with pixel-identical output; hardware timing
is pending.

The CPU OBJ compositor snapshots OAM once per engine, groups sprites by
priority and clips their destination rectangles before sampling. Sprite
windows use the same snapshot and keep hardware ordering.

## 0. Nov 24 follow-up — New 3DS boot and map loading

- Black 2 passes `FieldRoutine_Open` and `FieldRoutine_MapLoad` in Azahar
  and reaches `FieldRoutine_Run` in Aspertia City (zone 427, area 210).
  The host had installed a static
  geometry buffer where NNS expected a game-owned DTCM allocation.
  Releasing it corrupted the DTCM heap before the next allocation.
  The host now returns only game-owned buffers and records each FIFO
  packet once. The actor main and movement tables link from their C objects.
- The hardware log stops in map-load phase 4 while opening `a/0/1/5`.
  Its SD copy matches the file in the emulator run. The host now caps
  NitroFS at eight underlying open SD files and keeps a position per
  logical `FSFile`. The ARM11 fixture checks 24 logical files and seek
  independence across eviction. Azahar reaches phase 6 and the Aspertia
  field routine with the cache. Retest on hardware.
- The post-fade opening script (0x1e) waited for a fanfare load on a
  Nitro thread that never started. New 3DS runs both archive-load steps
  synchronously through the existing sound backend. Black 2 proceeds
  through the scripted transition from zone 427 to zone 428. After the
  dialogue, Azahar verifies movement in all four directions. Field music
  and effects now use the sequence player described below.
- A fresh Black 2 Azahar run with GPU geometry enabled reaches Aspertia
  and renders the player during the opening cutscene. That replay ended
  before free movement. Field actor resource loading now waits for a
  real VBlank. The game thread owns the DS interrupt callback and the
  LCD thread waits for scanout independently.
- Black 2 screenshots show the title logo and the legible, blinking
  `PRESS START` prompt.
  The linked build leaves boot presentation to the game. The 2D fixtures
  cover OBJ tile columns in both color depths, large text BG layouts,
  brightness modes, keypad, and native touch. Bitmap fixtures cover
  stride, clipping, wrapping, and opaque black in both color depths.
  The Black 2 New Game background also renders in Azahar.
- Both native versions link and pass relocation checks. Black 2 has
  emulator playthrough coverage. White 2 and physical hardware still
  need a playthrough. The emulator test build skips the New 3DS speedup
  request that causes Azahar to abort.

### Cartridge saves

- The game's linked backup path reads and writes the original 512 KiB
  flash image in its SD directory. Missing files read as erased flash.
  The first game write creates the image. Existing files get the same
  block and footer writes the game normally sends to the cartridge.
- Startup only inspects the save. A file with the wrong size is rejected
  instead of being resized or replaced. The game's save state machine
  receives the result of each SD write.
- Selecting New Game can create the game's own introductory save before
  field control is available. The first normal field Save records the
  player's location for Continue.
- The native build preserves the DS's four-byte alignment for the
  64-bit fields in six main save blocks. Compile-time checks enforce
  their cartridge sizes and offsets so the game's CRCs cover the
  original byte ranges.
- Azahar loads a Black 2 cartridge save through Continue and reaches
  the saved field in Striaton City with C-Gear disabled. The replay
  opens the field menu and displays the saved party.

### Black 2 graphics follow-up

- The New Game menu's red and gray background and item outlines render
  cleanly in Azahar. Full LCDC resets now clear the host's BG and OBJ
  views when all nine banks are mapped to LCDC. Previously, letters and
  tiles from the last scene remained in those views. The compositor also
  applies the menu's background alpha blend against the layer below.
- The port links the SDK camera and projection math and global geometry
  setup. Matrix and blend pixel fixtures pass on ARM11. The field uses
  world-to-screen projection for its dialogue. The Black 2 replay reaches
  movement after the opening with these changes. The map transition trace
  still includes two direct reads of the DS VBlank counter.
- The compositor applies rectangular and OBJ window masks to backgrounds,
  sprites, and the 3D layer. It samples affine sprites with their OAM
  matrices and resolves BG and OBJ ties in DS priority order. Azahar shows
  the Striaton City location banner over the field without the previous
  white bands when continuing from a cartridge save. The ARM11 pixel
  fixture covers the masks and priority order with both renderer paths.
- Layer brightness follows each engine's BLDCNT/BLDY registers and
  the visible BG, OBJ, 3D or backdrop plane. Window effects masks can
  suppress it. Bag, Options and seasonal transitions use these registers.
  The Black 2 Azahar replay activates the Striaton banner, opens Options
  from the field menu and returns to the field.
- Both versions link the SPL particle manager, emitter, and behavior
  implementations. They issue geometry commands through the existing
  GX implementation. The Black 2 Azahar replay reaches the opening
  dialogue with the real engine linked.
- The game refreshes its RTC cache through the native 3DS clock. The host
  converts the clock to Nitro's epoch so saved timestamps and field time
  use the original two-digit year.

### Black 2 geometry and rasterization

- The linked game now uses NitroSystem's `NNS_G3dDraw` and material and
  joint command dispatch. Black 2's title sends model vertex commands to
  the host in Azahar. The FIFO decoder accepts packets split across
  multiple writes and tracks projection, position, vector, and texture
  matrices. The ARM11 fixture verifies packed transforms, stack restore,
  and matrix readback. A playthrough with the model path enabled reaches
  the house and verifies D-pad movement in all four directions.
- The ARM11 rasterizer assembles and clips primitives, samples DS texture
  and palette banks, and publishes a 256×192 layer at the GX buffer swap.
  The compositor resolves main BG0 and display capture into VRAM D.
  Azahar shows Kyurem and the blue title scene on the lower screen.
- Intro and battle MCSS sprites and their shadows send packed texture
  coordinates through the GX command macro. On ARM11 this forwards each
  coordinate to the rasterizer before its vertex. On DS the macro
  expands to the original register write. The graphics fixture draws a
  quad whose first texel is transparent and checks the visible half on
  both renderers. A fresh Black 2 New Game replay in Azahar shows
  Professor Juniper and Cinccino after the reveal. Battle visibility
  still needs an in-game check.
- The Nitro SDK's immediate geometry calls reach the same host interpreter
  as packed display lists. A synchronous, conservative GX box test reports
  visible bounds to the field chunk culler. The opening Aspertia City
  flyover now shows terrain, stairs, trees, and water in Azahar. The
  field renders the buildings, paths, and NPC during the first dialogue.
  The replay with the clipping shortcut clears the outdoor scene and
  reaches the rendered house interior (zone 428), where it ends during
  the opening dialogue. Free movement with the renderer still needs a
  check. The earlier replay checked movement in all four directions before
  field visibility was restored.
  An ARM11 fixture covers box visibility, a translated box, clipping,
  depth, palette lookup, and capture to VRAM D.
- The CPU renderer approximates translucent blending. Exact capture and
  fractional-alpha composition remain open. The PICA200 backend
  uses SoulSilver's `g3gpu.c` and `shaders/g3.v.pica` as references.
- Triangles fully inside the clip volume go straight to projection.
  Triangles outside a common clip plane are discarded. The existing
  clipping pass handles triangles that cross a plane. A synthetic Azahar
  run of 12,000 small on-screen triangles used about 45% fewer emulated
  ticks with the shortcut.

### Black 2 title audio

- The title's SDK stream call opens PCM16 stream 0 in the staged
  `swan_sound_data.sdat`. The core 2 audio worker reads and interleaves
  blocks into NDSP buffers and follows the game's stop and fade requests.
  It caches 8,192 frames per channel so a stereo track with separated
  channels needs fewer SD seeks.
  Azahar captures stereo output at 32,728 Hz and silence after Start fades
  the stream. The ARM11 stream fixture covers block boundaries, seek,
  looping, and a malformed header.
- Missing DSP firmware disables the stream player while leaving the game
  playable. The hardware test needs the console's DSP firmware at
  `sdmc:/3ds/dspfirm.cdc`. The hardware log confirms stream 0 starts.

### Display settings and audio integration

- L+R+Y opens the display menu on the lower LCD. Tap a row to toggle it,
  or use the D-pad and A. B closes the menu. Each setting starts off.
  Closing the menu after a change records the choices in the game's
  `display.cfg` on SD. The next launch restores them.
  The Circle Pad cannot move the player while the menu is open. A held
  stick stays blocked after the menu closes until it returns to neutral.
  LCD fit scales to 320×240 at 4:3 and maps bottom touches back to DS
  coordinates. Top screen fit uses the same 4:3 rectangle and leaves the
  bottom screen at 1:1 unless LCD fit is enabled. Sharp scaling applies
  the equivalent of a nearest-neighbor 2× pass followed by linear scaling.
  This follows the filtering in SoulSilver's `gpuscale.c` without a
  separate intermediate framebuffer.
- Azahar verifies the menu toggles and the ARM11 fixture checks the
  default and scaled touch bounds. Wider field visibility, per-glyph
  sharp text, and native-resolution geometry remain open.
- The presenter skips the game layer behind the settings menu when
  display capture does not need it. Centered and scaled presentation
  clear the margins and overwrite the picture once per frame.
- The NDSP wave player copies cry PCM to linear memory before queuing
  it. SDAT wave and file metadata are read in two blocks to avoid
  thousands of small SD seeks on the first cry. The game checks the
  wave archive and sample boundaries before playback. Field music and
  sound effects use the host sequence player described below.
- The same SDAT INFO cache supplies sequence IDs, bank assignments,
  player parameters and the banks' wave archive references. The port
  checks record and file ID bounds before handing data to the game.
  Group lookups expose the archive's item lists. The game can register
  loaded sequence and bank buffers by file ID and clear them on release.
  Reinitializing the archive drops all registered addresses.
  Sequence load requests now copy the requested SSEQ and SBNK files
  into the sound heap. Repeated loads reuse registered buffers. Heap
  disposal clears an address only while it still points to that block.
  Wave load requests follow the bank's wave archive references and
  load whole SWAR files. All 1,949 populated wave archive entries in
  the staged Black 2 SDAT use this mode. Both dialogue
  cue 1351 and confirmation cue 1356 use a 32 kHz one-shot ADPCM sample
  on program 0, played twice at different velocities.
- WaveOut decodes DS IMA-ADPCM to PCM16 and queues a one-shot intro
  followed by a looped sustain when a wave has a nonzero loop point.
  Azahar NDSP telemetry verifies the sustain buffer wraps. The host
  sequence player uses the same sample playback path.

### Sequence player — BGM + SEs sounding (Nov 25, Ghost)

- Title cry verdict: **fixed, no fix needed.** Verified in the real
  waveform (`runs/b2w2-audio-cry-verify2/capture.wav`, 137.5 s): guest
  log `WaveOutIsPlaying ch=15 ended status=3 samplePos=21576 after
  2111 ms` — all 21,576 samples consumed (old broken runs: samplePos=0
  after 198 ms). Waveform burst onset ~41.3 s, ends ~43.5 s. The cry
  only plays when A/Start is pressed on the title screen
  (`src/demo/title/title.c:47,363`) — a verify run that presses nothing
  hears no cry at all. `audio_capture` call shape: lotus_debug takes
  `{"session": …, "command": {"operation": "audio_capture", "enabled":
  bool}}` (the bare `{"operation": …}` form fails deserialization);
  `cry-capture.py` in the Lotus driver was fixed and gained `--press`.
- New host NNS sequence player (`n3ds/nitro/seq_player.c`, ~1,100
  lines), driven by `NNS_SndMain` once per game frame: SSEQ
  interpreter (tempo/tracks, NOTE/REST, BANKPROG, CALL/RETURN, JUMP
  loops, D4/FC loops, 1- and 2-byte controls), program → SBNK
  instrument → SWAR wave → DS channel via the wave player. Real
  StartSeq/StopSeq/Pause/volume/fade/CountPlaying/GetTick/
  ReadDriverTrackInfo replace the silent stubs; `SndArc_GetPlayerInfo`
  added; the regen script's skip set was updated. Build needs
  `PBW2_LINK_GAME=1` and `DEVKITPRO=/opt/devkitpro` + tools/bin on
  PATH. Build: `black2_3ds.3dsx`, SHA1
  `f2ac00f823296da92f254a009a6d5bd9b5e3e7d4` (9,098,984 bytes, reloc
  OK).
- Verification (all LLE, `--audio-emulation 1 --card b2w2-dsp`,
  `audio_capture`): SE run (620 s playthrough) — 129 notes played, 34
  dropped, then the drops were fixed: 1351 MESSAGE 34 plays / 68 notes
  / 0 dropped, 1356 DECIDE 10 plays / 20 notes / 0 dropped, 1352
  SELECT, 1357, 1365, 1382, 2036 all 0 dropped; intro plays through to
  the field with no regression; cries Black Kyurem 2,098 ms + Cinccino
  1,401 ms, both full length. BGM run (180 s, START at 130 s) — 1171 GF
  logo 18 notes / 0 dropped (was 0/4); TITLE01 1,067 notes / 0 dropped
  / 4,825 ticks (was 18/20), stopped correctly by the START press;
  waveform shows continuous music 5–95 s, no cliff at 65 s — TITLE01
  carries the title after the stream ends. Cry at ~105 s, intro BGM
  1009 from ~110 s. PSG run (360 s) — 1387 KON 5 notes / 0 dropped,
  1383 BOWA2 6 notes / 0 dropped (were 0/4 and 0/6); 12 fmt=1 PCM16
  synth starts, 0.35–0.45 s each, volumes 10–70; intro mix continuously
  audible.
- Three bugs found by testing, all fixed: (1) wave total length is
  `loopStart + loopLen` words, not loopLen alone (verified on 8
  looping waves: `(loopStart+loopLen)*4 == data length` exactly);
  loopLen alone put the loop point past the buffer end for every
  looping wave. (2) SBNK drum-set (16) / key-split (17) entries are
  12-byte `SNDInstData` — the wave fields sit 2 bytes further in than
  first read, so every regional/range program resolved to a bogus wave
  and dropped (TITLE01's 20 drops). Entry type now dispatches
  PCM/PSG/NOISE per note. (3) Wave cap 64 KiB → 512 KiB per channel
  (`wave_out.c`): largest SDAT wave decodes to 451 KiB; 51 waves exceed
  64 KiB. Bonus: PSG (square, duty `(wave[0]+1)/8`) and NOISE are now
  synthesized in software with an ADSR envelope — the 3DS has no DS PSG
  hardware. This covers 1387/1383, whose SWARs are empty (0 samples)
  because they are PSG, not sampled.
- Open question answered: the stream is a ~24 s one-shot intro piece;
  SEQ_BGM_TITLE01 is the looping title music. Both are requested at the
  title; the sequence is the one that carries it.
- Remaining, sized not built: arithmetic opcodes 0xA0–0xBF (none in any
  inventoried sequence; a track hitting one stops instead of
  desyncing); ADSR on sampled notes (constant volume per note now; the
  synth does apply ADSR); modulation and portamento; DIRECTPCM
  instruments (fRecord 4, none in inventoried
  banks). **One re-check still open:** the 620 s run's field section
  was silent from ~320 s because the demo BGM 1102's notes were
  pre-fix garbage — the fix should have cured it, but no full
  playthrough to the field has been re-run on the fixed build yet.
- The audio worker targets fixed 5 ms deadlines. WaveOut averages source
  blocks before high-rate decimation and filters the intro and sustain
  independently to retain their original loop boundary.
- Sampled and synthesized voices use the DS stereo pan law. The
  sequencer sums NitroSDK attenuation values before applying the channel
  volume and divider. Sequence pan events and signed game pan offsets
  update voices that are already sounding.
- Tied sampled voices keep their waveform and playback position while
  SSEQ notes change pitch and velocity. The TIE command releases active
  notes before changing mode. Sampled release envelopes and tied
  synthesized PSG/noise voices remain open. Synthesized notes honor
  sequence envelope overrides, and their release starts from the
  amplitude at note-off.
- With all permitted sequence voices occupied, a finished NDSP sample
  can be reclaimed before its note deadline. New notes can replace
  equal- or lower-priority voices, with ties decided by onset order
  across all sequences. Direct wave channels are tried independently.
- Pitch bend keeps all 64 steps per semitone. Sampled notes follow
  SSEQ bend and bend-range changes as well as the game's track pitch
  requests while playing. Synthesized voices use pitch at note-on.
  The sequence player still runs from game-frame updates. SoulSilver's
  sample-boundary scheduling is a reference for improving note timing.
  That is the natural next job.

### Hardware crash — SOLVED in the emulator (Nov 25–26, Ghost)

- Nate's hardware test on f33a37eea crashed after Bianca walks into
  the house — Luma shut the 3DS down. His hardware log (4,142 lines)
  ends abruptly after `FieldmapProc_End` + `GFL_OvlLoad id=337 ok`
  (no error line anywhere); the field ran 20,215 frames in zone 427
  Aspertia City, then the proc exits and overlay 337 loads. His Luma
  dump, parsed by hand: PC `0x005da3a4`, `r3 = FAR = 0x02fffc3c`,
  DFSR 5 (translation fault, read), faulting instruction `ldr r3,
  [r3]` in `EventMapChangeCore_Callback` state 3 (CORE_RUN_CHECKS),
  right after loading the literal `0x02fffc3c`. That address is
  `HW_VBLANK_COUNT_BUF` — the VBlank counter in the DSi mirror of main
  RAM. The DSProt check macro reads it raw, bypassing the host's
  `pbw2_vblank_count()`, and on the 3DS that address is unmapped → data
  abort on the first map change (Bianca's house warp, 427 → 428).
  Siblings checked and clear (`SCFG_EXT_COPY` already excluded on
  N3DS; `MB_TIME_SEED` dead code via `mb_stub`).
- Fix (commit `121a1ec84`, 2 files): under `PBW2_N3DS`,
  `HW_VBLANK_COUNT_BUF` now names the host word
  `PbW2_VBlankCountBuf`, incremented every VBlank by `pbw2_vblank()`
  — the same pattern as the existing `PbW2_RomHeaderBuf`.
  Binary-verified: the literal is now `0x00a99fe0` (.bss), and
  `0x02fffc3c` occurs zero times in `.text`.
- Verification: 1800 s emulator run on the fixed build (`62d763a1`)
  drove straight through the exact hardware crash point:
  `FieldmapProc_End` → ov337 loaded a second time → **no crash** →
  `Field_Create enter zone=428`, `Field_Create done zone=428 area=348`,
  `FieldRoutine_Open enter zone=428`, and the new field ran its routines
  to the end of the run. The final frame is the bedroom interior — bed,
  dresser, TV, player sprite standing in the room. **Zero exceptions in
  49,887 log lines.** The DSProt check took the func path, not tamper,
  so the port's ov337 code matches the expected checksum
  (`0x9f75a8d6`). Audio stayed alive the whole run (512.6 s capture, 0
  silent windows, 1,019 notes / 0 dropped; demo BGM 1102 played 785
  notes through the long field section). The first ov337 load was
  `DSProt_Init` only, same as the hardware log's line 659.
- **Still needs a real-hardware test** (via patch-builder with this
  branch) before calling the crash closed — the emulator proves the code
  path works end to end, not that the hardware fault is gone.
- Frame rate, separate and still open: field 4.1 fps, house interior
  7.3 fps (both 0 GPU — PICA200 covers neither field scene; LCD 29
  fps). On hardware the title/intro ran ~59.5 fps GX swaps; the field
  3D is CPU-rasterized at ~4.5 fps. The fps job is the next big one
  after the crash is confirmed on hardware.

### First-battle crash + choppy music (Nov 26, Ghost)

- Nate's hardware test on 6df15a5ea (Nov 26 morning): the VBlank
  crash fix held — he got past Bianca's house warp all the way to the
  first battle, chose a Pokémon, saw the battle animations (slow but
  there). New crash right as the first battle starts (log 2,423
  lines + Luma dump; the log ends after overlay 147 load/unload, the
  screen mid-darken, mbright=0x4010). The dump, parsed by hand:
  PC `0x005c2754`, `r3 = FAR = 0x06860000`, DFSR 5 (translation
  fault, section, READ), faulting instruction `ldrh r3, [r3]` =
  `u16 color = *vram;` (fld3d_ci.c:1523) in
  `EventFieldEffect_DimCaptureColor`. The battle transition's
  screen-darkening dims the 256×192 captured frame (0xc000 u16s) at
  raw DS address `0x06860000` = VRAM bank D (LCDC view), right after
  `GX_SetBankForBG(GX_VRAM_BG_128_D)`. On the 3DS that address is
  unmapped → data abort on the very first pixel.
- Fix (commit `7bc16dbd1`): under `PBW2_N3DS` resolve the pointer
  through `PbW2_VramMap((const void *)0x06860000)` — the capture
  already lands in the right host buffer (s_lcdc + 0x60000) — then
  `MI_CpuCopy16` the dimmed 0x18000 bytes to
  `PbW2_VramMap((const void *)0x06000000)` so the bitmap BG displays
  it (the display side reads from s_bg + 0, a different buffer; on a
  real DS the two views are the same RAM). DS build untouched.
  Disassembly confirms the fixed build calls `PbW2_VramMap` instead
  of loading the raw literal.
- Verification — NOT closed in the emulator: 0 exceptions across
  every run (continue-test 1,424 lines, battle-verify 2,401, live
  steering, audio-verify 922), but the battle transition was never
  reached — Hugh's event loops identically (one line, walks off,
  re-triggers) and the starter scene (overlay 316) never fires in the
  emulator, even though it fired on Nate's hardware from the same
  save. That is a separate event/script-chain issue; a hardware test
  is the verification that matters for this fix.
- Choppy music — FIXED and verified: `SeqPlayer_Tick` ran once per
  game frame via `NNS_SndMain` with a 0.1 s dt cap, so a game-thread
  stall skipped seconds of music (worst gap 4,036 ms on hardware).
  Fix (commit `cf005a744`): the core-2 audio thread drives
  `SeqPlayer_Tick` at ~60 Hz; the game-thread `NNS_SndMain` is a
  no-op while the audio thread owns the tick, with fallback to the
  game thread if NDSP never starts. Threading: one static LightLock
  in seq_player.c (tick + public entry points; the delegators don't
  take it — LightLock is non-recursive) and its own LightLock in
  wave_out.c, lock order seq→wave. 600 s audio verify: ZERO
  sequence-update gaps over 100 ms, 0 exceptions, field BGM
  continuous while GX dipped to 7.5 fps with 53 overlay loads.
- Side finding: once the Trainer Card is open, no button closes it
  (B/X/A/START/SELECT all fail) — possible port bug, not
  investigated.

### Hardware follow-up

- The core 2 worker advances sequences on each 5 ms audio buffer poll.
  Sequence fades still use 60 Hz wall-clock frames. When a sequence
  drops notes, its summary reports how many failed during sample lookup,
  synthesis, channel allocation or NDSP queuing.
- The rasterizer defers resolving texture banks and VRAM revisions until
  a triangle passes GPU culling, and reuses that state for the remaining
  triangles in a clipped polygon. A synthetic mixed-winding textured
  scene in Azahar used 13.5% fewer ARM11 ticks with the same image hash.
- The next Black 2 New 3DS run loads the first battle overlays, returns to
  the field and reaches zone 435. It has no logged sequence update gaps
  over 100 ms. Sequence 1086 still reports 64 dropped notes.
- The log ends during Pokémon Summary initialization after overlay 207
  loads. The Summary text setup now maps the sub-screen palette writes
  through host VRAM. A new hardware run is needed to confirm the stop.
- SDMC requires the destination of a file rename to be vacant. The
  display settings writer stages the complete record before replacing the
  old file and recovers the newer record after an interrupted replacement.

### Music in tune — decimation fix (Nov 26, Ghost)

- Nate's hardware report on the merged main (2616ee9a): music "outta
  tune still and choppy like layers are missing". The gap problem was
  already fixed (zero gap lines on hardware); this was pitch. The
  wave player clamped every NDSP channel rate to 48 kHz, but the DS
  raises a sampled note's pitch by playing its wave faster than its
  native rate — high notes need up to ~93.5 kHz. Field BGM 1104 had
  265 of 2,024 notes flat (13%, worst 11.55 semitones); seq 1086 had
  58 of 835 flat (worst 4.38). Bass and harmony played in tune while
  the lead went flat, which reads as the lead layer missing.
- The clamp was not just lifted: a bare NDSP probe showed the DSP
  honors 93 kHz in tune but 140 kHz comes out an octave flat, with an
  erratic boundary (96k/104k/120k/131k at half or third pitch, 112k/
  128k fine) — a Teakra resampler artifact that may or may not exist
  on real Nintendo firmware. So the fix decimates: `NNS_SndWaveOutStart`
  downsamples the decoded PCM by 2/4/8 while the raw rate exceeds
  48 kHz (pitch-preserving by construction) and sets the NDSP rate to
  raw/k. `SetSpeed` divides by the stored factor so pitch bends stay
  in tune. Notes at or below 48 kHz are untouched; PSG never
  decimates. Extreme notes lose the top octaves of the source
  spectrum, but the pitch becomes exact. (Commit `a6fc0538b`, rebased
  onto main 420ff9d98 as `7331892b3`, wave_out.c only.)
- Verified in the emulator (300 s field-BGM run, 0 gaps, 0 exceptions):
  loop-aligned spectrum shows the energy moved from the wrong pitches
  to the right ones (note 92's in-tune 1661 Hz up, its clamped 852 Hz
  down ~5x). The rebased build matches the first fixed build within
  ~6% on every band. Hardware confirmation is still the final word
  (real DSP behavior above 48 kHz is unknowable from Teakra).
- The 64 dropped notes on seq 1086 are faithful, not a bug: drum note
  71 sits outside the drum set's 68–70 range, so no instrument exists
  and the real NNS would skip it too. Do not "fix" it by clamping to
  note 70.

### Party-list exit crash — DSProt tamper path (Nov 26, Ghost)

- Nate's Luma dump (crash_dump_00000012) from closing the Pokémon
  (party) list: NULL dereference in `PokeListProc_Exit`, at the
  `return *ret` after `DSPROT_CHECKED_RUN` (pokelist.c:82). The macro
  checksums `DSProt_CallRunChecks` against the original DS overlay
  bytes (`DSPROT_CHECKSUM`); the host symbol is a link stub whose code
  can never match, so the macro always took the tamper path and
  dereferenced `DSProt_CallCrash`'s return value, which the void stub
  left as NULL (FAR = 0).
- Fix: under `PBW2_N3DS`, `DSPROT_CHECKED_RUN` runs the callback
  through the host `DSProt_CallRunChecks` directly, with no checksum.
  `DSProt_CallRunChecks` now has its real signature and returns what
  the callback returns (the anti-piracy checks have nothing to check
  on a BYO-ROM host); `DSProt_CallCrash` is typed and returns NULL
  for its remaining direct callers, which ignore it.
  `DSPROT_CHECKED_CALL` (map change) is unchanged — its tamper
  callbacks are the working continuation there.
- Verified in the emulator on the Pokémon Center save: the party
  list opens and exits cleanly (it crashed on exit before the fix).

### Experimental PICA200 geometry

- Enable **GPU geometry (experimental)** under L+R+Y. The default is
  the CPU rasterizer. The host batches projected triangles and draws on
  a PICA200 color/depth target. It queues the transfer back to the
  256×192 layer so existing BG0 composition and title VRAM capture can
  consume it. The DS compositor and LCD scaling still run on ARM11.
- A bounded texture cache keeps PICA textures across frames. LCDC DMA,
  CPU transfers and display capture update VRAM page revisions. Cache
  entries track texels, compressed block descriptors and palettes. The
  title reuses all 15 textures on its second GPU frame. The fixture
  covers depth, clipping, indexed textures, palette cache hits and
  invalidation, and capture to VRAM D. Azahar shows Kyurem, the blue
  title scene and the opening Aspertia field through the GPU backend.
  The 120-frame Aspertia sample records 4,962 texture cache hits and
  58 uploads.
- PICA uploads reverse the tiled row order to retain DS texture
  orientation. Negative repeating UVs shift by a whole repeat period,
  including the two-period mirror case. The fixture checks an
  asymmetric texture on both axes and an updated 4×4 descriptor.
- The GX interpreter generates signed, fixed-point texture coordinates on
  TEXCOORD, NORMAL, or vertex submission, according to the material's
  mode. Both renderers consume these coordinates. The fixture checks
  both axes and verifies when the texture matrix is read.
- NORMAL shades vertices from the enabled GX lights and the current
  material, using the vector matrix, diffuse and ambient terms, emission,
  and the optional shininess table. Both renderers use those vertex colors.
- Mixed-alpha textures write depth for opaque texels. Fractional texels
  write depth when the polygon requests it. Textures with only one alpha
  class use one draw pass. LCDC uploads that overwrite a queued texture
  replay those triangles before the bytes change.
- Translucent polygons with the same GX ID contribute once per pixel
  until another ID or an opaque fragment replaces it. PICA stores the ID
  in stencil. Alpha-zero fragments leave the stencil and depth intact.
- GX decals use texel alpha to select the color and polygon alpha for
  coverage. PICA draws decals with zero or full texel alpha. Frames with
  fractional decal texels use software for the DS fixed-point blend.
- The host reads the GX alpha-test enable and reference at the start of
  each frame. Fragments at or below the reference are discarded. An
  enabled test with fractional polygon and texture alpha uses software
  to reproduce the DS's five-bit multiplication and cutoff.
- Toon shading samples the GX table with interpolated red intensity.
  Highlight mode adds the lookup color to the textured or untextured
  intensity. Fog uses the per-pixel flag, density and Z or W depth, and
  honors color-plus-alpha and alpha-only modes. The host resolves these
  effects in software when the GPU setting is enabled.
- Shadow mode uses a depth-fail mask and rejects the occluder's polygon
  ID. The CPU handles the shadow pass when the GPU setting is enabled.
- Edge marking selects the palette entry from the nearer polygon's ID
  at a depth boundary. The software pass colors those edges before fog.
  Dual-layer anti-alias coverage and exact depth testing remain open.
- Source A 3D capture copies the visibility bit with the color. Source
  A/B blending ignores contributions from invalid pixels. Capture
  offsets wrap within the destination bank. The synthetic fixture
  verifies these cases through both rasterizers and detects unintended
  CPU fallback. See [BUILDING.md](BUILDING.md#geometry-regression-fixture).
- GPU preparation can fall back to CPU rasterization for that frame.
  Hardware timing, 3D blending parity, direct GPU composition, wider
  field visibility and native-resolution render targets remain open.
- PICA200 submission flushes the geometry command list and its dirty
  vertex and texture ranges. The readback remains in queue order.
  Hardware logs report mean submit and readback time every 120 completed
  GPU frames, along with the first occurrence of each software fallback.
  The LCD log also reports presentation rate and mean compose and swap
  times. Text backgrounds decode screen entries once per visible tile span
  and convert each palette once per layer. The R4 Continue replay confirms
  that Striaton enables DS edge marking and still uses the CPU renderer.
  In the stationary Striaton scene, Azahar measured about 48.5 ms of LCD
  update and composition before the tile change and 29.3 ms afterward.
  These are host presentation timings. Physical New 3DS timing is pending.
- The GX swap log measures the rate of complete 3D frames and counts how
  many used the GPU and CPU. The software rasterizer reuses its edge
  calculations per row, skips texture math for untextured polygons, and
  floors signed texture coordinates without calling `floorf` per texel.
  Transparent texels in shadow polygons leave the underlying pixels
  intact. The CPU and PICA200 fixtures cover that shadow case.
- In the display menu, **GPU 3D without outlines** is a default-off
  performance option. It enables PICA200 and omits DS edge marking on
  frames drawn by the GPU. If another effect needs the CPU renderer,
  that frame still draws its outlines. The graphics fixture checks
  both cases. With the option enabled, the Black 2 R4 Continue replay
  shows the player, NPC, and scenery in Striaton at 14.6–14.9 completed
  3D frames per second in Azahar. All settled samples used the GPU.
  Physical New 3DS timing is pending.
- Sequence note channels skip the per-wave diagnostics and synchronous
  log flushes. Sequence summaries and the game-facing WaveOut
  diagnostics remain available. The wave fixture verifies note playback
  through the quiet channel. In Striaton, the field music previously
  wrote 212–301 WaveOut lines per four-second sample. The repeat replay
  records zero per-note lines while the sequence player remains active.
- PICA200 vertex submission computes the reciprocal texture dimensions
  once per material. GX textures have power-of-two dimensions, so the
  same scaled coordinates reach the GPU without two divides per vertex.
- Shared quad and strip vertices carry their clip-plane mask from
  emission to triangle submission. A synthetic ARM11 benchmark in
  Azahar records 8.9% fewer ticks for quad strips and 4.9% fewer for
  independent triangles. Before-and-after framebuffer hashes match.
  With the current texture and clip optimizations, the same Striaton
  Continue replay reaches about 17 completed 3D frames per second in
  Azahar. The previous run sustained about 14.9.
- The LCD compositor skips transparent text-tile rows in both color
  depths. Bitmap backgrounds resolve VRAM and the signed affine transform
  once per layer, then step through texels in fixed point. In a Black 2
  ARM11 benchmark, direct-color and indexed bitmap composition took 69%
  and 65% fewer emulated ticks. Text layers took 13–65% fewer ticks
  across sparse and filled maps. All six framebuffer hashes matched the
  prior compositor. The graphics fixture also checks negative scale,
  shear, wrapping, clipping, palette-zero transparency and opaque black.
- PICA200 reuses the palette span of a compressed texture while its
  descriptor bank, address, length and descriptor-page revision match.
  It still checks revisions for the texels and the actual palette colors
  every frame. An ARM11 benchmark drawing a 512×512 compressed texture
  for 36 frames after warm-up used 34.5% fewer ticks in Azahar with the
  same framebuffer hash. The fixture moves a palette to another page
  and changes its color there to check cache invalidation.
- With **GPU 3D without outlines**, the Black 2 R4 Continue replay in
  Striaton now presents 30 LCD frames per second in Azahar, up from
  19 on the prior build. Settled LCD update and composition fell from
  36.1 ms to 19.1 ms. The field still produces about 17 distinct 3D
  frames per second. Physical New 3DS timing is pending.

The opening hardware replay reached Aspertia, entered the house and returned
outside. With GPU outlines disabled, sustained outdoor samples presented
56-58 LCD frames and roughly 19-22 geometry frames per second. The log
also recorded a display preference write failure.

The rasterizer alternates clipping buffers and prefetches GPU readback cache
lines. Hardware timing for these changes is pending. Sequence volume and
expression commands update held notes using their original velocity.
Black 2's title sequence (1004) disables note-wait on all eleven
tracks. The host now honors SSEQ command 0xC7: when disabled, note lengths
set voice lifetimes and explicit rests advance the track. Late updates
walk note and track deadlines in chronological order. An ARM11 parser
fixture records a chord at tick 0 and subsequent notes at ticks 3 and 5
when a single update spans nine ticks. Hardware logs summarize active
sequence updates exceeding the 100 ms timing cap. NDSP note submission
still happens during game updates; independent scheduling and sampled
instrument envelopes remain open.

### Audio follow-up — LLE unlock, title stream verified, wave player built (Nov 24–25, Ghost)

Observations from the cloud Azahar setup. The workstation captures used
the Windows Lotus worker and recorded the PCM waveform:

- "Azahar captures stereo output at 32,728 Hz" did **not** reproduce under
  HLE: `ndspInit` fails (`0xd880a7fa`) and the run stays at
  `audio_samples: 0`. A minimal NDSP probe homebrew (textbook `ndspInit`
  + 440 Hz sine) fails identically, so this is the emulator, not the
  game. No ARM11 stream fixture exists anywhere in the repo (grep: zero
  hits), so that claim cannot be traced to an artifact on disk.
- "Silence after Start fades the stream" did **not** reproduce either:
  samples kept climbing after the START press (2.99M → 3.13M → 3.62M).
  The title music plays through title → start menu.
- What unlocks audio is **LLE DSP with real firmware**: the session
  creation check demands `sdmc/3ds/dspfirm.cdc`. It fires before any
  prestage can happen, so the working setup is a persistent Lotus card
  `b2w2-dsp` (driver `setup-dsp-card.py` in `~/workspace/toolchain/lotus/`,
  firmware at `cards/b2w2-dsp/sdmc/3ds/dspfirm.cdc`) and runs pass
  `--audio-emulation 1 --card b2w2-dsp` explicitly; the global stays at 0
  (HLE default). Correct prestage path is `--prestage
  ~/workspace/pbw2-sd/3ds` (the `…/pbw2-sd` form lands the file one level
  too deep). The firmware is Nate's own DSP1 dump — it stays in the
  workspace and the Lotus card only, **never in the repo**.
- Verified sounding: stream 0 = `STRM_TITLE`, 32,728 Hz, 3,619,310
  samples over a 120 s title run, 0 dropped. A 620 s playthrough (Test B)
  reached Aspertia City mid-dialogue with Bianca, 17,957,086 samples, 0
  dropped, zero exceptions — and the title stream is the **only** audio
  that sounds in the whole run.
- Named inventory from the SDAT SYMB block (Test B, 167 AUDIO log
  lines): BGM sequences requested but silent — SEQ 1171
  `SEQ_BGM_GF_LOGO`, SEQ 1004 `SEQ_BGM_TITLE01`, SEQ 1327 `SEQ_ME_CALL`,
  SEQ 1104 `SEQ_BGM_SW_C_12`, SEQ 1102 `SEQ_BGM_SW_DEMO_OPENING`, SEQ
  1009 `SEQ_BGM_STARTING2` (SEQ 1008 `SEQ_BGM_STARTING` loaded, never
  started). SE sequences requested but silent — SEQ 1351
  `SEQ_SE_MESSAGE` x43 (the dialogue text blip, the dominant SE), SEQ
  1356 `SEQ_SE_DECIDE1` x9, SEQ 1357 `SEQ_SE_DECIDE2` x3, SEQ 1352
  `SEQ_SE_SELECT1` x2, SEQ 1387 `SEQ_SE_KON` x2, SEQ 1383 `SEQ_SE_BOWA2`
  x2, SEQ 1382 `SEQ_SE_NAGERU` x2, SEQ 1365 `SEQ_SE_OPEN2` x1, SEQ 2036
  `SEQ_SE_TOUJOU_INTRO` x1, SEQ 1656 `SEQ_SE_FLD_07` x1. Waves
  attempted: WaveArc 687 `WAVE_ARC_PV653_BLACK` (title cry, Black
  Kyurem), WaveArc 573 `WAVE_ARC_PMWB_534` (Cinccino cry in the opening).
- Wave player is built (`n3ds/nitro/snd_arc.c` — real SDAT INFO/FAT
  parsing; `n3ds/nitro/wave_out.c` — `NNS_SndWaveOut*` on NDSP, DS ch N
  → NDSP ch N+1, stream owns 0, PCM8/PCM16 one-shots, volume 0..127 +
  pan 0..127). The full chain runs end to end: SDAT parses (2290 wave
  arcs, 5197 files), waveArc 687 → fileId 3936, 21,652 bytes read,
  `WaveOutStart` PCM8 21,576 samples @ 11,025 Hz, NDSP ch 16, buffer
  reaches DONE, menu reached clean, zero Azahar errors. **But the cry's
  audible duration is UNVERIFIED**: the buffer completes in ~198 ms
  instead of the expected ~1,956 ms, and `samplePos` reads 0 once the
  buffer is DONE, so how much audio actually played cannot be told from
  the log. Concrete next step: use the `audio_capture` lotus_debug
  operation on a live session to measure the cry's duration/pitch in
  the real waveform.
- Honest-failure rules the player follows: `Start` FALSE / `IsPlaying`
  FALSE when NDSP is down; `Stop` / `WaitForChannelStop` / `FreeChannel`
  tolerate NULL and never-started handles (the cry release path fires
  even when nothing started). `snd_silent.c` keeps only the still-silent
  parts (sequences + `GetSeqInfo`/`GetBankInfo`/`GetSeqParam` dummies);
  `GetWaveArcInfo` / `GetFileSize` / `ReadFile` are real now. The five
  void WaveOut stubs left `link_stubs.c`; the regen script's skip set
  covers all eight WaveOut symbols.
- **Next job: the sequence player.** It is the whole of BGM + every SE.
  Open question unchanged: both `SEQ_BGM_TITLE01` and `STRM_TITLE` are
  requested at the title and only the stream sounds — whether the
  sequence is the same melody layered, a fallback, or something else
  still needs the sequence player to answer. ALSA capture is a dead end
  for Lotus sessions (the worker forces the bounded sink); verify sound
  via session telemetry (`audio_samples > 0`, `audio_rate ≈ 32728`,
  `audio_hash_fnv1a64` moving off the empty basis) or `audio_capture`.

### Muse handoff — Nov 24, 2026

Nate handed this job to GPT/Codex on a big model, working from GitHub main.
This snapshot pushes the local `ghost/b2w2-working` tip (4692909fd + this
note) to main as one commit; the full 31-commit history stays on that
local branch.

#### Original field checkpoint
- Branch tip: `ghost/b2w2-working` @ 4692909fd ("Slice 2j: finer logging
  around GFL_G3DSysCreate"), tree clean. The 2j change is diagnostic
  logging only — no behaviour change.
- Slice 2j build VERIFIED GOOD: 8,881,396 bytes, SHA1
  69e339f43f500e353946f2fa515727a2a2a713b0, reloc check OK.
- Boots → title → intro → boy/girl pick → both name entries → field proc
  START (CallCreateGameEntryPointEvent) → FieldmapProc_Init COMPLETES
  (Field_Create done, zone 427 = Aspertia City, area 210) at 60 fps,
  0 Undefined Instruction exceptions.
- Field Slice 1 VERIFIED: six GameData field subsystems (EventData,
  MapMatrix, FldActSys, EncountState, FieldFollow, Calendar) are real
  game code, zero stub hits.
- Intro-exit crash (VCOUNT never emulated) + post-intro halt
  (GFL_HeapFree(NULL)) fixed and verified in playthrough 12.
- Title logo renders CLEAN and correct. Opening demo renders (Oshawott
  in Aspertia City). Logo placement + double Title_Init VERIFIED FAITHFUL
  (logo-on-bottom early is correct; switch to MAIN_SUB at title frame
  1740; the real game's attract loop re-runs boot_proc).

#### Still open (priority order)
1. **Field play:** Black 2 responds to the D-pad after the opening
   transition and dialogue. Verify field rendering and controls on a
   physical New 3DS.
2. **3D parity and speed:** Kyurem renders. Verify the field across maps,
   complete the missing GX effects, and measure frame time on hardware
   with both rendering backends.
3. **QOL: still ZERO ported** (inventory: 55 features, 49 apply; the
   inventory lives outside this repo in the cloud workspace). Order once
   the field walks: settings first, cheap host-side items, wide/sharp
   after the replay.

#### Original Slice 2j verification recipe
Azahar, --new3ds, --prestage <sd-stage>/3ds, 620 s, --hold 1,
--press "$(cat slice2_press.txt)" (123 presses: A every 6 s + START
every 24 s to 360 s, then D-pad walk cycle + A every 10 s, 380-615 s),
out runs/b2w2-slice2j-verify. The 2j [field] lines pinpoint the hang
inside FieldRoutine_Open. Read the guest log at
session-scratch/sdmc/3ds/black2_3ds/log.txt; status.jsonl is the
reliable progress source (driver log is buffered). Continuous mode
captures ONLY once, at the end — the end frame of a 620 s run is the
white fade; use short runs for title captures.

#### Pickup notes
- Build: PBW2_LINK_GAME=1 bash scripts/n3ds_build.sh -j2 b2, with
  PATH=/opt/devkitpro/devkitARM/bin:$PATH prefixed (reloc-check calls
  arm-none-eabi-readelf bare). ~8-10 min at -j2. Closure:
  scripts/n3ds_link_closure.py (~2.5 min, needs nm on PATH).
  Toolchain: devkitARM 16.1.0; ROMs BYO-ROM (black2.nds IREO SHA1
  e51e6dfb..., white2.nds IRDO). Do NOT run n3ds_regen_link_stubs.sh
  blindly (rewrites link_stubs.c, destroys hand-written comments and
  typed void-stubs).
- Emulator: Lotus run-game.py (Azahar backend; is_new_3ds=true;
  Citra button order — START is 1024, not 8; lotus_input needs owner
  "live"). Lotus aborts B2W2 on both backends at the New 3DS speedup
  request (ThreadManager assertion) — use Azahar. Chunk mode reaches
  the title slower than continuous mode at the same frame count — do
  not mix frame counts.
- Hard rules: never commit ROMs/assets/saves/builds/logs; save format
  unchanged, only the game writes .sav; every new gameplay feature
  default-off in Settings (L+R+Y); no randomizer/cheats/fast-forward;
  game never resets/relaunches; no CIA; New 3DS only. Nate's bar:
  proper native from the start, no stubs pretending to work, tested
  in the emulator before it counts; hardware is the final word.
- Slice 2 closure ended at 1256 objects (from 277). The online stack
  is stubbed out (DWC/WM/IR/camera/DSP/GDS void stubs + honest
  GFL_Net "no network" returns): wifi features cannot connect; the
  field-walk milestone does not cover online play.
- After ANY VM restart: re-link /opt/devkitpro ->
  ~/workspace/toolchain/devkitpro, then sudo dpkg -i
  /var/cache/apt/archives/*.deb once the os-intent replay releases
  the dpkg lock (~4 min). 7 restarts so far; ~/workspace survives,
  /tmp does not.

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
- Do not force-push. Merges need the user's yes. Branch
  `cursor/<name>-5254` for this agent's work; open a PR to `main`.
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

## 6. Milestone history (r18–r29)

Smoke-round numbers, with the commit that landed the work:

| Round | SHA | What / lesson |
| --- | --- | --- |
| r18 | `3f11efe38e` | Present blit gated on `GameDisplayReady`. (Commit message says r17.) |
| r19 | `2807fdc71d` | Bitmap modes and engine routing. Copyright appeared on the **bottom** while `pow=0x8000`. |
| r20 | `521d12ce94` | **POWCNT polarity** inverted to the official mapping: bit 15 set → main on top. Copyright moved to the top LCD. **Keep this polarity.** |
| r21 | `29ea55d348` | Restored mode-5 16bpp (r20 had forced 8bpp; CDEMO went black). Format nits. |
| r22 | `d643f3f2a4` | Affine starfield work. VRAMCNT OFS was unmasked and could map `0x0620xxxx`. |
| r23 | `2e1ce9efb5` | Azahar load Error 1: typo in `PbW2_VramResolveArm` plus a **3dsx reloc subtype trap** — comparing host `s_bg` to `0x06000000` folded as `R_ARM_ABS32` subtype 15; `Load3DSXFile` failed. |
| r24 | `de9a8c168b` | Fixed the compare / split `arm_base`. Added `scripts/n3ds_check_3dsx_reloc.py`. Fixed VRAMCNT OFS decode. |
| r25 | `da0e30d98b` | Present / 1:1 shortcut still idle when PA was not identity. |
| r26 | `6e65130e41` | Identity-until-write for affine; title 2D and G3D scaffold. First LINK_GAME build failed on a missing `#include <string.h>` in `affine_track.c` (landed in r27). |
| r27 | `da31f5521e` | Mode-5 **512 B stride**; screen-base × `0x4000` (drop the upload-slot heuristic); CNT VRAM base; `g3_gecom_host.c` real GeBuffer / flush / `G3dInit`; `CpuSend32` to GXFIFO. CDEMO still looked like scanline garbage — the real bug was the LZ stub. |
| r28 | `8929ea2742` | **`MI_UncompressLZ8`** implemented (LINK_GAME only). CDEMO became a recognizable Game Freak logo and Black 2 opening. `Title_Init` reached. Unused `byte_off` warning removed. Top title LCD was still black. |
| r29 | `df983ab569` | **Sub VRAM window**: `PBW2_BG_SIZE` `0x00100000` → `0x00680000` so sub BG/OBJ map. Title 2D logo + scrolling ice on top, GAME FREAK line on the bottom. |

Default shells stayed 146976 / `b7c59f88` / `fd82c634` through r29.
LINK_GAME Black 2 at r29 is 1250620 bytes, SHA
`ecdc8b977bd80979e3a47f4c84f8b738fb4ac0a9` (BSS is not in the 3dsx).

## 7. Current state (after r29)

On a 90s Black 2 Azahar smoke with NitroFS staged and **no** `.sav`:

- TPC / Nintendo splash, then the copyright screen on the correct LCDs.
- Game Freak logo and the Black 2 opening movie play full-frame on the
  top LCD (CDEMO).
- `Title_Init` is reached. The title 2D logo and scrolling ice banner
  are recognizable on the top LCD. The bottom LCD shows a near-white
  field and "Developed by GAME FREAK inc."

Best stills from the last smoke live in
`/workspace/b2w2-3ds/smoke/r29/best/` (not in git).

## 8. Known issues and next steps (priority order)

The first New 3DS hardware run hit an ARM11 data abort on a halfword
write to the DS master brightness register (`0x0400006c`). The port now
routes both engines' brightness registers through `pbw2_io`, which the
2D compositor already reads. A hardware retest passed that fade and
reached start-menu setup after leaving the title screen.

The linked build passes START to the game. The shell-only build still
uses START to quit.

Immediate Nitro DMA fills and copies now use host memory transfers. The
linked build also uses the existing NitroSystem model and animation
resource code instead of placeholder allocators and accessors.
Black 2 reached `Title_Init` and entered the title loop in Azahar with
zero unmapped accesses in the title-loop smoke trace.

The hardware run then aborted in `StartMenu_SetBlend`, where
`G2x_SetBlendAlpha_` wrote to the DS `BLDCNT` address (`0x04000050`).
The shared GX blend helpers now translate both engines' register
addresses through `pbw2_io`. Retest the start-menu transition on hardware.

Linked builds keep diagnostics in the SD log and initialize the screens
without a text console. The first game frame takes over both screens,
and presentation continues through display-off and layer-off transitions
so a swap cannot reveal an older boot framebuffer.

1. **2D presentation.** Black 2's title prompt is legible in Azahar after
   the OBJ tile indexing fix. Verify the title, menu, and transitions on
   New 3DS hardware and run the same checks on White 2.
2. **3D presentation.** The CPU renderer and display capture show Kyurem
   in Azahar. Compare lighting and capture to the DS title, verify the
   field, and profile the renderer on New 3DS. SoulSilver and Platinum
   remain the references for Citro3D acceleration.
3. **Audio.** The linked build plays the title stream, cries, and sequenced
   music and effects through NDSP. Verify audio and timing on hardware.
4. **Start menu.** Verify input and trace the broken rendering after the
   immediate DMA fix.
5. **Field**, then **battle**, then **save** (game is the only writer;
   cartridge format), then **comms**.
6. **Quality-of-life features**, each a default-off Settings toggle.
   Port ideas from the sister New 3DS repos first (see §12).

Do not start a randomizer, fast-forward, or any automatic reset path.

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
