# Release notes

For players of the Pokémon Black 2 New 3DS port. Developer detail is in
[CHANGELOG.md](CHANGELOG.md).

## Current (2026-12-02)

**Needs:** a New 3DS (or New 2DS XL) and your own Black 2 cartridge dump.
White 2 builds from the same source but has not been tested on hardware yet.

**What's new**
- Smoother: the fast GPU drawing is now the default for everyone, battles keep
  sharp text without falling back to slow drawing, and several overworld
  stutters are gone (follower updates, area changes, saving).
- The Pokémon Center and other interiors show their textures; door fade-ins
  are drawn on the GPU.
- Sound: notes and envelopes follow the DS sound chip, with an optional CPU
  mixer and a Loudness setting (SYSTEM tab).
- The bottom screen is drawn on the GPU.
- Rain no longer drops the overworld to a crawl: fog is drawn on the GPU
  (SYSTEM "Fog on the GPU", on by default).
- Optional 60 fps field (SYSTEM tab, off by default): the overworld shows an
  extra 3D picture halfway between each pair of game frames. It turns itself
  off while the field runs slow.
- Optional 60 fps battles (SYSTEM tab, off by default): battles run at the
  DS's full speed, drawing their 3D every second frame with an in-between
  picture, instead of slowing to about 30 frames a second.

**Settings:** hold L+R+Y in game. A setting you have changed keeps your value;
settings you never touched take the new defaults.

**If something looks wrong:** send `log.txt` from the SD card's port folder,
and say what you were doing. Most fast-path settings can be turned off in the
SYSTEM tab to compare.

**Known issues**
- The overworld can still drop below 30 fps in heavy areas, with an
  occasional hitch when entering an area.
- With the 3D slider up, drawing uses the slower CPU path.
- Online and local wireless features do not work yet.
