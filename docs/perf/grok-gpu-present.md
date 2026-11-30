# GPU present lane, drawn inside the game thread's own C3D frame (`grok/gpu-present`)

**Toggle:** Settings → SYSTEM → **GPU present (exp.)**, config key `gpu_present`, **default OFF**. It also needs GPU geometry (`gpu_geometry`) on, because the lane rides on the game thread's citro3d context. When the toggle is off, nothing new runs: every top-screen draw goes through the CPU scaler exactly as on main.

## What SoulSilver had, what B2W2 had

- **SoulSilver (`gpuscale.c`):** presents on the GPU from the same thread that renders. B2W2 can't do that directly: the game thread (core 3) owns citro3d end to end, and the present loop runs on core 0.
- **B2W2 (Build 47), at the usual settings (wide_field + sharp_pixels):**
  - The CPU composes the 320×192 wide picture, then a CPU loop upscales it into the rotated 400×240 framebuffer.
  - That loop is `[PRES2] leftdraw/rightdraw`: 5.3–6.1 ms per eye on hardware in Run 27, so about 11–12 ms per stereo present.
- **Why the mutex design was rejected:** the core-0 GPU present it proposed would wait on the game thread's GPU duty, about 40% of a frame, with a worst case of about 15 ms (`grok-perf-catalogue.md`).

## What changed: ownership transfer instead of sharing

**Present thread (core 0, `present.c`).** It never calls citro3d.
- It copies the composed picture into a linear staging buffer, flushes it, and publishes it (STAGED).
- Pictures covered:
  - the 320-wide wide layout and wide sides;
  - the 256-wide centre whenever a fit or wide setting scales it.
- Later, it copies the finished output into the framebuffer with one `memcpy` per eye (about 188 KiB).

**Game thread (core 3, `g3_pica.c`).** It claims the newest staged set inside a C3D frame it already owns and appends three GX jobs per eye:
1. A display transfer that tiles the picture into a 512×256 RGB565 texture.
2. One textured quad into a 240×400 RGB565 target, which is the LCD's own rotated layout.
3. A display transfer into a linear buffer laid out exactly like a top framebuffer.

Which frame carries the jobs:
- **3D scenes:** the frame is `PbW2_PicaFinish` / `PbW2_PicaFinishPairRight`, after the 3D layer's own readback.
- **Scenes with no 3D layer:** a tiny frame in `PbW2_PicaPresentIdle`, called from `OS_WaitIrq` just before the vblank wait. It uses `C3D_FRAME_NONBLOCK`, so it **never waits**. It is skipped while a 3D frame is pending or a stereo pair is half staged.

**Fences.** No new waits were added. Every successful `C3D_FrameBegin` proves the previous frame finished, so it marks the queued set DONE. That covers the async resolve, the sync fence and the next NONBLOCK idle begin.

**No mutex, no shared C3D state.** The quad overwrites only state that `emit_eye` rewrites for every eye before its first draw: program, attributes, buffers, viewport, cull, tex env 0–5, alpha/stencil/depth tests, blend and texture unit 0.

**Monotonic display.** The lane is a couple of presents deep, so the present side runs a small CPU / WARM / GPU state machine:
- **CPU:** draws the current picture on the CPU.
- **WARM:** holds the first staged picture, CPU-drawn from a copy, until it comes back DONE. That gives a short hold instead of a step backwards.
- **GPU:** shows the newest DONE set.
- **Falling back:** any present that can't take the lane drops to CPU. That covers sharp-text ink, the native variant, 1:1, the setting turned off, or a stereo change. So does a DONE set more than 8 presents old.
- **Stereo:** both eyes always come from the same set.

**Picture.** With nearest filtering (`sharp_pixels`), the quad's texture coordinates are nudged 1/64 texel so that centres on texel edges pick the same texel as the CPU's nearest tables. The sharp GPU picture is meant to match the CPU one pixel for pixel. Sharp off uses GPU bilinear, which is close to the CPU's narrowed blend but not identical.

**Memory.** Allocated once, on the game thread, the first time the setting asks: 3 sets × 2 eyes × (192 KiB staging + 187.5 KiB output), plus a 256 KiB texture and a 187.5 KiB colour-only target, 2,534 KiB in all. The allocation line logs linear free before and after. In the emulator it went from 30,118 to 27,584 KiB free. Any allocation failure retires the lane for the boot, and the CPU path carries on.

**Teardown.** `PbW2_PicaExit` retires the lane, frees its buffers, and deletes its target under the same unparked-exit guard as every other render target. On the unparked path the delete is SKIPPED, and the exit ladder logs it. A set in flight during an unfenced drop is abandoned.

## Evidence so far (emulator: correctness only, not speed)

These are Azahar headless runs with gpu_geometry, wide_field, sharp_pixels and gpu_async on, comparing gpu_present on and off through the title and the Juniper intro:

- The lane engages: `[PRES2] gpu present: shown=144 held=0 cpu=0 ... lag avg presents x10=20 ... emitted=184 fenced=184`. Emitted always equals fenced, so no set is lost.
- The top screen at t=100 s is **pixel-identical** between on and off (a 400×240 compare). That covers orientation, flip, rect and nearest mapping. Other shots differ only where animation timing differs between the two runs.
- Emulator fps is not evidence. The ms numbers above are not hardware numbers.

## Regression risk

- **Toggle off:** none. The only always-on code is a `ready` check in `PbW2_PicaPresentIdle` (one atomic load per game frame) and the variant routing through `draw_top_lane`, which calls `draw_scaled` with identical arguments.
- **Toggle on:**
  - The top screen shows a picture about 1–2 presents older than on the CPU path. The bottom screen is unchanged, so top and bottom can be a frame apart. Expect a short hold, about 2–4 presents, when dialogue ink appears or disappears.
  - About 1 ms of extra GPU work per eye rides in the game's 3D frame fence. Watch `[GPU] readback split: fence avg`.
- **Not hardware-tested yet:** the GX queue ordering inside a frame (transfer, then draw, then transfer) is standard citro3d practice, but stereo pairs with the lane have not been run.

## Hardware verdict: lines to compare, gpu_present OFF vs ON in the same scene

- `[PRES2] present avg us: ... leftdraw=... rightdraw=...`: with the lane, leftdraw and rightdraw should fall from about 5–6 ms to about 1 ms each (stage plus copy).
- `[PRES2] gpu present: shown=… held=… cpu=… nofill=… stage avg us=… copy avg us=… lag avg presents x10=… sets emitted=… fenced=… idle-frames=…`
  - `shown` should dominate.
  - `emitted` should equal `fenced`.
  - `lag x10` should be about 10–20, i.e. 1–2 presents.
- `[PERF] LCD N fps`: the displayed rate, the point of the exercise.
- `[GPU] readback split: fence avg`: should barely move.
- `[PRES] gpu present: lane allocated (… KiB linear; linear free …)`: there should be no `allocation failed`.
- `[3DS] exit:`: the ladder should include `pica: gpu present buffers freed, target deleted`.
