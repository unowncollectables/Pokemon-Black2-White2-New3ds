# Original NitroSDK ARM7 sound driver (setting `audio_driver` = ORIGINAL)

pokebw2 decompiles only the ARM9 side of the sound system (`lib/nitro/src/snd`,
`lib/nnsys/src/snd`). The ARM7 driver that plays it (sequencer, channel
allocation, envelopes, LFO, the channel registers) exists in this game only as
ARM7 machine code. The same NitroSDK driver is decompiled to C, matching, by
pret's Pokemon Diamond/Pearl project, so that is what this directory carries.

- `src/SND_*.c`, `include/SND_*.h`, `include/nitro/SND_*_shared.h`,
  `include/nitro/types.h`: copied unchanged from
  [pret/pokediamond](https://github.com/pret/pokediamond) `arm7/lib/` and
  `include/nitro/` at `b623abef1b4dfe204ca50aab42447ac00c134290`.
  `SND_main.c` (the ARM7 thread) is not used; `n3ds/nitro/snd7/snd7_host.c`
  runs the same steps from the audio worker.
- `src/SND_tables.c`: the driver's data tables, still assembly data in the
  decomp (`arm7/asm/wram2.s`), transcribed as C arrays.
- Host shims written for this port (not decomp code): `include/registers.h`
  (the sound registers are an array the software mixer reads),
  `include/OS_*.h`, `PXI_fifo.h`, `MI_memory.h`, `PM.h`, `syscall.h`,
  `mmap.h`, `code32.h`, `snd7_host_types.h`, `nitro/OS_*_shared.h`.
- `include/snd7_rename.h`: generated with `nm`; gives every global name an
  `Snd7_` prefix so the ARM7 driver links beside the ARM9 library.
- `orignns.syms`: objcopy list that links the decomp's own NitroSystem player
  objects a second time as `OrigNNS_*`.

Nothing here comes from any other 3DS or PC port of this game.

Differences from the DS, all in `snd7_host.c`:
- The ARM7 BIOS pitch table is computed (`0x10000 * 2^(i/768) - 0x10000`,
  rounded); the BIOS ROM is not available. The volume table is the copy the
  ARM9 library already carries (`snd_util.c`).
- Driver alarms (used by NitroSystem streams, which this port plays itself)
  and capture (reverb/surround effects) are not wired.
- The mixer has no DS output filter and no 10-bit DAC step; it clamps the
  16-bit sum.
