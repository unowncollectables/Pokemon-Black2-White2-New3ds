<p align="center">
  <img src="assets/readme/cover.svg" alt="Pokémon Black 2 and White 2 for New 3DS: a black half and a white half split by a diagonal" width="900">
</p>

<h1 align="center">Pokémon Black 2 &amp; White 2 for New 3DS</h1>

<p align="center">
  Unova in widescreen, with real stereoscopic 3D, a 60-fps-style overworld, followers, wild Pokémon on the map, and the DS's own sound driver.
</p>

<p align="center">
  <a href="#setup"><img alt="New 3DS / New 2DS XL" src="https://img.shields.io/badge/New_3DS_%2F_New_2DS_XL-1b1b1f?style=flat-square"></a>
  &nbsp;
  <a href="LICENSE"><img alt="License: GPL v3" src="https://img.shields.io/badge/license_GPL_v3-4a4e5a?style=flat-square"></a>
  &nbsp;
  <a href="#status"><img alt="Status: in active development" src="https://img.shields.io/badge/status%3A_in_active_development-8a6232?style=flat-square"></a>
  &nbsp;
  <a href="#status"><img alt="Black 2 played on hardware, White 2 not yet" src="https://img.shields.io/badge/Black_2_on_hardware-White_2_not_yet-3d5a80?style=flat-square"></a>
  &nbsp;
  <a href="#features"><img alt="Wide View + stereo 3D" src="https://img.shields.io/badge/Wide_View_%2B_stereo_3D-3d5a80?style=flat-square"></a>
  &nbsp;
  <a href="https://discord.gg/VbCzqKkJcU"><img alt="Join the Discord" src="https://img.shields.io/badge/Discord-Unown_Collectables-5865f2?style=flat-square"></a>
</p>

<p align="center">
  <a href="https://github.com/unowncollectables/patch-builder/releases/latest"><strong>Download the Windows builder</strong></a>
  &nbsp;·&nbsp;
  <a href="#setup"><strong>Setup guide</strong></a>
  &nbsp;·&nbsp;
  <a href="#settings"><strong>Settings</strong></a>
  &nbsp;·&nbsp;
  <a href="#status"><strong>Status &amp; what's new</strong></a>
  &nbsp;·&nbsp;
  <a href="docs/BUILDING.md"><strong>Build from source</strong></a>
  &nbsp;·&nbsp;
  <a href="https://discord.gg/VbCzqKkJcU"><strong>Join the Discord</strong></a>
</p>

<p align="center">
  <sub>Bring your own game. This repository has no ROM, no game data and no installer.</sub>
</p>

## Contents

<table>
  <tr>
    <td width="33%"><a href="#see-it-in-play">See it in play</a> · <a href="#features">Features</a></td>
    <td width="33%"><a href="#about">About</a></td>
    <td width="33%"><a href="#setup">Setup</a></td>
  </tr>
  <tr>
    <td><a href="#settings">Settings</a></td>
    <td><a href="#wireless--online">Wireless &amp; online</a></td>
    <td><a href="#status">Status</a> · <a href="#whats-new">What's new</a></td>
  </tr>
  <tr>
    <td><a href="#when-something-looks-wrong">Bug reports</a></td>
    <td><a href="#for-developers">For developers</a></td>
    <td><a href="#credits">Credits</a> · <a href="#legal">Legal</a></td>
  </tr>
</table>

---

## See it in play

<p align="center">
  <sub>Fresh captures from <code>main</code> at <a href="https://github.com/unowncollectables/Pokemon-Black2-White2-New3ds/commit/978718d6d9">978718d</a> (build 125), 21 December 2026.</sub>
</p>

### Unova in Wide View

The overworld draws out to the sides of the wide top screen. Your lead Pokémon walks behind you, and wild Pokémon wander the map around you.

