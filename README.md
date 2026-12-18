# Pokémon Black 2 / White 2 for New 3DS

A native port of Pokémon Black 2 and White 2 to the New Nintendo 3DS. It is
not an emulator and not a ROM hack: it is the game's own code, rebuilt from the
[pokebw2](https://github.com/fuddlesworth/pokebw2) decompilation (GPL-3.0) and
compiled for the New 3DS. It runs on the 804 MHz CPU and the 3DS GPU, uses
real stereoscopic 3D, and keeps its files on the SD card.

> **Community and bug reports:** the port's Reddit page is
> **[REDDIT LINK GOES HERE]** <!-- TODO: put the subreddit URL here -->.
> Post there, or open an issue on this repository.

**You need your own game.** This repository has no Nintendo game data, no
ROM and no installer. You must supply your own legally obtained copy of
Black 2 or White 2; the builder reads what it needs from it on your PC.

**New 3DS and New 2DS XL only.** The original 3DS and 2DS are not supported.

## What you get

The game plays as it did on the DS: same story, same rules, same timings, no
cheats, no fast-forward and no randomizer. Everything the port adds is a
setting you can change, and a fresh install starts with the setup the port's
author plays on every day.

### Picture

- **Widescreen 3D.** The overworld and battles draw out to the sides of the
  wide top screen instead of sitting in a 4:3 box.
- **Drawn on the 3DS GPU.** 3D scenes and the screen composition run on the
  3DS's own graphics chip, with the DS's software path kept as a fallback for
  anything the GPU path doesn't cover yet.
- **60 fps overworld.** The game still runs at its own 30 steps a second; the
  port draws an extra 3D picture halfway between each pair, so walking and the
  camera look smoother. It rests by itself when an area runs slow.
- **Stereoscopic 3D.** Real per-vertex depth when you raise the 3D slider, the
  same model as the SoulSilver port, with a 2D depth mode, a strength setting,
  and a battle lock that keeps Pokémon on their platforms. With the slider
  down you get the flat game exactly.
- **Sharp text and scaling.** Game text is drawn at the 3DS screen's own
  resolution, and pixel edges stay crisp when the picture is scaled.
- **Fit options.** Show the game at its original size, fit both screens to
  the LCDs at 4:3, or fit only the top screen.
- **Bottom screen fill.** The lower screen fills the whole bottom LCD.
- **Rain and fog on the GPU**, so weather no longer drops the frame rate.

### Pokémon

- **Following Pokémon.** Gen 5 never had them; this port does. All 649
  species are covered: 546 use the games' own overworld sprites, the other 103
  can use an optional, credited fan sprite pack (see below), and anything left
  falls back to a sprite made from the battle sprites. Followers react when you
  talk to them, find items, hop to catch up, and follow the usual rules for
  bikes, surfing and buildings. You can pick which party member follows.
- **Overworld Pokémon.** Wild Pokémon appear in grass and water, chosen by the
  game's own encounter tables. Walk into one, or press A on it, to battle.
  They come in pairs and herds, take shelter in bad weather, and respect Repel
  and story partners. WILD + TOWNS also adds local residents in towns.

### Hunting

- **Hunt counter.** Counts wild encounters, shinies and soft resets in
  `hunt.txt` on the SD card. It never writes to your save.
- **Hunt page.** Press ZR in the overworld to see the current hunt's counts.
- **Battle info.** Press Y in a wild battle for a read-only overlay with the
  species, level and hunt counts.

### Sound

- **The DS sound driver.** Music and sound effects play through the game's own
  sound driver code, mixed on the CPU with the DS sound chip's math, at the
  DS's real sample clock. Notes start on time and keep their attack.
- **Loudness.** ORIGINAL is the DS exactly. CLEAN (the default) keeps the DS
  level but softens loud peaks instead of clipping. LOUD and MAX are louder.
- **DS voice limit.** 16 channels and the DS's music priority rules, as on
  the cartridge.

### Quality of life

- **Settings menu** on **L+R+Y**, or hold a finger on the top-left corner of
  the touch screen.
- **Soft reset** with L+R+START+SELECT, as on the DS.
- **C-Stick as D-pad**, and ZL/ZR as L/R or as B (run) and Y (registered item).
- **Text options:** fast text, hold B to skip, auto-advance. Off by default.
- **Auto-run** with the running shoes. Off by default.
- **Screenshots** with L+R+X+Y, saved as BMP files on the SD card.
- **Save export** from the SYSTEM tab, and optional save backups.
- **Low battery warning** on the top screen.
- **Seasonal and birthday effects** in the overworld. Off by default.

### Speed

The port spreads its work over the New 3DS's cores: a 3D worker thread,
split 2D drawing, split texture conversion, and file prefetch that learns
your routes and loads the next area while the card is idle.

## Installing

1. Make your own dump of Black 2 or White 2 (US/EU). Check it against this
   table:

   | Game | SHA1 |
   | --- | --- |
   | Black 2 (US/EU, NDSi enhanced) | `e51e6dfb8678a3d19dcd2a10691b96a569ca0abb` |
   | White 2 (US/EU, NDSi enhanced) | `b5d7490be7b415b8f1e672a53e978a9cc667e56a` |

2. Run the **Pokemon 3DS Builder**
   ([unowncollectables/patch-builder](https://github.com/unowncollectables/patch-builder))
   with your dump. It builds the game for your 3DS.
3. Put the result on your SD card the way the builder's instructions say,
   and start the game on your New 3DS.

The game keeps its files on the SD card:

| File | Where |
| --- | --- |
| Save | `sdmc:/3ds/black2_3ds/black2.sav` (White 2: `white2_3ds/white2.sav`) |
| Settings | `config.txt` in the same folder |
| Log | `log.txt` in the same folder |
| Hunt counts, screenshots | `hunt.txt`, `shot_*.bmp` in the same folder |

The save is the cartridge's own format and only the game writes it.

**Optional fan follower sprites.** 103 species have no overworld sprite in any
DS game. If you give the builder the fan-made overworld pack (the same
bring-your-own way as the game), those species use it instead of the fallback
sprite. Only art whose authors allow free use with credit is included, and the
builder writes a `FOLLOWER_CREDITS.txt` naming them (Unova Overworlds by
csandoval/myumorph, shiny set by 2and2makes5, compiled by MissingLukey). A few
forms are left out where an artist asks for permission first. The pack is
never in this repository.

## Settings

Open the menu with **L+R+Y**. L and R switch tabs, up and down pick a row,
A or right and X or left change it, and B, START or L+R+Y closes the menu; changes are saved to `config.txt`. A setting you have
changed keeps your value when you update; settings you never touched take the
new defaults. To go back to the defaults, delete `config.txt`.

Use ZL and ZR to page through a long list, or tap the scrollbar.
Y undoes the selected row before closing. Each tab keeps its position
until you close the menu. SELECT shows or hides DEBUG.

Rows marked *(exp.)* are experimental and may still need hardware testing.

### LOOK

| Setting | Default | What it does |
| --- | --- | --- |
| Scale | FIT | 1:1 original size, FIT both screens at 4:3, or TOP FIT. L+R+SELECT cycles it. |
| Sharp scaling | On | Crisp pixel edges when scaling. |
| Sharp game text | On | Game text at the LCD's own resolution. |
| GPU geometry *(exp.)* | On | Draw 3D scenes on the 3DS GPU. |
| GPU 3D without outlines | On | Skip polygon outlines so more scenes stay on the GPU. |
| GPU async readback | On | Lets the GPU draw ahead; the 3D layer shows one frame late. |
| Widescreen 3D | On | 3D scenes fill the wide top screen. |
| Stereo parallax 3D *(exp.)* | On | Real depth with the 3D slider up. |
| Stereo 2D depth | FOE DEEPER | Depth for flat layers in 3D: OFF, GENTLE or FOE DEEPER. |
| 3D strength | 1X | How far the 3D slider separates the eyes. |
| 3D look *(exp.)* | CLASSIC | With stereo parallax active, DEEP places scenery behind the screen. POP brings nearby objects forward. Field only. |
| Sharp menu text | On | Draw this menu with the game's font. |
| Bottom screen fill | On | Fill the bottom LCD. |

### BATTLE

| Setting | Default | What it does |
| --- | --- | --- |
| Battle Y info | On | Y in a wild battle shows species, level and hunt counts. |
| Battle notebook | Off | With Battle Y info enabled, open Y in the next offline wild or trainer battle. Left and Right change pages. Up and Down select a Pokémon. B closes the notebook. |
| Damage estimates | Off | With Battle notebook enabled, compare the active pair's per-hit ranges by move slot in offline singles. |
| Hunt counter | On | Counts encounters, shinies and soft resets in `hunt.txt`. |
| Hunt history | Off | On the ZR page, Left and Right browse recorded species. A returns to your current target and B closes the page. |
| Hunt page (ZR) | On | ZR in the overworld shows the hunt's counts. |

### PLAY

| Setting | Default | What it does |
| --- | --- | --- |
| Following Pokémon | On | Your Pokémon walks behind you. |
| Follower slot | LEAD | Which party member follows. |
| Overworld Pokémon | WILD + TOWNS | Wild Pokémon on the map; TOWNS adds residents. |
| Overworld count | AUTO | How many wild Pokémon can be out at once (up to 5). |
| Field notes (ZL) | Off | In the field with the normal C-Gear screen, use ZL to see party HP, 18 supplies, seasonal encounters and day care. Left/Right switch pages. Up/Down change habitat. B or ZL closes. Touch returns to the native screen. |
| ZL / ZR buttons | Off | ZL/ZR as L/R, or as B and Y. Leave off to use Field notes and Hunt history. |
| C-Stick | D-PAD | The C-Stick moves like the D-pad. |
| Special date effects | Off | Holiday and birthday particles. |
| Auto-run | Off | Run by default; B walks. |
| Fast text | Off | FAST or INSTANT text. |
| Hold B to skip text | Off | Hold B to finish and advance text boxes. |
| Auto-advance text | Off | Text boxes continue on their own. |

### SYSTEM

| Setting | Default | What it does |
| --- | --- | --- |
| Export save | | Copies the save to the `export` folder. |
| Soft reset | On | L+R+START+SELECT restarts the game. |
| C-Gear wireless | On | The C-Gear searches quietly instead of showing a wireless error. |
| Online check (test) | On | At launch, tests Wi-Fi and the Nintendo WFC host names and writes the result to `log.txt`. |
| Low battery warning | On | Shows LOW BATTERY when the battery is nearly empty. |

### AUDIO

| Setting | Default | What it does |
| --- | --- | --- |
| DS pitch clock | On | Sound at the DS's true sample clock. |
| Low notes in tune | On | Very low notes keep their true pitch. |
| CPU sound mixer *(exp.)* | On | Mixes sound with the DS sound chip's math. |
| Sound driver *(exp.)* | ORIGINAL | The game's own sound driver, or PORT for the port's older player. |
| Loudness | CLEAN | ORIGINAL, CLEAN, LOUD or MAX. Needs the CPU mixer. |
| DS voice limit | On | 16 channels with the DS's priority rules. |
| Adaptive audio *(exp.)* | Off | Temporarily adds up to six blocks (about 31 ms) when the CPU mixer or ORIGINAL driver queue runs low. |
| Mixer target / Audio underruns | Read only | Current target in blocks and the number of times the mixer ran dry since launch. |
| 3DS sound limiter | Off | The 3DS's own limiter (older behaviour, for comparison). |

### PERF

| Setting | Default | What it does |
| --- | --- | --- |
| Frame pacing | On | Shows each finished frame exactly once. |
| Zone prefetch *(exp.)* | On | Learns your routes and loads the next area early. |
| Boot prefetch *(exp.)* | On | Loads your last area while the title screen is up. |
| Bottom menu blends *(exp.)* | Off | Use GPU bottom composition for supported single-layer alpha effects. Requires GPU composition on DRAW, bottom composition, bottom fill and sharp scaling. |
| GPU compositor | DRAW | Compose the screens on the GPU. |
| GPU compose windows / bottom | On | Also compose windowed scenes and the bottom screen on the GPU. |
| GPU compose 3D *(exp.)* | On | Keep the top screen on the GPU with the 3D slider up. |
| GPU compose 3D blends *(exp.)* | On | Also keep hazy or see-through 3D frames on the GPU. |
| GPU compose effects *(exp.)* | On | Fades and battle dimming on the GPU. |
| Fog on the GPU | On | Rain and haze on the GPU's fog unit. |
| Readback / texture convert / 2D draw split | On | Share work across CPU cores. |
| Sharp text reuse *(exp.)* | Off | While a text box or menu is up over the field, reuse the last sharp-text drawing when nothing on the 2D layers changed. Same picture, less CPU time in Pokémon Centers and menus. |
| Faster triangle setup *(exp.)* | Off | Prepares 3D triangles for the GPU with multiplications instead of slow divisions. Helps busy places like Pokémon Centers. |
| 3D queue fast path *(exp.)* | Off | With the 3D worker thread ON, cheaper map drawing. Same picture. |
| Bigger texture cache *(exp.)* | Off | Keeps more 3D textures loaded, so fewer are converted again while you walk. Same picture. |
| GX fast paths | On | Faster 3D command decoding. |
| 3D worker thread *(exp.)* | ON | 3D transform on a second CPU core. |
| Core layout *(exp.)* | CLASSIC | GAME CORE 2 gives the game its own CPU core, for less overworld stutter. Sound stays off the core the 3DS system shares, so it doesn't stutter. GAME+SOUND 2 is the same but puts sound beside the game instead of beside the 3D drawing, which may give the overworld more speed. Takes effect at next launch. |
| Fewer 3D waits *(exp.)* | Off | 2D graphics loads go ahead while the 3D is still drawing. Same picture. |
| 3D hand-off *(exp.)* | Off | With the 3D worker thread on, hand the field's 3D drawing to it whole, leaving the game more time each frame. |
| Faster 3D slider *(exp.)* | Off | With the 3D slider up, keep the fast 3D paths running so the field stutters less. |
| Slider-up 3D in one pass *(exp.)* | Off | With the 3D slider up, draw both eyes' 3D in one go instead of one after the other. Same picture, less waiting each frame. |
| GPU halfway frames *(exp.)* | Off | Reuse geometry on supported frames with 60 fps field or battles enabled. Requires GPU composition and the slider down. |
| 60 fps field *(exp.)* | On | In-between pictures in the overworld. |
| 60 fps battles *(exp.)* | Off | Battles at the DS's full speed. See known issues. |
| GPU present *(exp.)* | Off | Upscale the top screen on the GPU; shows a few frames late. |

**Hotkeys:** L+R+Y settings, L+R+SELECT scale, L+R+START FPS counter,
L+R+X+Y screenshot, L+R+START+SELECT soft reset.

The FPS counter shows the rate of distinct top-screen pictures. AVG and
MAX measure host work. GAP is the longest time between completed host
presents, including waits. >50 MS counts gaps over 50 ms during the last
roughly half-second. A static picture can lower FPS without a long GAP.

## Known issues

- **White 2 has not been tested on hardware yet.** It builds from the same
  code as Black 2 and should play the same, but Black 2 is the tested game.
- Busy areas can still drop below 30 fps, with an occasional hitch when you
  enter an area.
- The 3D worker thread has shown a single flipped frame about once a minute
  in one test. If you see that, set *3D worker thread* to OFF and tell us.
- *60 fps battles* is off by default while it is being tested.
- **No online or local wireless play yet.** Trades, battles, the Union Room,
  GTS and Mystery Gift do not work. The online check only writes a test
  result to the log; it doesn't connect you to anything or touch your save.
  You can turn it off in the SYSTEM tab.
- The optional Battle notebook shows the opposing lineup, base type matchups
  and your party's IVs and EVs at battle entry. It excludes recorded, link
  and facility battles. Type matchups omit abilities, items and field effects.
  In a single wild battle, the catch page compares ten balls at action
  selection. It includes critical captures, current HP, status and turn
  bonuses. It shows the odds per throw regardless of bag contents.
  The optional damage page uses the active pair at action selection.
  It shows non-critical HP ranges for ordinary attacks in move order.
  Stat stages, type, same-type bonus, burn and sun or rain are included.
  It omits items, screens, most abilities and situational move bonuses.
  “Special rules” means the normal calculation is unsuitable.

## Reporting a bug

Post on the Reddit page (**[REDDIT LINK GOES HERE]**) or open an issue here.
Please include:

1. Which game (Black 2 or White 2) and the **build number** (on the settings
   menu card and on the first line of `log.txt`).
2. What you were doing and where in the game.
3. `log.txt` from the game's SD folder, right after it happens. The log is
   saved every few seconds, so close the game normally if you can. If a run
   hit an error, the next launch keeps that run's log as `log_crash.txt`:
   send that one too.
4. Your `config.txt`, if you changed any settings.
5. A screenshot (L+R+X+Y) if it's a picture problem.

## Building from source

For developers. You need devkitPro with `3ds-dev` and Python 3.11 or newer.
This builds the 3DS program only; it doesn't read or need a game file.

```sh
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
PBW2_LINK_GAME=1 bash scripts/n3ds_build.sh
```

`PBW2_LINK_GAME=1` links the whole game; without it the script builds only
the platform shell. That writes `n3ds/build/b2/black2_3ds.3dsx` and `n3ds/build/w2/white2_3ds.3dsx`
(and their `.elf` files). Build from a full git clone so the build number is
right. [docs/BUILDING.md](docs/BUILDING.md) has the details.

## Docs

| Doc | What it is |
| --- | --- |
| [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md) | What's new, for players |
| [docs/CHANGELOG.md](docs/CHANGELOG.md) | Every change, for developers |
| [docs/BUILDING.md](docs/BUILDING.md) | Build commands |
| [docs/WIRELESS.md](docs/WIRELESS.md) | The plan for online and local wireless |
| [docs/HANDOFF.md](docs/HANDOFF.md) | Port state and notes for contributors |
| [AGENTS.md](AGENTS.md) | Rules for contributors |
| [THIRD_PARTY.md](THIRD_PARTY.md) | Credits |

## Credits

The game code is the [pokebw2](https://github.com/fuddlesworth/pokebw2)
decompilation of Pokémon Black 2 and White 2, by the pokebw2 project and its
contributors (GPL-3.0). The port is by unowncollectables, written with
Claude (Anthropic); OpenAI's Codex and xAI's Grok helped with early work. Other third-party
code and references are listed in [n3ds/THIRD_PARTY.md](n3ds/THIRD_PARTY.md)
and [THIRD_PARTY.md](THIRD_PARTY.md).

Pokémon is a trademark of Nintendo, Creatures and GAME FREAK. This is an
unofficial fan project and is not affiliated with or endorsed by them.

## License

[GNU GPL v3.0](LICENSE). New port files are GPL-3.0 as well.
