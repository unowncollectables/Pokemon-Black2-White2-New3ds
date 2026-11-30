# grok/present-tiled-scaler — cache-blocked sharp upscale on the present path (P2)

**Lane:** P2 (present cost). Base: main @ 5bc4314ce6 (Build 47).

## What SoulSilver has
SS's `gpuscale.c` lets the GPU do the 2x/fit upscale. B2W2 rejected that with evidence (Ghost: the
game thread owns citro3d end-to-end, so a present-thread GPU pass would wait on the C3D surface).
See `docs/perf/grok-perf-catalogue.md` for the numbers on that question. This branch takes the
CPU route instead: it makes the CPU scaler B2W2 already has cheaper, with an identical picture.

## What B2W2 had (Build 46/47)
`present.c draw_scaled`, sharp path (Nate's setting `sharp_pixels=1`): one outer loop per **LCD
column** (the 3DS framebuffer is column-major). For each of 240 rows it reads
`src[nearestRow[y] + nearX]` from the row-major 320×192 (or 256×192) picture.
On the ARM11 (16 KiB 4-way L1D, 32 B lines) those 192 source rows sit 640 B apart (512 B at
256-wide). That is 20 (16) cache lines apart, so they land in only 32 (8) of the 128 L1 sets,
which gives 128 (32) usable lines for 192 live rows. Every source read conflict-misses to L2,
about 96k misses per eye per present. `[PRES2] leftdraw` = 5.3–6.1 ms (Run 27).

## What changed
- New `n3ds/source/present_sharp.h`, `present_draw_sharp()`. It fills a tile of 16 output
  columns row by row. One tile-row of source is one or two cache lines and is used completely, so
  there are about 16× fewer L1 misses. The output columns are 13–16 sequential write streams.
  An output column that repeats its left neighbour's source column (1 in 5 at 320→400 and
  256→320) is `memcpy`'d instead of resampled.
- `draw_scaled` calls it on the sharp path when `present_tiled` is on. The native-text overlay
  pass still runs after it, unchanged.
- New DEBUG-tab row **"Tiled sharp scaler"** (`present_tiled`, default **on**). It is appended last,
  so `readonly_value`'s row indices are untouched. Off restores the old loop for a hardware A/B.
- `n3ds/tests/present_sharp.c` is a host test. It is **bit-identical** to the old loop on all 12
  source/width/height combinations the presenter uses: `gcc -O2 n3ds/tests/present_sharp.c && ./a.out`.
  Its timing line is informational only. x86's large caches and prefetchers hide the conflict
  misses (it reads slower there), so only the hardware `[PRES2]` line judges speed.
- The bilinear (sharp-off) path is unchanged.

## Game logic and timing
Untouched. The present only, same pixels.

## Regression risk
- Picture: none by construction (host test). The test checks the margin-clear interplay too, since
  it compares the whole 400×240 framebuffer, margins included.
- Speed: if the ARM11 analysis is wrong, `leftdraw` would not drop, or would rise. The toggle flips
  it back live, and the log line names the path.

## Hardware verdict lines
- `[PRES] sharp scaler: tiled (setting present_tiled, DEBUG tab)`, logged at boot/first present and on each change.
- `[PRES2] ... leftdraw= ... rightdraw=` should drop versus Run 27's 5.3–6.1 ms per eye. A/B by
  flipping the DEBUG row mid-session; the change line marks the boundary.
- The LCD-shown fps vs produced GX swaps gap (Run 26: 28–29.8 produced, 18–20 shown) should narrow.

## Build
`PBW2_LINK_GAME=1 scripts/n3ds_build.sh -j8 b2` on Build 47: EXIT=0, 0 warnings,
`black2_3ds.3dsx` = **10,094,200 B**, `n3ds_check_3dsx_reloc: OK`.