<table>
  <tr>
    <td align="center" width="50%" valign="top">
      <img src="assets/screens/field-follower.png" alt="A Unova town in Wide View with a following Pokémon behind the player, a wild Pokémon by the bridge, and the C-Gear on the touch screen" width="360"><br>
      <sub>Wide View, a Pokémon following you, and one of Unova's wild Pokémon out on the map.</sub>
    </td>
    <td align="center" width="50%" valign="top">
      <img src="assets/screens/field-wild.png" alt="A wild Pokémon standing close to the player and a following Pokémon beside a town fountain, drawn across the full wide top screen" width="360"><br>
      <sub>The top screen alone: a follower at your side and a wild Pokémon close by, with the town's own people around the fountain.</sub>
    </td>
  </tr>
</table>

### The Settings app

Open it with <kbd>L</kbd> + <kbd>R</kbd> + <kbd>Y</kbd>. Every feature the port adds is a toggle here, and the top screen explains the row you're on.

<table>
  <tr>
    <td align="center" width="50%" valign="top">
      <img src="assets/screens/settings-wide.png" alt="The Settings app on the LOOK tab with Widescreen 3D selected and on" width="360"><br>
      <sub>LOOK: Widescreen 3D, stereo depth, scale and sharp menu text.</sub>
    </td>
    <td align="center" width="50%" valign="top">
      <img src="assets/screens/settings-follower.png" alt="The Settings app on the PLAY tab with Following Pokémon selected and on" width="360"><br>
      <sub>PLAY: Following Pokémon, the follower slot, text options and auto-run.</sub>
    </td>
  </tr>
</table>

<sub>Captured in standard <a href="https://azahar-emu.org/">Azahar</a> 2127.1.1 in New 3DS mode at native resolution, on a throwaway copy of a save, so nothing here touched a real save. Images show mono output: stereo depth and real-hardware frame rate can't be shown by screenshots. The Hunt page and battle overlays aren't pictured yet. <a href="assets/screens/README.md">Capture notes</a>.</sub>

---

## Features

**Unova, rebuilt for the New 3DS.** The game plays as it did on the DS: same story, same rules, same timings. No cheats, no fast-forward, no randomizer. Everything the port adds is a setting you can change, and a fresh install starts with the setup the port's author plays on every day.

<table>
  <tr>
    <td width="33%" valign="top"><strong>Widescreen 3D.</strong><br>The overworld and battles draw out to the sides of the wide top screen instead of sitting in a 4:3 box.</td>
    <td width="33%" valign="top"><strong>Stereoscopic 3D.</strong><br>Per-vertex depth when you raise the 3D slider, with a strength setting and a battle lock that keeps Pokémon on their platforms. Slider down gives the flat game exactly.</td>
    <td width="33%" valign="top"><strong>60 fps overworld.</strong><br>The game keeps its own 30 steps a second. The port draws an extra 3D picture halfway between each pair, so walking and the camera look smoother. It rests by itself when an area runs slow.</td>
  </tr>
  <tr>
    <td valign="top"><strong>Following Pokémon.</strong><br>Gen 5 never had them. All 649 species are covered, and you pick which party member follows.</td>
    <td valign="top"><strong>Overworld Pokémon.</strong><br>Wild Pokémon appear on the map and notice you, nap, hop and call out. Walk into one, or press A on it, to battle.</td>
    <td valign="top"><strong>The DS sound driver.</strong><br>Music and effects play through the game's own sound driver code, mixed with the DS sound chip's math at the DS's real sample clock.</td>
  </tr>
  <tr>
    <td valign="top"><strong>Hunting tools.</strong><br>A hunt counter, a ZR hunt page, and a read-only Y overlay in wild battles. None of them touch your save.</td>
    <td valign="top"><strong>Sharp text.</strong><br>Game text and the Settings menu are drawn at the 3DS screen's own resolution, and pixel edges stay crisp when the picture is scaled.</td>
    <td valign="top"><strong>Made for the New 3DS.</strong><br>The GPU draws 3D scenes and composes the screens, and the work is spread over the New 3DS's cores. Your save is the cartridge's own format.</td>
  </tr>
