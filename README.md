# Pokémon Black 2 / White 2 for New 3DS

A native port of Pokémon Black 2 and White 2 for the New Nintendo 3DS, built
on the [pokebw2](https://github.com/fuddlesworth/pokebw2) decompilation
(GPL-3.0). Not an emulator and not a ROM hack: the game's own decompiled C,
compiled for the New 3DS and running on its hardware — 804 MHz ARM11, the
PICA200 GPU, real stereoscopic 3D, and the SD card for storage.

**Bring your own ROM.** Nothing in this repository is a cartridge image, and
the patch contains no Nintendo assets. You supply your own US/EU dump; the
builder extracts what it needs from it at build time.

**The rule this port is built by:** the game, but better. The game's own
design, timings and feel are untouched — no cheats, no fast-forward, no
randomizer. Everything the port adds is a setting, and new settings start
off.

## Status

Playable on real New 3DS hardware, start to finish, and in active development
(numbered builds, counted from the repository itself; the port log's first
line reports the build you're running).

What works:

- **The full game** — both Black 2 and White 2 from one tree, with saves at
  `sdmc:/3ds/black2_3ds/black2.sav` and `sdmc:/3ds/white2_3ds/white2.sav`.
  Black 2 is the tested path; White 2 follows it, as HeartGold followed
  SoulSilver.
- **Stereoscopic 3D** — per-vertex parallax graded by depth (the same model
  as the SoulSilver port), with a battle lock so battlers sit on their
  platforms, and a strength setting in the menu. Slider at zero is exactly
  the flat game.
- **Following Pokémon** — Gen 5 never had them; this port does. All 649
  species are covered in tiers: 546 use the game's own native overworld
  sprites, the remaining 103 can use a credited fan-made sprite pack (see
  below), and anything else falls back to a floor sprite derived from the
  game's battle sprites. Followers react when you talk to them, find items,
  hop to catch up, and follow the games' usual rules for bikes, surfing and
  buildings.
- **Visible wild Pokémon** (optional, off by default) — the game's own
  encounter roll places that exact Pokémon on a free tile in the grass
  instead of starting the battle; walk into it, or press A on it, to fight.
  Repel and story-partner rules are honoured, and the sprites come from the
  follower system.
- **60 fps interpolation** (optional, off by default) — the field still
  ticks 30 times a second, exactly as the game was written; the first of
  each tick's two refreshes draws the 3D world halfway between the previous
  tick and this one. The frame pacer presents each finished frame exactly
  once.
- **A GPU compositor** — the screens are composed on the 3DS's GPU by
  default, including the encounter transition's captured frame; stereo
  compose effects are arriving as opt-in settings. A worker-thread
  renderer is in testing behind a setting.
- **A settings menu** on **L+R+Y** — display, stereo, audio and system
  options, laid out identically to the SoulSilver port (colours aside).
  Includes an honest FPS counter (distinct frames, with average/worst
  frame times) and an experimental zone prefetch that learns your routes
  and stages files ahead of transitions.
- **Audio on the driver's own terms** — music and sound effects follow the
  Nitro driver's actual envelope, sustain, vibrato and portamento
  behaviour, stepped from the audio clock only, never tied to frame rate.
  The field music's drum layer gates on player movement, exactly as on the
  DS. An optional CPU mixer renders with the DS sound chip's own math,
  with a loudness limiter and a DS voice-limit setting beside it.
- **Quality of life, kept honest** — optional settings only: the DS soft
  reset, auto-run, text-advance options, a screenshot dump, and seasonal
  date effects in the same style as the SoulSilver port.

In progress:

- **Wi-Fi** — a staged plan (see [docs/WIRELESS.md](docs/WIRELESS.md)).
  Step one has landed: an *Online check* setting runs the whole probe —
  Wi-Fi state, DNS, the community WFC server, a connection test — and
  writes it to the log. The transport that Mystery Gift and the GTS need
  comes next. Nothing online is playable yet.
- **The last frame-time gremlins** — the field holds 27–30 fps; the
  remaining stutter frames are being split by subsystem in the log and
  picked off one cause at a time.

## Playing it

Use the **Pokemon 3DS Builder**
([unowncollectables/patch-builder](https://github.com/unowncollectables/patch-builder))
with your own dumps:

| Game | File | SHA1 |
| --- | --- | --- |
| Black 2 (US/EU, NDSi enhanced) | `orig/baserom_b2_us.nds` | `e51e6dfb8678a3d19dcd2a10691b96a569ca0abb` |
| White 2 (US/EU, NDSi enhanced) | `orig/baserom_w2_us.nds` | `b5d7490be7b415b8f1e672a53e978a9cc667e56a` |

The builder produces the installable game. This repository does not build or
ship a CIA; `n3ds/cia/black2.rsf` and `n3ds/cia/white2.rsf` are the HOME Menu
metadata (New 3DS, 804 MHz, L2 cache).

| Game | Title ID | Product |
| --- | --- | --- |
| Black 2 | `000400000F7D4200` | `CTR-H-B23D` |
| White 2 | `000400000F7D4300` | `CTR-H-W23D` |

**Optional: fan follower sprites.** 103 species have no native overworld
sprite in any DS game. A fan-made overworld pack covers them; if you supply
it to the builder (same bring-your-own pattern as the ROM), those species
walk in a credited fan tier instead of the floor sprite. Only art whose
authors allow free use with credit is included — the builder writes a
`FOLLOWER_CREDITS.txt` naming them (Unova Overworlds by csandoval/myumorph,
shiny set by 2and2makes5, compiled by MissingLukey). A few forms are excluded
where an artist's terms require permission. The pack is never in this repo.

New 3DS only — the old 3DS is not supported.

## Building from source

Without a ROM (the platform shell; both games link):

```sh
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
bash scripts/n3ds_build.sh
```

That writes `n3ds/build/b2/black2_3ds.elf` / `.3dsx` and the White 2 pair.
See [docs/BUILDING.md](docs/BUILDING.md) for the exact steps.

The matching DS rebuild, from the decomp, needs your dumps at the paths in
the table above:

```sh
python3 configure.py
ninja
```

`configure.py` downloads the compiler tools (MWCC via wibo, dsd). `ninja`
extracts the ROM locally, rebuilds both games, and checks the SHA1s.
`orig/`, `extract/`, and `build/` are gitignored. Do not commit them.

The decomp was imported at `345b790e6000869b481b79838bb5727309f832fb` with
its history. At that commit, each `config/{b2,w2}_us/arm9/delinks.txt` named
66 sources that had moved (`src/system/savedata/`, `src/system/iss/`,
`src/pml/`); those paths now point at the files.

## Docs

| Doc | What it is |
| --- | --- |
| [AGENTS.md](AGENTS.md) | Rules and file map for contributors and agents |
| [docs/HANDOFF.md](docs/HANDOFF.md) | Port state and handoff notes |
| [docs/PLAN.md](docs/PLAN.md) | Phases from boot through polish |
| [docs/BUILDING.md](docs/BUILDING.md) | Commands, with and without a ROM |
| [THIRD_PARTY.md](THIRD_PARTY.md) | Credits |
| [docs/building.md](docs/building.md) | The decomp's own build notes |

## Credits

The game code is the [pokebw2](https://github.com/fuddlesworth/pokebw2)
decompilation of Pokémon Black 2 and White 2, by the pokebw2 project and its
contributors (GPL-3.0). This repository's history was condensed into a single
commit; the decomp's full history and author list live in the upstream
repository. Other third-party code and references are listed in
[n3ds/THIRD_PARTY.md](n3ds/THIRD_PARTY.md) and [THIRD_PARTY.md](THIRD_PARTY.md).

## License

[GNU GPL v3.0](LICENSE). The decomp's headers stay. New port files are GPL-3.0
as well.
