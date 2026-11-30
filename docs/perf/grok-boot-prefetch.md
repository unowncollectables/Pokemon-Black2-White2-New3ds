# Boot prefetch from `lastzone.bin` (`grok/boot-prefetch`)

**Toggle:** Settings → SYSTEM → **Boot prefetch (exp.)**, config key `boot_prefetch`, **default OFF**. It needs `zone_prefetch` on and takes effect at the next launch.

This is the SoulSilver item the round-1 catalogue listed as missing (romcache3ds.c, perf pass 2026-11-14).

## Why

- Zone prefetch only stages the **neighbours** of the current zone.
- There is no current zone until the first map loads, so the first map entry after boot always streams from SD.
- SoulSilver measured that first entry at about 430 ms of SD reads, and boot prefetch removed most of it.

## What

- **Remembering the zone:** the prefetch worker writes `lastzone.bin`, 2 bytes holding the current zone id. It writes it next to `prefetch.bin`, using temp + rename, at most once a minute, only when the zone changed, and only behind the idle gates. It does this whenever zone prefetch is on, so switching boot prefetch on later has a zone to warm.
- **At boot**, with `boot_prefetch` on and the remembered zone holding learned ranges:
  1. The worker arms the normal per-zone budget.
  2. Until the first zone note, it stages that zone's **own** learned blocks, then the battle pseudo-zone. This uses the existing slots, idle gates and adopt path.
  3. The first zone note ends boot mode. A block in flight survives only if that zone is the remembered one.

## Budget audit

| Budget | Use |
|---|---|
| Memory | **0 new bytes** resident. It uses the same 8 staging slots (256 KiB Pool C) and the same `s_blocks` adopt target. |
| Content cache | At most `PF_BUDGET` = 64 staging attempts (1/4 of the 256-block cache), the same as one zone entry. Adopt evicts the LRU, as it always does. |
| FS handles | The worker's one private handle, plus one transient open of `lastzone.bin` (read once at start, written at most once a minute). |
| SD bandwidth | Only behind `pf_idle_ok`: 150 ms of FS quiet, no save writing or landed within 10 s, no log flush. |
| Game logic | Untouched. Adopted blocks are byte-identical file content. |

## Emulator smoke test (function only, not speed)

The test seeded a synthetic `prefetch.bin` (zone 5, 14 blocks) and `lastzone.bin` = 5, with zone_prefetch=1 and boot_prefetch=1:

```
[FS] boot prefetch: on (setting boot_prefetch, SYSTEM tab); last session zone 5, 14 blocks learned (staged during the title screen, budget 64)
[FS] boot prefetch: zone 5 warm, 10 blocks staged before the first zone (adopted so far 8)
```

Four of the 14 blocks were already resident and were skipped. The `lastzone.bin` write path was not reached in the emulator, because the field is never entered without input.

## Hardware verdict lines

Continue a save on hardware twice: once with boot_prefetch off, once on. Both runs need zone_prefetch on and an existing `prefetch.bin`.

- `[FS] boot prefetch: on|off (...); last session zone N, B blocks learned ...`
- `[FS] boot prefetch: zone N warm, S blocks staged before the first zone (adopted so far A)`
- `[FS] boot prefetch: first zone Z (remembered N, match|miss); S blocks staged at boot, totals adopted= used=`. `match` plus a growing `used` count is the win.
- `[SPIKE]` / `[PERF2] fills= fillms=` on the first field windows after Continue. Fill ms should drop with the setting on.

These `[FS]` lines need verbose logging (`logger.cfg` `mode=verbose`).