</table>

### Picture

- **Drawn on the 3DS GPU.** 3D scenes and the screen composition run on the 3DS's own graphics chip. The DS's software path stays as a fallback for anything the GPU path doesn't cover yet.
- **Fit options.** Show the game at its original size, fit both screens to the LCDs at 4:3, or fit only the top screen. The lower screen can fill the whole bottom LCD.
- **Sharp scaling and sharp game text.** Crisp pixel edges when scaled, and native-resolution text.
- **Rain and fog on the GPU,** so weather no longer drops the frame rate.
- **Stereo depth for flat layers.** In 3D, flat layers can get gentle or FOE DEEPER depth, and a 3D strength of 1X, 1.5X or 2X.

### Pokémon

- **Following Pokémon.** 546 species use the games' own overworld sprites. The other 103 can use an optional, credited fan sprite pack (see [Setup](#setup)), and anything left falls back to a sprite made from the battle sprites. Followers react when you talk to them, find items, hop to catch up, and follow the usual rules for bikes, surfing and buildings. They also hop for joy when a wild of their own species, or a shiny, comes over.
- **Overworld Pokémon, SoulSilver-style.** Wild Pokémon spawn around you on their own, from the area's own encounter tables, with the game's slot rates, season, swarms, Repel and lead abilities. They come in pairs and herds, cast a shadow on land, sink into tall grass, and show a "!" and a hop when they notice you. They nap at night with Zz, get scared off by a much stronger lead, step aside for NPCs, and sparkle when shiny. In heavy weather fewer stay out. **WILD + TOWNS** adds a resident in each Unova town (A turns it and plays its cry; no battle). Walking into one starts its own battle.

### Hunting

- **Hunt counter.** Counts wild encounters, shinies and soft resets in `hunt.txt` on the SD card. It never writes to your save.
- **Hunt page.** Press ZR in the overworld to see the current hunt's counts.
- **Battle info.** Press Y in a wild battle for a read-only overlay with the species, level and hunt counts.

### Sound

- **ORIGINAL sound driver (default).** The DS's own sound driver code runs the music and sound effects, mixed on the CPU with the DS sound chip's math. Notes start on time and keep their attack. The port's older player is still there as PORT.
- **Loudness.** ORIGINAL is the DS exactly. CLEAN (the default) keeps the DS level but softens loud peaks instead of clipping. LOUD and MAX are louder.
- **DS voice limit.** 16 channels and the DS's music priority rules, as on the cartridge.

### Quality of life

- **Settings menu** on <kbd>L</kbd> + <kbd>R</kbd> + <kbd>Y</kbd>, or hold a finger on the top-left corner of the touch screen.
- **Soft reset** with <kbd>L</kbd> + <kbd>R</kbd> + <kbd>START</kbd> + <kbd>SELECT</kbd>, as on the DS. The game never resets itself.
- **C-Stick as D-pad,** and ZL/ZR as L/R or as B (run) and Y (registered item).
- **Text options:** fast text, hold B to skip, auto-advance. Off by default.
- **Auto-run** with the running shoes. Off by default.
- **Screenshots** with <kbd>L</kbd> + <kbd>R</kbd> + <kbd>X</kbd> + <kbd>Y</kbd>, saved as BMP files on the SD card.
- **Save export** from the SYSTEM tab, and optional save backups.
- **Low battery warning** on the top screen.
- **Holiday and birthday effects** in the overworld. Off by default.

### Speed

The port spreads its work over the New 3DS's cores: a 3D worker thread, split 2D drawing, split texture conversion, and file prefetch that learns your routes and loads the next area while the card is idle. Several finer-grained options are experimental and live under SYSTEM in Settings. Busy areas such as Pokémon Centers can still dip below 30 fps; see [Status](#status).

