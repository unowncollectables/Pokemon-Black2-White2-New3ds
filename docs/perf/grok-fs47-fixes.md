# grok/fs47-fixes — review of Build 47's streaming ports, two fixes

**Lane:** P1 (review of Ghost's Build 47: adaptive run readahead, battle pseudo-zone, resident skip,
persistent worker handle). Base: main @ 5bc4314ce6 (Build 47). Only `n3ds/nitro/fs_host.c` changes.

## Fix 1: the deferred want re-introduced in-frame speculation (default-on path)
In Build 47, `block_get` sets the deferred want to `block + filled`, which is exactly
`s_raSeqEnd`. The want service at the head of the **next** `FS_ReadFile` on the same file calls
`block_fill_run(want, 1)`. Because `want == s_raSeqEnd`, that call takes the **doubling** branch
(`run = s_raRunLen * 2`, up to 16 blocks = 512 KiB). A NARC read member by member at random
(battle sprites and the like) therefore paid a speculative card read of 2–16 blocks at the head of
every next read of that file, before its own member. That is the in-frame speculation perf
round 3 removed, now larger.
**Change:** with `fs_readahead` on, the want is dropped instead of serviced. A truly sequential
reader loses nothing: its next read starts at `s_raSeqEnd`, misses there, and the run path doubles
as **demand**. With `fs_readahead=0` the old single-block service is unchanged.

## Fix 2: the resident-skip scan ran under `s_pfLock` (zone_prefetch on)
`pf_pick_from_zone` called `block_peek` (a 256-entry `strcmp` walk of the content cache) for every
candidate block while holding `s_pfLock`. A zone whose learned ranges are mostly resident (the
common case Build 47 targets) made that a long hold. In Build 47, the game thread takes
`s_pfLock` on **every** fill (`pf_learn` feeds the always-on miss ring). The worker runs at the
lowest priority (0x3F) on core 2, where compose (0x30) and audio (0x20) preempt it **while it
holds the lock**. So a game-thread fill could wait out a compose. That is priority inversion,
since newlib's lock has no inheritance.
**Change:** candidates are picked under the lock without the cache walk. Residency is tested after
releasing it (advisory and unlocked, as before; adopt re-checks under `s_cacheLock`). Resident
picks are recorded in the picked list (now `PF_PICKED_MAX = 512` entries, ~3 KiB static), so they
are never re-scanned. At most 16 resident skips happen per step before the worker sleeps.
`PF_BUDGET` (64 real reads per zone entry) is unchanged.

## Review notes, not changed (budget and limit audit)
- **Persistent worker handle (`s_pfFp`):** it is +1 **standing** FS handle while zone_prefetch is on
  (Build 46 opened one transiently per block). The FS service budget is shared with the 8-handle
  pool, audio, overlays, the save and the log. One standing handle is far below the pool-32
  incident, but it is a limit raise: if Continue ever wedges with zone_prefetch on, this is the
  first suspect. It is never closed at worker exit (the process exit reclaims it).
- **`s_raBuf`:** 512 KiB Pool C, permanent and fail-soft. A 16-block run is one ~85 ms card read at
  about 6 MB/s on the game thread. Fewer, larger reads than Build 46's, but a single worst frame can
  grow. Watch `[SPIKE] frame fills=` with large counts and one long `fillms`.
- **Battle zone shares `s_pfBudget`:** it is served first. Once a zone entry's 64 attempts are used,
  battle warming waits for the next zone change.
- **`pf_learn` now runs on every fill** (ring) and does a linear `strcmp` over up to 256 path-table
  entries per filled block on the game thread. Cheap per call, but per block, not per read.
- `block_peek`'s unlocked walk of `s_blocks` races `snprintf` into `slot->path` on the game thread.
  It is advisory only and `strcmp` stops at the first mismatch, so it is not a crash path. Noted.

## Regression risk
- Fix 1: a stream that pauses between reads and resumes at the next block still doubles at its
  resume (demand). Risk: none beyond Build 46's single-miss behaviour.
- Fix 2: behaviour-equivalent pick order. The resident test may now see a block evicted between
  pick and test; that costs one read, as before.

## Hardware verdict lines
- `[SPIKE] ... frame fills=N fillms=M`: battle frames should stop showing 2–16-block fills on
  frames whose own need was 1 block.
- `[FS] prefetch zone a -> b: ... totals fetched=F adopted=A used=U`: A/F should approach 1, and
  game-thread update spikes with no fills should not cluster while the worker is staging.

## Build
EXIT=0, 0 warnings, `black2_3ds.3dsx` = **10,093,444 B**, `n3ds_check_3dsx_reloc: OK`.
