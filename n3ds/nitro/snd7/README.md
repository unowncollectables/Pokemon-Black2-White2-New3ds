# Original NitroSDK ARM7 sound driver (setting `audio_driver` = ORIGINAL)

pokebw2 decompiles only the ARM9 side of the sound system (`lib/nitro/src/snd`,
`lib/nnsys/src/snd`). The ARM7 driver that plays it (sequencer, channel
allocation, envelopes, LFO, the channel registers) exists in this game only as
ARM7 machine code. The same NitroSDK driver is decompiled to C, matching, by
pret's Pokemon Diamond/Pearl project, so that is what this directory carries.

- `src/SND_*.c`, `include/SND_*.h`, `include/nitro/SND_*_shared.h`,
  `include/nitro/types.h`: copied from
  [pret/pokediamond](https://github.com/pret/pokediamond) `arm7/lib/` and
  `include/nitro/` at `b623abef1b4dfe204ca50aab42447ac00c134290`.
  `SND_main.c` (the ARM7 thread) is not used; `n3ds/nitro/snd7/snd7_host.c`
  runs the same steps from the audio worker. Two local edits, each marked
  with an `n3ds:` comment:
  - `src/SND_capture.c`: the two literal-address writes to the capture
    DAD/LEN registers (`0x4000510+off`, `0x4000514+off`) go through the
    register array (`reg_SNDCAPoffDAD_SETUP`, `SND7_REG`), so capture works
    and the mixer sees a capture re-setup.
  - `src/SND_command.c`: `SETUP_CHANNEL_PCM` masks the wave address with
    `SND7_ADDR_MASK` (32 bits) instead of the DS `0x7FFFFFF`, because cries
    and single-load waves live in the 3DS heap.
- `src/SND_tables.c`: the driver's data tables, still assembly data in the
  decomp (`arm7/asm/wram2.s`), transcribed as C arrays.
- `snd7_bios.c`: the ARM7 BIOS pitch table (768 entries, the BIOS ROM is
  not available). The values were checked entry for entry against the
  DeSmuME HLE BIOS table (`getpitchtbl`, `desmume/src/bios.cpp`) and against
  the range in GBATEK (0..FF8Ah); test-snd7 checks known entries.
- Host shims written for this port (not decomp code): `include/registers.h`
  (the sound registers are an array the software mixer reads),
  `include/OS_*.h`, `PXI_fifo.h`, `MI_memory.h`, `PM.h`, `syscall.h`,
  `mmap.h`, `code32.h`, `snd7_host_types.h`, `nitro/OS_*_shared.h`.
- `include/snd7_rename.h`: generated with `nm`; gives every global name an
  `Snd7_` prefix so the ARM7 driver links beside the ARM9 library.
- `orignns.syms`: objcopy list that links the decomp's own NitroSystem player
  objects a second time as `OrigNNS_*`.

Nothing here comes from any other 3DS or PC port of this game.

What `snd7_host.c` models (from GBATEK "DS Sound"):
- channel stage: sample, divider, volume (127 = 128), pan (127 = 128), 16.8;
  start delays (PSG 1, PCM 3, ADPCM 11 samples), one-shot end at the last
  sample with the Hold bit; PSG duty on 8-13, noise on 14-15;
- mixer 20.8, SOUNDCNT output selects (bits 8-11) and ch1/ch3 mute (12-13),
  master volume N/128, 10-bit result plus SOUNDBIAS clipped to 0..3FFh,
  master enable off = bias only; output is `(out10 - 200h) << 6`;
- both capture units (mixer or ch0/ch2 source, ch1/ch3 addition, PCM8/PCM16,
  loop/one-shot, rate from ch1/ch3 timer, the two GBATEK capture quirks);
- OS alarms on a sample clock (16 OS ticks per 32728 Hz sample), with
  replies through the PXI sound tag, as `SND_alarm.c` expects.

Not modelled: the PWM/oversampling DAC, FIFO capture delays, the speaker and
amplifier response (no filter is invented), and the bias ramp (instant).