## About

**Pokémon Black 2 & White 2 for New 3DS** is a fan-made, native New Nintendo 3DS port of Pokémon Black 2 and Pokémon White 2. It is not an emulator and not a ROM hack: it is the game's own code, rebuilt from the [pokebw2](https://github.com/fuddlesworth/pokebw2) decompilation (GPL-3.0) and compiled for the New 3DS. It runs on the 804 MHz CPU and the 3DS GPU, uses real stereoscopic 3D, and keeps its files on the SD card.

It targets the **New 3DS, New 3DS XL and New 2DS XL** with custom firmware. The original 3DS and 2DS are not supported.

This repository holds source code, tooling and documentation. It contains no ROMs, game data, saves, or prebuilt game packages. You build your own copy from a legally dumped Black 2 or White 2 you own. There is no ROM picker inside the port; the [Pokémon 3DS Builder](https://github.com/unowncollectables/patch-builder) is the way in.

## Setup

Build from your own US/EU cartridge dump. The repository has no ROM in it. If you already play this port, copy your save off the SD card before replacing the build.

### 1. Check your kit

| You need | |
| --- | --- |
| Console | New Nintendo 3DS, New 3DS XL, or New 2DS XL with custom firmware. See the [3DS Hacks Guide](https://3ds.hacks.guide/). |
| Game | Your own dump of Pokémon Black 2 or White 2 (US/EU, NDSi enhanced). Check it against the table below. |
| SD card | The card you use with the console. |

| Game | SHA1 of the dump |
| --- | --- |
| Black 2 | `e51e6dfb8678a3d19dcd2a10691b96a569ca0abb` |
| White 2 | `b5d7490be7b415b8f1e672a53e978a9cc667e56a` |

### 2. Build your copy

On **Windows 10/11**, open [Pokémon 3DS Builder](https://github.com/unowncollectables/patch-builder) and choose your dump. It builds the game for your 3DS from this repository's `main` branch. Put the result on your SD card the way the builder's instructions say, then start the game on your New 3DS.

<details>
<summary><strong>Build the program by hand on Linux or WSL</strong></summary>

You need devkitPro with `3ds-dev` and Python 3.11 or newer. This builds the 3DS program only; it doesn't read or need a game file.

```sh
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
PBW2_LINK_GAME=1 bash scripts/n3ds_build.sh
```

`PBW2_LINK_GAME=1` links the whole game; without it the script builds only the platform shell. That writes `n3ds/build/b2/black2_3ds.3dsx` and `n3ds/build/w2/white2_3ds.3dsx` (and their `.elf` files). Build from a full git clone so the build number is right. [docs/BUILDING.md](docs/BUILDING.md) has the details.

</details>

### 3. Optional: fan follower sprites

103 species have no overworld sprite in any DS game. If you give the builder the fan-made overworld pack (the same bring-your-own way as the game), those species use it instead of the fallback sprite. Only art whose authors allow free use with credit is included, and the builder writes a `FOLLOWER_CREDITS.txt` naming them (Unova Overworlds by csandoval/myumorph, shiny set by 2and2makes5, compiled by MissingLukey). A few forms are left out where an artist asks for permission first. The pack is never in this repository.

You can download the pack from its [PokéCommunity thread](https://www.pokecommunity.com/threads/all-overworld-pokemon-shinys-and-forms-included-up-to-black-and-white.330824/).

<details>
<summary><strong>Save files and SD card layout</strong></summary>

Black 2 keeps its files in `sdmc:/3ds/black2_3ds/`. White 2 uses the same names in `sdmc:/3ds/white2_3ds/`, with `white2.sav`.

| File | Role |
| --- | --- |
| `black2.sav` | The save, in the cartridge's own format. Only the game writes it. |
| `black2.sav.bak1` | A backup of the save, only if you turn Save backups on (DEBUG tab). |
| `config.txt` | Settings. Delete a line to return that key to its built-in default. |
| `hunt.txt` | Hunt counts. Separate from the save. |
| `shot_*.bmp` | Screenshots from L+R+X+Y. |
| `log.txt` | The current run's log. A log from a run that failed is kept as `log_crash.txt` and the last clean one as `log_prev.txt`. |
| `export/` | Save copies from the SYSTEM tab's Export save. |

HOME Menu title IDs: Black 2 `000400000F7D4200`, White 2 `000400000F7D4300`.

To bring in a cartridge, flashcart or emulator save, copy it over a *copy* of the save file and keep the original somewhere safe. There is no import step and the port never edits save contents.

</details>

## Settings

Open the menu with <kbd>L</kbd> + <kbd>R</kbd> + <kbd>Y</kbd>. L and R switch tabs, up and down pick a row, A or right and X or left change it, and B, START or L+R+Y closes the menu. Changes are saved to `config.txt`. A setting you have changed keeps your value when you update; settings you never touched take the new defaults. To go back to the defaults, delete `config.txt`.

Rows marked *(exp.)* are experimental: they work on the author's console but may still have rough edges. If something looks wrong, turning one off is the first thing to try. With a setting off, the game behaves as it did before that feature existed.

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
| 3D strength | 1X | How far the 3D slider separates the eyes: 1X, 1.5X or 2X. |
| Sharp menu text | On | Draw this menu with the game's font. |
| Bottom screen fill | On | Fill the bottom LCD. |

### BATTLE

| Setting | Default | What it does |
| --- | --- | --- |
| Battle Y info | On | Y in a wild battle shows species, level and hunt counts. |
| Hunt counter | On | Counts encounters, shinies and soft resets in `hunt.txt`. |
| Hunt page (ZR) | On | ZR in the overworld shows the hunt's counts. |

### PLAY

| Setting | Default | What it does |
| --- | --- | --- |
| Following Pokémon | On | Your Pokémon walks behind you. |
| Follower slot | LEAD | Which party member follows. Empty, egg or fainted slots fall back to the lead. |
| Overworld Pokémon | WILD + TOWNS | OFF, WILD (wild Pokémon on the map) or WILD + TOWNS (adds town residents). OFF leaves the game unchanged. |
| Overworld count | AUTO | How many wild Pokémon can be out at once (up to 5). AUTO goes by how much grass and water is around you. |
| ZL / ZR buttons | Off | ZL/ZR as L/R, or as B (hold to run) and Y (registered item). |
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
| Frame pacing | On | Shows each finished frame exactly once. |
| Soft reset | On | L+R+START+SELECT restarts the game. |
| 60 fps field *(exp.)* | On | An extra 3D picture halfway between each pair of field frames. Needs the GPU compositor on DRAW. |
| 60 fps battles *(exp.)* | Off | Battles run at the DS's full speed, drawing their 3D every second frame. |
| Zone prefetch *(exp.)* | On | Learns your routes and loads the next area early. |
| Boot prefetch *(exp.)* | On | Loads your last area while the title screen is up. |
| DS pitch clock | On | Sound at the DS's true sample clock. |
| Low notes in tune | On | Very low notes keep their true pitch. |
| CPU sound mixer *(exp.)* | On | Mixes sound with the DS sound chip's math. |
| Sound driver *(exp.)* | ORIGINAL | The game's own sound driver, or PORT for the port's older player. |
| Loudness | CLEAN | ORIGINAL, CLEAN, LOUD or MAX. Needs the CPU mixer. |
| DS voice limit | On | 16 channels with the DS's priority rules. |
| 3DS sound limiter | Off | The 3DS's own limiter (older behaviour, for comparison). |
| Fog on the GPU | On | Rain and haze fog drawn by the GPU's fog unit. |
| Low battery warning | On | Shows LOW BATTERY on the top screen. |
| C-Gear wireless | On | The C-Gear turns on and searches quietly instead of showing a wireless error. |
| Online check *(test)* | On | At launch, checks Wi-Fi and the Nintendo WFC host names and writes the result to the log. |

<details>
<summary><strong>Speed and performance options (SYSTEM tab)</strong></summary>

These change how the port gets the same picture on screen, not what the game does. Anything marked *(exp.)* can be turned off if something looks wrong. Rows that say "next launch" take effect after you relaunch.

| Setting | Default | What it does |
| --- | --- | --- |
| GPU compositor | DRAW | CENSUS only logs what the GPU could compose; DRAW composes eligible frames on the GPU. |
| GPU compose windows | On | Also compose frames with windows (spotlights, menus) on the GPU. |
| GPU compose bottom *(exp.)* | On | Draw the bottom screen on the GPU. |
| GPU compose 3D *(exp.)* | On | Draw the top screen on the GPU while the 3D slider is up. |
| GPU compose 3D blends *(exp.)* | On | Keep 3D-slider frames with haze, fades or see-through 3D on the GPU. |
| GPU compose effects *(exp.)* | On | Compose brightness effects (battle dimming, field fades) on the GPU. |
| GPU present *(exp.)* | Off | Upscale the widescreen top picture on the GPU inside the game's own frame. |
| 3D worker thread *(exp.)* | ON | Moves the 3D transform to a second CPU core. CHECK takes the same path on one core, for comparison. |
| Core layout *(exp.)* | CLASSIC | CLASSIC, GAME CORE 2 (the game gets its own core) or GAME+SOUND 2 (sound stays with the game). Next launch. |
| Readback split | On | Convert the 3D picture on two CPU cores. |
| Texture convert split | On | Convert new 3D textures on three CPU cores; shorter pauses at doors. |
| 2D draw split | On | Draw the 2D layers on two CPU cores. |
| GX fast paths | On | Faster 3D command decoding, same picture. |
| 3D queue fast path *(exp.)* | Off | Hand 3D commands to the worker with less back and forth. |
| Fewer 3D waits *(exp.)* | Off | Let 2D graphics loads go ahead while the 3D is still drawing. |
| 3D hand-off *(exp.)* | Off | Hand the field's 3D commands to the worker whole. |
| Faster 3D slider *(exp.)* | Off | Keep the worker's fast paths while the 3D slider is up. |
| Slider-up 3D in one pass *(exp.)* | Off | Draw both eyes' 3D in one GPU pass. |
| Bigger texture cache *(exp.)* | Off | Keep up to 4096 3D textures instead of 1024. |
| Sharp text reuse *(exp.)* | Off | Reuse the last sharp-text drawing when nothing on the 2D layers changed. |
| Faster triangle setup *(exp.)* | Off | Prepare triangles with multiplications instead of divisions. |

</details>

<details>
<summary><strong>DEBUG tab</strong></summary>

Press SELECT inside the menu to show or hide the DEBUG tab. It holds the FPS counter (off), Save backups (off), Log mode (QUIET or VERBOSE, next launch), Tiled sharp scaler (on), and read-only diagnostics for the config store and display flags.

</details>

## Wireless & online

Online and local wireless features do **not** work yet: no Union Room, trades, GTS or Mystery Gift. The Wi-Fi work so far only links the network stack, and the **Online check** setting writes a test result to the log. **C-Gear wireless** lets the C-Gear start without an error. The plan and its stages are in [docs/WIRELESS.md](docs/WIRELESS.md). None of it touches your save.

## Status

This is a work in progress that gets tested on real hardware. The build number is on the Settings card and in the log header.

**Discord.** The project has a Discord, [Unown Collectables](https://discord.gg/VbCzqKkJcU). Ask for help and post bug reports as pasted text. No ROMs, dumps, BIOS files, keys or saves.

- **Black 2 works on New 3DS hardware:** boot, intro, title, new game and continue, the overworld with GPU geometry and widescreen 3D, interiors and the Pokémon Center, door fade-ins on the GPU, battles, sharp game text, saves, soft reset, the sound driver, the follower, and the hunt tools.
- **White 2** builds from the same source with the same checks, but has not been played on hardware yet. It follows Black 2's testing.
- **Wireless and online** are not working yet (see above).

<details>
<summary><strong>Known issues and hardware checks</strong></summary>

- **Speed.** The field runs at the game's own 30 ticks a second and mostly holds it, but heavy areas, busy interiors such as Pokémon Centers, and the 3D slider can still push it lower, with an occasional hitch when entering an area. The experimental speed options are aimed at this.
- **60 fps battles** are off by default and experimental.
- **Cave freeze.** One report of a black screen and freeze in a cave is not explained. Logging is in, and the cartridge-check fix below may have removed the cause. If it happens again, send `log.txt`.
- **Battle freezes.** Earlier battle freezes may be explained by the same cartridge-check fix. Not confirmed.
- **Overworld Pokémon.** Wilds you ran from do not stay after a battle, there are no charge battles, and Flash does not gate them in dark caves. The notice cry and the new shadow and grass looks still want more hardware time.
- **White 2** has not been played on a console yet.

See [docs/HANDOFF.md](docs/HANDOFF.md) for test results and open work.

</details>

### What's new

December 2026, newest first.

- **Sharper, steadier performance options (Dec 12–15).** New experimental SYSTEM options: Core layout (including GAME+SOUND 2), Faster 3D slider, Slider-up 3D in one pass, Faster triangle setup, Sharp text reuse, 3D queue fast path, Fewer 3D waits, 3D hand-off, and Bigger texture cache. All are off by default except the 3D worker thread.
- **Logger keeps the failed run's log (Dec 15).** After a failed run, the next boot keeps that log as `log_crash.txt` instead of overwriting it with a clean run.
- **Audio off the system core (Dec 15).** The audio worker now runs with the 3D worker instead of on the core the 3DS system shares, aimed at small audio stutters. A hardware check is still pending.
- **New defaults (Dec 8–9).** A fresh install now starts with the author's everyday setup: fit with sharp scaling, stereo depth, the GPU paths, the 3D worker thread, 60 fps overworld, the DS sound driver with the CPU mixer, following and overworld Pokémon, C-Stick as D-pad, the hunt tools and file prefetch. 60 fps battles stay off.
- **60 fps battles (Dec 8).** Optional and experimental.
- **Overworld Pokémon closer to SoulSilver (Dec 7–8).** Wild Pokémon now spawn on their own around you, with an Overworld count setting, plus shadows, tall-grass sink, a notice "!" and hop, naps with Zz, level-based reactions, pace variety, NPC step-aside, a shiny sparkle, and a follower that hops for joy.
- **Settings menu "é" fix (Dec 7).** "Pokémon" no longer shows as "Pok??mon" in the Settings menu. In-game text was never affected.
- **Cartridge checks answer like a real cart (Dec 7).** The game's built-in DS copy-protection checks now pass the way they do on a genuine cartridge, so the game no longer runs its tamper paths. That removes background tasks and memory the old stubs leaked over a long session. No setting.
- **Hang and freeze fixes (Dec 6–7).** A battle-weather stall guard, a hang and crash watchdog, and a fix for a move-list freeze caused by two spin locks on one core. Cave-freeze logging added.
- **3D slider deadzone (Dec 7).** 3D no longer switches on when the slider is all the way down.
- **Original sound driver (Dec 6–7).** The DS's own sound driver is available as the ORIGINAL setting, with PORT as the older player. ORIGINAL is the default.
- **Overworld Pokémon (Dec 5).** Visible wild Pokémon and town residents arrive.

Earlier: the GPU compositor, 60 fps overworld, rain and fog on the GPU, the CPU sound mixer, Loudness and DS voice limit, interiors and Pokémon Center textures, and the following Pokémon. Every change, one line per merged pull request, is in [docs/CHANGELOG.md](docs/CHANGELOG.md), and player-facing notes are in [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md).

### When something looks wrong

Open an issue on this repository and include:

1. Which game (Black 2 or White 2) and the build number from the Settings card.
2. What you were doing, and where in the game.
3. Your `log.txt` (and `log_crash.txt` if there is one) from the game's SD folder. Check it for anything personal before posting.
4. Your `config.txt`, if you changed any settings. Most experimental options can be turned off to compare.
5. A screenshot (L+R+X+Y) if it's a picture problem.

## For developers

The game code is the pokebw2 decompilation; the port's platform layer (rendering, audio, input, saves, settings) lives in `n3ds/`. Game-side changes outside `n3ds/` are kept small and each is behind a setting or leaves behaviour unchanged. Contributors should read [AGENTS.md](AGENTS.md) first: the save format never changes, every feature is a Settings toggle, and game logic and timing stay as on the DS.

```sh
PBW2_LINK_GAME=1 make -C n3ds b2   # Black 2 (also: w2)
```

| Doc | What it is |
| --- | --- |
| [docs/BUILDING.md](docs/BUILDING.md) | Build commands |
| [docs/HANDOFF.md](docs/HANDOFF.md) | Port state and notes for contributors |
| [docs/CHANGELOG.md](docs/CHANGELOG.md) | Every change, for developers |
| [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md) | What's new, for players |
| [docs/WIRELESS.md](docs/WIRELESS.md) | The plan for online and local wireless |
| [AGENTS.md](AGENTS.md) | Rules for contributors |
| [CONTRIBUTING.md](CONTRIBUTING.md) | How to contribute |
| [THIRD_PARTY.md](THIRD_PARTY.md) and [n3ds/THIRD_PARTY.md](n3ds/THIRD_PARTY.md) | Credits and licenses |

## Credits

- The game code is the [pokebw2](https://github.com/fuddlesworth/pokebw2) decompilation of Pokémon Black 2 and White 2, by the pokebw2 project and its contributors (GPL-3.0).
- The port is by [unowncollectables](https://github.com/unowncollectables), who leads the project and tests on hardware. Claude (Anthropic), OpenAI's Codex and Grok Bot contributed code, tooling and documentation.
- The [SoulSilver New 3DS port](https://github.com/unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds) and the [Platinum port](https://github.com/unowncollectables/3ds-platinum) are the sister projects: their rendering, input, settings, hunt, date-effect and soft-reset ideas and code were adapted here under the GPL, with the details kept in the third-party notices.
- The ORIGINAL sound driver builds on the NitroSDK sound driver decompilation from [pret/pokediamond](https://github.com/pret/pokediamond). Sound and graphics behaviour was also checked against [melonDS](https://github.com/melonDS-emu/melonDS) and [DeSmuME](https://github.com/TASEmulators/desmume).
- Optional follower sprites: Unova Overworlds by csandoval/myumorph, shiny set by 2and2makes5, compiled by MissingLukey ([PokéCommunity thread](https://www.pokecommunity.com/threads/all-overworld-pokemon-shinys-and-forms-included-up-to-black-and-white.330824/)).
- [devkitPro](https://devkitpro.org/), libctru and citro3d provide the 3DS toolchain.
- Thanks to everyone who tests builds and shares logs. See [THIRD_PARTY.md](THIRD_PARTY.md) and [n3ds/THIRD_PARTY.md](n3ds/THIRD_PARTY.md) for full attributions.

## Legal

This unofficial, personal-use fan project is licensed under the [GNU GPL v3](LICENSE); new port files are GPL-3.0 as well. You supply the original game data by dumping your own cartridge. The repository contains source code and documentation only: no ROMs, game assets, saves or builds. Pokémon is a trademark of Nintendo, Creatures and GAME FREAK. This project is not affiliated with or endorsed by them.
