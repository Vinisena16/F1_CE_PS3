# F1 CE 0.6.1 Community Test 1

Windows preview for Discord testing before proposing the gameplay changes upstream. Based on official tag `0.6.1` (`149fee4`), with the official 0.6 SPU/geometry work and 0.6.1 fixes retained. This is an unofficial fork build.

## Install and choose options

Extract into a separate folder and select your own EUR BCES00005 disc version 01.00 `PS3_GAME` folder. No game files or saves are included. Keep a backup of your existing `ps3_data` before testing Career. Both Windows launchers are included; they use the same game executable and options file. The main `f1ce_launcher.exe` is the modern launcher; `f1ce_launcher_classic.exe` is the classic Windows interface.

Optional gameplay features keep the official opt-in defaults. Existing launcher settings may enable them. For testing the community changes, select these individually:

| Launcher option | Suggested test value |
| --- | --- |
| AI pace | Balanced |
| AI wet pace | Realistic (0.20) |
| AI pit strategies | On |
| Tyre wear | Mild (1.5x), especially for 50% scaled races |
| Soft tyre grip | On (balanced Soft pace) |
| Tyre compound rule | 2006 Realistic |
| Mechanical failures | Realistic |
| Penalty system | Drive-through |
| On-track MFD | Integrated MFD |
| Dynamic weather | Realistic, with variable weather selected in-game |

High mechanical failures remains an intentionally aggressive test option. Use Realistic to test the team targets below.

## Community changes

- Realistic mechanical failures use one scheduled draw per car per GP for both AI and player, with 2006 team differences. A selected failure becomes eligible after two lap distances; repairs do not grant a new draw.
- Enabled Soft grip bonus reduced from 4.2% to 2.1%. With the native compound difference included, fresh Soft peak grip is about 4.4% above Hard. This is a grip comparison, not a promised lap-time delta. AI fresh-Soft target corner speed bonus is now 0.8%.
- Mild tyre wear is gentler in shorter scaled races. At 50%, its additional dry Hard wear multiplier is 1.125x over native scaled wear; grip drop starts later and is less severe. Soft still wears faster. Full stint lengths remain track/setup dependent.
- 2006 Realistic gives AI Soft tyres in dry practice/qualifying and multi-stop races, and Hard for zero/one-stop races. It does not require the player to use both compounds. The separate 2007+ option enforces the dry two-compound rule, waived for wet conditions.
- Hungary Balanced pace reduced slightly in the dry and more in intermediate conditions. Spain Balanced uses the original speed tables and simulated times. An experimental Sepang final-corner passing-line adjustment is included; its traffic-specific benefit still needs feedback.
- Integrated controller MFD has five rows: next-stop tyres, brake bias, TC, ABS and Fuel. Up/Down selects; Left/Right adjusts. Fuel AUTO preserves the next planned stop's target when available; manual 5% steps choose total tank level after the stop, with no draining below current fuel. The normal interactive refuelling minigame is unchanged. Quick tyre-only D-pad and keyboard-only modes remain selectable.
- Dynamic weather options increase the chance of changing conditions and adapt forecast phases to shorter races; fixed weather selections remain unchanged.
- Confirmed engine DNFs are excluded from the current race-seat review and saved performance-assessment history. Actual standings, championship points and points-based targets still use the real result; this does not compensate lost championship points. Season-long Career effects are still being validated.
- Unserved drive-throughs now produce native DSQ when the race result is finalized, including penalties in the last three laps. The previous warnings and five-second give-back logic are retained. A completed pit-lane pass remains valid, including an exit on the finish tick. Existing mechanical/impact DNF results are preserved.

### Realistic completion targets

These are calibration targets, not guarantees for an individual race or season. The model reserves 2% for independent non-mechanical retirements; incidents and driving can change observed results.

| Team | Finish target |
| --- | ---: |
| Renault | 96% |
| Ferrari | 95% |
| McLaren | 90% |
| Toyota | 90% |
| Honda | 87% |
| BMW Sauber | 84% |
| Toro Rosso | 80% |
| Super Aguri | 77% |
| Red Bull | 75% |
| Williams | 73% |
| Midland / Spyker | 70% |

## Official baseline retained

The official 0.6 SPU/geometry and renderer code is included. The 0.6.1 job-buffer fixes for LOD0/full-grid and replay-exit freezes, motion-blur-off shadow correction, menu flashing fix and idle intro/start-screen fix are retained. The updated season-pack schema and Quick Race grid handling from 0.6.1 are also included.

## Validation and remaining tests

Source-level comparison preserves the official performance/hotfix modules. Recompiled native-routine tests cover late-DT DSQ, served penalties, DNF controls, Career review/history, fuel setter limits, scaled wear and Hungary wet scaling. The reliability model has also been sampled at one million starts per team. An accelerated Bahrain run previously confirmed native DSQ for an unserved late DT, with a normal finish control. Integration smoke results for this release are recorded in the release notes.

Still needed: natural full-race stints, wet battles in Sepang, complete-season reliability and Career feedback, and player confirmation of MFD/fuel operation through actual pit stops. The Bahrain formation-lap wall report was not reproduced and has no specific fix here. Multiplayer is experimental and has not been validated in a LAN session for this preview. No Linux binary is published in this test release.

## Report a test

Keep logging enabled and attach `f1ce_recomp.log`. Include the build version, circuit, team/car, mode, difficulty, distance, scaled/real fuel setting, weather/tyres and enabled launcher options. For Career engine DNFs, report whether the retirement occurred before or after saving/returning to the menu. For penalties, say when the DT was issued, whether you passed completely through the pit lane, and what result appeared.
