# Third-party code credits

## DS 2D compositor (B2W2 New 3DS port)

The software 2D engine compositor in `n3ds/nitro/ds2d_compose.c` adapts priority, text-BG,
and sprite drawing ideas from **widecomp.c** in
[unowncollectables/3ds-platinum](https://github.com/unowncollectables/3ds-platinum)
(GPL-3.0). This port reimplements that logic for the decomp-linked host without using
melonDS or Citro3D.

## Special date effects (B2W2 New 3DS port)

`n3ds/source/celebrate.c` is adapted from **celebrate.c** in the SoulSilver
New 3DS port
([unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds](https://github.com/unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds),
GPL-3.0-or-later). Particles are visual only: they do not write the party, the
event work, or the `.sav`. This port drops SoulSilver's map-id tables,
variant bitmap, and achievements, and draws field-wide on Unova. Birthday
dates live only in `config.txt` and are never written to the log.


## Soft reset (B2W2 New 3DS port)

The host-thread relaunch in `n3ds/source/main.c` (`PbW2_PrepareSoftResetRelaunch`)
follows **P3DS_SoftReset** in the SoulSilver New 3DS port
([unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds](https://github.com/unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds),
GPL-3.0-or-later): CIA titles use `aptSetChainloaderToSelf`, a 3dsx under
Luma's homebrew loader sets `hb:ldr` to this path, then the existing
Shutdown path tears the process down. This port does not write a skip-intro
marker and does not add SELECT=reset.


## Hunt counters (B2W2 New 3DS port)

`n3ds/source/hunt.c` is adapted from **hunt.c** in the SoulSilver New 3DS port
([unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds](https://github.com/unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds),
GPL-3.0-or-later). Counts are stored in `hunt.txt` in the game SD directory,
never in the `.sav`. Encounter odds are not changed.


## Overworld Pokémon reactions (B2W2 New 3DS port)

The ground shadow, "!" mark, Zz marks, shiny twinkle, tall-grass crop and the
notice, nap, lead-sizing, pace and NPC-step-aside behaviours in
`n3ds/source/field_wild.c` and `n3ds/source/follower.c` are adapted from the
visible wild Pokémon code (hooks 0110, 0111, 0218, 0281, 0283, 0301) in the
SoulSilver New 3DS port
([unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds](https://github.com/unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds),
GPL-3.0-or-later). All shapes are drawn as untextured polygons; no art is
shipped. Nothing is saved and the game's RNG is not touched.
