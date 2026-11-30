# grok/log-flush-offthread — log SD writes off the present loop and off the intake lock

**Lane:** P1/P2 side effect (card contention + present-loop stall). Base: main @ 46441a3a6e (Build 46).

## What SoulSilver has
`soulsilver3ds/platform/logring.c` (run 35): callers only format + memcpy into a RAM ring under a
short LightLock; a lowest-priority thread appends to `log.txt` every 100 ms through one persistent
FILE. No caller ever waits for the card.

## What B2W2 had (Build 46)
`n3ds/source/log.c` already rings lines in RAM (1 MiB), but:
1. `Log_Flush` held `s_lock` — the **line-intake lock** — across its whole `fopen`/`fwrite`/`fclose`.
   Every thread that logged during a flush (game thread, audio worker, present loop, compose
   worker) blocked inside `Log_Line` for the whole SD write. In verbose runs the 10 s drip writes
   hundreds of KiB.
2. The 10 s time drip (`Log_DripFlush`) ran on the **present loop** (`main.c`, between
   `gfxSwapBuffers` and `gspWaitForVBlank`), so the SD write sat inside a present.
3. `log_store_line`'s near-full flush and `Log_SafePoint` (overlay loads) flushed on whatever
   thread logged, which included the game thread.
4. A whole flush is one long burst of card writes, so a game-thread block fill landing in that window
   waited behind all of it. Build 46's slowest-fill names include tiny files (`a/0/6/9` is 28 KiB,
   a single block), which fits this kind of contention.

## What changed
- `Log_Flush` copies at most 32 KiB of whole records out of the ring under `s_lock` (a memcpy),
  releases it, then writes that chunk. It repeats until the ring is empty. A new `s_flushLock`
  serializes flushers so the file order holds. File contents and line order are identical, and the
  dropped-lines notice comes first as before.
- The existing **io worker** (`io_thread.c`, core 2, already polling every 20 ms) now calls
  `Log_WorkerDrip()`. Its first call hands every time and threshold flush to the worker. From
  then on the present-loop drip returns at once, and the near-full/safe-point paths only set
  `s_flushWanted`. **No new thread** (thread budget unchanged), and the only new memory is a
  32 KiB static chunk buffer.
- Cold paths are unchanged and synchronous: `Log_Error`, `Log_Close`, exit ladders, worker joins.
  When the io worker stops, `Log_WorkerDripEnd()` hands flushing back.

## Game logic and timing
Untouched. Only the logger's transport changed.

## Regression risk
- If the io worker were starved, flushes would be late. The ring still drops the oldest records and
  counts them, so `[LOG] N earlier line(s) dropped` would appear. A crash still flushes synchronously
  via `Log_Error`.
- The io worker runs at prio 0x28 on core 2, above compose (0x30). It only does memcpy plus
  blocking FS IPC, so its CPU cost is microseconds per chunk.

## Hardware verdict lines
- New, once a minute: `[PERF] logflush: N flushes, K KiB, avg A ms, max M ms (io worker, ...)`.
  It proves the drip ran on the worker and prices the card writes that used to block loggers.
- `[PRES2]` / present stats: the ~10 s periodic present outlier should go away.
- `[SPIKE] ... slowest <file> block N (X ms)`: a slowest fill of a tiny file at tens of ms should
  become rarer. Writes are now ≤32 KiB bursts.

## Build
`PBW2_LINK_GAME=1 scripts/n3ds_build.sh -j8 b2`: EXIT=0, 0 warnings, `black2_3ds.3dsx` =
**10,091,632 B** (Build 46 base on this box: 10,090,688 B). `n3ds_check_3dsx_reloc: OK`.
