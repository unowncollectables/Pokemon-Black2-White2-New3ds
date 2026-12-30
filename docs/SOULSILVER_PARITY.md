# SoulSilver parity for Black 2 and White 2

The reference is [HeartGold and SoulSilver for New 3DS](https://github.com/unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds).
Both Gen 5 builds use the same changes. Keep the original game clocks, DS save format and DS build.
New gameplay and experimental paths start off in L+R+Y. Preserve existing config values.
Source and tests only on this branch. No installer, dumps, user data or version edits.

## Player controls

Open Settings with **L+R+Y**. ZL and ZR page through a list. You can
also tap the scrollbar. Y restores the selected row to its value when
you opened Settings. SELECT toggles the DEBUG tab.

| Option | How to use it |
| --- | --- |
| Field notes | Leave ZL/ZR remapping off. Press ZL on the normal C-Gear screen. Tap a tile or use Left and Right. Tap Close or press ZL to exit. See the eleven pages below. |
| Hunt history | Leave ZL/ZR remapping off. Press ZR and use Left and Right to browse species. A returns to your target and B closes the page. |
| Battle notebook | Turn on Battle Y info before entering an offline wild or trainer battle. Press Y to open, Left and Right to turn pages, Up and Down to select a Pokémon, and B to close. |
| Damage estimates | Enable the notebook to compare move ranges for the active pair in singles. See the limitations below. |
| 3D look | With field parallax active, DEEP moves scenery behind the screen and POP brings nearby objects forward. |
| Adaptive audio | Compare the mixer target and underrun counts on the same route with this option off and on. |
| GPU halfway frames | Turn on GPU composition and the field or battle 60 fps option, then lower the stereo slider. |
| Bottom menu blends | Enable GPU composition, bottom composition, FULL bottom size and sharp scaling for supported single-layer effects. |

## Field loading and frame timing

Walking across a connected map now updates prefetch from the player's
current zone. Warp loads still report the destination before reading its
files. The loader also learns up to eight small late block misses per
zone entry. A separate six-entry cache reuses decoded wild sprites across
companion slots. Species, form, sex and shininess must all match.

For a hardware check, walk from Floccesy Town onto Route 20, then north
to Floccesy Ranch. Repeat the trip with visible encounters enabled. Check
the zone sequence, whether the sprites look correct, and frame times as
groups appear. Use the same save, display settings and route for comparisons.

## Work in order

1. Stabilize field and battle frame delivery. Reuse vertex data for the halfway frame,
   check bottom-screen blend fallbacks, compare core layouts and stereo work, and measure
   cache churn and audio underruns on hardware.
2. Align the settings, controls, sharp text, wide layouts and stereo depth choices.
   Keep performance experiments separate from everyday player options.
3. Build out the Y battle pages and ZR hunting tools. Use Gen 5 data for type hints,
   catch odds, damage ranges, trainer teams and IV/EV views. Verify against battle fixtures.
4. Give the C-Gear map, party, bag, encounter search, breeding and daily activity pages.
   Yield touch and buttons to native screens, cutscenes and wireless flows.
5. Expand follower interactions, visible encounters, residents and weather using Unova rules.
   Verify encounters match their field previews, including forms, shinies and season changes.
6. Verify Mobile PC and Tap to Fly on hardware, including cancellation and returning to the field.
   No automatic saves, resets or relaunches.
7. Verify Mystery Gift, GTS, local trades and battles separately with Gen 5 protocols.
   Test local exchanges on two New 3DS systems before claiming support.
8. Only after all game-specific work is verified, extract proven common pieces with
   Platinum and SoulSilver. Keep game data, timing, rules and save ownership per game.

## First playable test checklist

The first eight branch commits implement parts of steps 1–3. Both editions
linked with devkitARM and passed the 3DSX relocation check. The new platform
code was rebuilt from scratch against each game's object set. The three
edited battle files produced unchanged preprocessed DS code in both editions.
The DS matching ROM rebuild and New 3DS hardware checks remain open.

Use L+R+Y to change one setting at a time. Keep a copy of the original
configuration for the comparison.

| Area | First check | Watch for |
| --- | --- | --- |
| Settings | Switch between AUDIO, PERF and SYSTEM. Page with ZL/ZR, tap the rail, undo a row with Y. | Each tab should remember the row until the menu closes. |
| Field | With 60 fps field on and the slider down, enable GPU halfway frames. | Check walking past fences and turning at doorways. Compare worker and GPU times. |
| Menus | With GPU composition on DRAW, bottom composition and sharp scaling on, and Bottom size set to FULL, enable Bottom menu blends. | Compare the cursor, text, sprites and fades in Fight and Bag. |
| Stereo | With parallax on and the slider up, compare CLASSIC, DEEP and POP. | Check the ground under the player, warps, battles and return to the field. |
| Hunts | Enable Hunt history. Leave ZL / ZR buttons off. Use ZR, Left/Right and A. | Check two species and a relaunch. Older counts already lost cannot be recovered. |
| Battles | Enable Battle Y info and Battle notebook before a normal offline encounter. Press Y and use Left/Right. | Check the opposing team, type chart and party IV/EV values. In a single wild encounter compare Quick and Timer on different turns. |

### Repeatable math and persistence checks

From the repository root in a POSIX shell with a C compiler, run the following.
These tests need no game data. These programs also passed as ARM binaries
in CPU emulation. They do not exercise the PICA GPU, physical displays, audio
or SD writes.

```sh
set -e
out=$(mktemp -d)
for test in catch_odds hunt_record field_depth gc_bottom_alpha config_batch mix_lead field_notes present_interval
do
    cc -O2 -In3ds/source -In3ds/nitro "n3ds/tests/$test.c" -lm -o "$out/$test"
    "$out/$test"
done
cc -O2 -DPBW2_FPS60_HOST_TEST -In3ds/nitro n3ds/tests/fps60_host.c n3ds/nitro/fps60.c -lm -o "$out/fps60_host"
"$out/fps60_host"
```

An additional local comparison used 1,320 synthetic battle states and ten
balls per state for each edition. It recorded the thresholds where the game
would draw random values, then compared the resulting odds to the notebook.
All comparisons matched. The fixture used simulated battle data. Verify the
live turn, HP, status and party selection on a console.

## Damage estimates

Enable BATTLE > Battle notebook and Damage estimates before an offline
single battle. At SELECT_ACTION the server reads the two active slots,
including live move order, PP and effective stats. The page uses move slots
1–4. Each value is an estimate per successful non-critical hit. Special
damage rules can suppress a range. Items, screens, most abilities and
conditional bonuses are outside the estimate. No AI simulation, event
dispatch or battle RNG is used for this page.

Test switching, rain and burn, immunities, status moves and a move with
zero PP. The page must be absent in doubles. The ARM regression in
n3ds/tests/damage_notes.c links the game's base damage and type chart
against simulated battlers.

## Settings performance

All built-in integer settings have permanent cache entries after boot.
Changing several settings and closing the menu performs one config.txt
replacement. Changing nothing performs none. During staging, reads see
the committed values. A failed batch leaves them unchanged. A .prev
copy covers the gap between FAT renames. A partial .next file is ignored
at startup. The old .tmp format is considered only if both copies are absent.

The in-memory config_batch test covers collisions, distinct caller fallbacks,
batch write counts, first boot, failed writes, failed renames and recovery.
Check the same settings after relaunch on an SD card, including toggling
both hunt history and overworld encounters in a single visit.

## Adaptive audio

AUDIO > Adaptive audio is off by default. With the CPU mixer or ORIGINAL
driver running, the queue target rises by two blocks after an underrun
or one when only a single block remains at a target of four or more.
The target can rise at most six blocks above the existing audio_mix_lead,
up to 22 blocks in all. Each 1,920 clean driver ticks drains one extra
block. The sample rate and the 170/171 frame pattern stay unchanged.

Record Mixer target and Audio underruns before and after walking the same
route and entering a battle. Compare with the setting off. The counter
covers the mixed output queue only. Check for audible gaps, response time,
and whether the target settles back down after streaming finishes.

## Field notes alongside the C-Gear

Enable **PLAY > Field notes (ZL)** and leave ZL / ZR buttons off. Press ZL
in the field. Touch any of the eleven icons on the lower LCD or use
Left/Right or L/R. The page picker fills the LCD at either Bottom size.
Tap Close or press ZL to return to the C-Gear. B backs out of the PC
selector first. A held stylus cannot select another page or activate
the C-Gear on close. Close and reopen to refresh the snapshot.
The game continues running while the notes are open.

| Page | Controls and contents |
| --- | --- |
| Party | Up/Down selects a party member. See level, HP and egg cycles. A opens Training. With Tap to Fly enabled, X opens the native Fly map when eligible. |
| Training | Compare current stats, IVs, EVs, remaining EV budget, nature and friendship. A opens Moves. |
| Moves | Check the ability, held item, moves and remaining PP. A returns to Party. Up/Down works on all three party pages. |
| Bag | Start with 18 supplies. A cycles through all five pockets. Up/Down pages by six stacks. Y skips five pages or returns to the start. |
| Encounters | Up/Down changes habitat. C marks caught species and S marks seen species. With a Pokédex, A filters to uncaught species. Y switches between names and detailed level, form and base odds. |
| Day care | Check deposited species, steps, egg readiness, friendship and egg cycles. |
| Trainer | See badges, cash, play time, remaining Repel steps, Pokédex progress and tile coordinates. |
| Today | Check the game clock, season, local species totals and the daily swarm once unlocked. |
| Travel log | Up/Down browses the last 12 area entries. A plots up to 96 recent tile positions around the gold player marker. Warps and large jumps clear the path. |
| PC boxes | From Party, press Left twice. Y/A moves to the previous/next unlocked box. Up/Down selects one of 30 slots. X switches between the list and details, including moves, nature, ability, held item and shininess. |
| Partner | From Party, press Left once. With Following Pokémon enabled, walk alone on foot. Up/Down selects a partner. A chooses a temporary walking partner. Press A on that partner again to restore the Settings choice. Stand still and press X on the walking partner to whistle for a reaction. |

Travel history lives in memory during this session. The path shows
visited tiles only. It does not reveal unexplored terrain or provide
fast travel. The PC viewer reads one tray at a time on demand.
The partner choice lives in RAM and clears if
the chosen slot changes identity, faints or becomes ineligible. It leaves
party order and the saved follower setting alone. Eggs hide stats and moves.
Unsupported nickname glyphs display as ?. English labels come from the
project's existing constant lists, with shortened names where needed.

### Tap to Fly

Enable **PLAY > Field notes (ZL)** and **Tap to Fly**. Leave ZL/ZR remapping
off. Stand still on foot outdoors after getting the Pokédex. Press ZL, then
X on Party. The footer names the highlighted Pokémon if it can fly, otherwise
the first conscious non-egg party member that knows Fly.

Pick a destination on the normal Town Map by touch or with the controls.
Only places the game marks as visited and flyable are available. Closing
the map returns to the field. The game checks the HM and party again on
return before starting the normal takeoff and landing event. The shortcut
shares the field restrictions of Mobile PC and can be used independently.

On hardware verify cancelling, tapping a visited town, using buttons, trying
an unvisited town and crossing into a different area with the notebook open.
The ARM fixtures exercise permissions, stale requests and the map result
with simulated data. They do not measure the physical transition.

### Mobile PC

Enable **PLAY > Mobile PC** as well as **Field notes (ZL)**. After getting the
Pokédex, stand still on foot in an ordinary outdoor area that allows flying
out. Open ZL, press Left twice for PC boxes, then press START. Use Up/Down
to choose Move Pokémon, Move items, Deposit or Withdraw. A opens the native
PC. B cancels. Opening storage uses the game's own last box. Browsing the
read-only page leaves that selection unchanged.

The PC works on the live party and storage. Save normally to keep changes.
A script, warp, link session, story partner or mission takes priority over
this shortcut. B, changing pages or closing the panel cancels the selection. The Battle Box and Dream
World modes stay outside the shortcut.

For hardware verification, try cancelling before launch, backing out from
each PC mode, moving a held item and returning the same Pokémon to its
original slot. Check that the field, party, C-Gear and follower recover.
Repeat after crossing Route 20 into Floccesy Ranch. Verify normal save and
reload separately. ARM tests cover the request, launch arguments and failure
paths with simulated game data.

### Encounters

Encounter odds use the loaded seasonal tables and the Lucky Encounter
row. Swarms, roaming encounters, abilities and Repels can change them.
F indicates a form number and Any indicates a random form. Local
progress counts each species once across the base habitats.

Retest doors, scripted scenes, wireless screens, remaps and touch on
hardware. The linked game build generates note_labels.h in its build
directory with scripts/n3ds_note_labels.py. The DS build is unchanged.

## Follower party refresh

On the existing field cadence, compare each whole party record with its
last observed bytes. Reuse unchanged slots, read changed slots on a copy
with the game's usual checks and recompute the first healthy lead. The
ARM test in n3ds/tests/follower_feed.c checks 1,000 unchanged refreshes,
a faint, an egg, healing, status, reordered same-species members and
removing the party. Compare periodic field update spikes on hardware
with a full party. The synthetic test counts getter calls only.

## Frame pacing diagnostics

L+R+START shows the FPS counter in both eyes. Adjacent reporting windows
share their boundary timestamp. Present intervals include waits even if
the frame pacing loop skipped a swap. GAP and >50 MS cover all host
presents including repetitions. FPS compares CPU picture hashes or GPU submission sequence numbers. A
repeated GPU sequence counts as held. A new submission can still contain
unchanged pixels, and switching compositor paths counts once.
Compare on the same route with the same slider position. A gap can also
include loading or system suspension.

## Renderer and interface checks

Stock and extended caches use a content index and track in-flight slots.
The stock path keeps write stamps and its lowest-slot eviction tie break.
A failed GPU fence keeps the prior image and eye metadata for a retry.
The CPU stereo pass retains the left eye's LCD routing and touch layout.
The optional LOOK setting Wide menu edges checks each side of the top
screen independently. It only extends a margin when all eight outer
columns match on every row. Capture, 3D and authored layouts take priority.

Hold Up or Down to scroll Settings, drag the right rail to jump through
a list, or use ZL and ZR for pages. Y restores the selected row to its
value when Settings opened. Close with B or START to apply.

Run these checks from the repository root with a C compiler.

```sh
cc -O2 n3ds/tests/menu_edges.c -o menu_edges && ./menu_edges
cc -O2 -In3ds/source n3ds/tests/present_interval.c -o present_interval && ./present_interval
cc -O2 -DPBW2_TEST_NO_TIMING n3ds/tests/present_sharp.c -o present_sharp && ./present_sharp
```

Hardware acceptance is open for both editions. Check cold and repeated
doorways, sound during area changes, movement and battle timing, both
eyes through LCD swaps, touch alignment with Bottom size set to 1:1, and
CLASSIC, DEEP and POP at the same slider position. Keep existing
performance defaults until the same route has been compared on device.

## Hardware comparison

Repeat the same walk, doorway, text box, battle menu and attack with one option changed.
Record the build, config, scene, slider position and route. Separate steady walking from loads.
Compare game ticks, GX swaps and displayed halfway pictures separately. Check missed VBlanks,
worker waits, GPU fallbacks, visual errors, audio underruns and input latency. A higher LCD
counter alone cannot show that the game is keeping up. Repeat on both editions.

## Field pacing and native size

Field and battle each use their own 60 fps setting. For either scene,
enable Widescreen 3D and GPU halfway frames, set GPU compositor to DRAW
and lower the 3D slider. The ordinary path accepts 24–45 ms updates.
After sustained slow updates, five consecutive 24–36 ms intervals can
restart it. This allows recovery when every sixth update takes 50 ms.
An isolated 50 ms update still skips its halfway picture.

While the ordinary path rests, the GPU can fill in a timely update
after six eligible 28–54 ms intervals. To add a picture on a late
update, at least two of the six intervals must exceed 36 ms. Both
cases require a camera match and at least 90% of vertices paired.
A single overrun above 54 ms and up to 60 ms skips its own picture
while locked. A stall, scene switch, reuse or rejected GPU plan clears
that timing history. If the shader cannot handle a slow frame, the
renderer draws only the real picture.

The display queue offers a halfway picture only with its matching
completed frame. Changing scenes or unloading a zone retires waiting
halfway pictures. The FPS60 shown count advances when the display
thread accepts a halfway picture in the requested mode. A rejected
flat picture during a switch to stereo does not count.

Run `python n3ds/tests/display_queue.py <game.elf>` with devkitARM and
Unicorn. It checks scene changes, late GPU completions, missing right
eyes, interrupted pairs and sequence wrap. On hardware, raise the
3D slider during a battle and lower it again when leaving the battle.
Watch for an old field picture or a flash at either change.

For a device check, leave field 60 fps off and turn battle 60 fps on.
Enter a wild battle, use an attack with a moving camera, exit and enter
another battle. Compare the FPS60 adaptive battle plans and declines
with the drawn and shown counts. A plan alone cannot confirm that the
LCD displayed the picture. Repeat with GPU halfway frames off, then
restore field 60 fps and walk from Route 20 to the ranch and back.

L+R+Y opens Settings. The first two LOOK rows are Native wide and Bottom size.
Native wide needs Widescreen 3D and defaults to OFF. FIELD maps a DS scene
pixel to one LCD pixel on the 400x240 mono field target and extends
full-viewport geometry clipping. Objects outside the game's own draw list
can still disappear at the edges. ALL also centres fixed game screens
at 1:1. For a 3D battle both modes keep the wide battle camera and fill
400x240, with matching HUD and window coordinates. The battle camera
does not submit the extra scenery available in the field. Applying the
field's 1:1 reduction a second time would leave a 320x192 image.
Fixed artwork and capture transitions can still have borders. Stereo and fallback pictures keep their available source pixels
and can have borders. Bottom size uses the existing bottom_fill key.
FULL fills 320x240. At 1:1 the touch area is 256x192 at (32,24), even
when LCD fit is enabled. Settings retain full-size touch controls.

Run n3ds/tests/notes_panel.c to check the hit boxes and gaps. Exercise
n3ds/tests/native_battle.py on each linked game ELF with Unicorn and
devkitARM. In a wild battle use Y for the encounter summary, Left/Right
for the notebook and B to resume. The HP and odds are turn-start
snapshots. Verify the whole battle viewport, the message window, both
eyes, attack effects and the return to the field on hardware.

Run n3ds/tests/native_wide.c and n3ds/tests/fps60_host.c for the layout
and halfway matrix checks. Check the field edges, dialogue, the Bag, battle
windows and touch accuracy on the device after changing either size.
