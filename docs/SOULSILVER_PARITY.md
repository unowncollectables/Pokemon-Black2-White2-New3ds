# SoulSilver parity for Black 2 and White 2

The reference is [HeartGold and SoulSilver for New 3DS](https://github.com/unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds).
Both Gen 5 builds use the same changes. Keep the original game clocks, DS save format and DS build.
New gameplay and experimental paths start off in L+R+Y. Preserve existing config values.
Source and tests only on this branch. No installer, dumps, user data or version edits.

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
6. Connect Mobile PC and Tap to Fly to the game's existing eligibility checks and transitions.
   No automatic saves, resets or relaunches.
7. Verify Mystery Gift, GTS, local trades and battles separately with Gen 5 protocols.
   Test local exchanges on two New 3DS systems before claiming support.
8. Only after all game-specific work is verified, extract proven common pieces with
   Platinum and SoulSilver. Keep game data, timing, rules and save ownership per game.

## Hardware comparison

Repeat the same walk, doorway, text box, battle menu and attack with one option changed.
Record the build, config, scene, slider position and route. Separate steady walking from loads.
Compare game ticks, GX swaps and displayed halfway pictures separately. Check missed VBlanks,
worker waits, GPU fallbacks, visual errors, audio underruns and input latency. A higher LCD
counter alone cannot show that the game is keeping up. Repeat on both editions.
