# AGENTS.md

Start here, then read [docs/HANDOFF.md](docs/HANDOFF.md) before changing
anything. The phase list is [docs/PLAN.md](docs/PLAN.md). If a doc disagrees
with the code, trust the code and fix the doc in the same change.

The matching decomp's own notes are [docs/DECOMP_AGENTS.md](docs/DECOMP_AGENTS.md)
and [CLAUDE.md](CLAUDE.md). They still apply when you edit `src/` or `lib/`
without `PBW2_N3DS`.

## Goal

A native New 3DS port of Pokémon Black 2 and White 2 (US/EU). Personal use,
public repo (the owner's choice), GPL-3.0. Owner: GitHub `unowncollectables`.
The standard to reach is the owner's SoulSilver port
(`unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds`); check it before
inventing a fix. Black 2 leads. White 2 compiles from the same tree in every
change, and its playtesting comes after Black 2's, as HeartGold followed
SoulSilver. The DS matching rebuild stays.

## Hard rules

1. Never commit ROMs, assets extracted from a ROM, saves, builds, logs, or
   personal information (`.nds`, `extract/`, `.sav`, `.3dsx`, `.cia`, `.elf`,
   log dumps). The user supplies their own dump. Never download a ROM.
2. The repo is public on purpose. Do not force-push. Merges need the user's yes.
3. The save format does not change. Only the game writes a `.sav`. The
   platform must not create one, and it must not write one on boot, exit, or
   from a settings toggle.
4. Every new gameplay feature is a default-off toggle in the in-game Settings
   screen (L+R+Y). Risky features stay off until the user turns them on. As
   in SoulSilver, a toggle the owner has proven on hardware becomes the
   default and may then be retired. The stock defaults (`kCfgDefaults` in
   `n3ds/source/config.c`) are the owner's everyday config since 2026-12-09,
   including following and overworld Pokémon; change them only when he asks. No randomizer, cheats, or fast-forward.
   The game never resets on its own; the soft-reset chord
   (L+R+START+SELECT, `soft_reset`, default on) is the player's own reset,
   as on the DS.
5. Credit reused GPL code in [n3ds/THIRD_PARTY.md](n3ds/THIRD_PARTY.md).
6. Do not build or commit a CIA. The user builds installers with their own
   Builder. Do not bump a version by hand: the build number counts itself
   from git (47 at the port's first commit, plus one per merge to main;
   `n3ds/build_number.h`).
7. New 3DS only (804 MHz, L2, core 2). Do not design around Old 3DS limits.

Full box layout, build commands, architecture, history, CI, and next steps:
[docs/HANDOFF.md](docs/HANDOFF.md).
