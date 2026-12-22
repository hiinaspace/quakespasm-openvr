# Director v1 (Quake/sv_director.c)

The director keeps a generated Karst mission supplied with monsters that arrive on a schedule instead of
sitting in rooms. It runs on the server only. It is engine code: no QuakeC is changed.

## What it does

Three fields live on the 32-unit walking grid (the same grid the walking monsters use): path distance from the
nearest player (near flood, refreshed every second, one per body class), an objective distance field (the next
undefeated survey target, then the extraction beacon), and an exposure test (three rays from each player's eye
to the candidate's body).

A spawn spot is a grid cell on the walking path ring `[terrain_director_min, terrain_director_max]` from the
nearest player, reachable, not exposed to any player, not within `terrain_director_near` straight units of one,
and not within 600 straight units of the start. "Ahead" is the side with a smaller objective distance than the
players, "behind" the larger; `terrain_director_behind` is the share placed behind (0.35, raised on the return
leg).

Elves are never spawned: the soldier, ogre and plain enforcer models are swapped for elf models by the festive
code. Robots (the enforcer classes adopted by `sv_enemies.c`) are fine.

## Pacing

BUILD, PEAK and RELAX. Pressure is decayed player damage plus the threat of awake monsters within about 1500
units. When pressure is under the target the director builds up to PEAK (`terrain_director_peak` seconds of
adding groups), then RELAX (`terrain_director_relax` seconds of nothing new) and starts over. The target is
`terrain_director_budget` x skill factor (0.7 + 0.3 x skill) x (55 + 28 x (players - 1)).

An awake monster's threat is its type's cost from the table below, for roster monsters as well as the director's
own (an adopted robot, saucer or yeti by its type, the rest by classname). Monsters the director never spawns
have their own prices: ogre 30, grunt 8, enforcer 12, plain scrag 12, zombie 8; anything unknown 20. Before the
pacing round every awake roster monster counted a flat 20, so three of them filled a solo target and the director
hardly spawned (S's first plays: over target at 51 of 54 phase changes, 25 spawns in 5 runs).

Scripted beats, each a burst of groups bought from the threat target:
- swarm every `terrain_director_swarm` seconds (180), warned about 6 s before by a centerprint and a sound;
- wave from behind when the first survey target dies (wave1);
- return leg when the second dies: repopulation ahead (return) and a higher behind share (chase).

No spawns in the first `terrain_director_quiet` seconds (20).

## Difficulty

`terrain_director_difficulty` is `normal` (the default) or `hard` (also `0` and `1`); set it on the server
console, for example `terrain_director_difficulty hard`. The hub's Karst portal label shows the level in force.
Hard is the pacing round's numbers above, which S called a good hard mode after 13 missions. Normal keeps the
same shape and is more restful (`difficulties[]` in `sv_director.c`):

| | normal | hard |
|---|---|---|
| threat target | x0.65 | x1 |
| RELAX | x1.8 (45 s), counted from the end of the fight (it waits up to 30 s) | x1 (25 s), counted from the end of the peak |
| quiet start | x1.75 (35 s) | x1 (20 s) |
| swarm clock | x1.67 (300 s), and waits while another beat or fight is on | x1 (180 s) |
| beats (swarm, wave, return, chase) | x0.75 on top of the lower target | x1 |

Why these: a solo hard target is 55 threat and normal's is 36, so bursts come out at half or less (a solo swarm 2
groups instead of 5). The first normal (x0.7, RELAX 40 s) was still "quite aggressive" to S on 2026-12-21: in the
five logged runs a new build came about every 54 s whether or not the last one was dead, and one run had the
return leg, its burst and a swarm in the same second. Spawn rules, types and tiers do not change. The director's header line records the
level (`"difficulty"`), and `director_status` prints it.

## Types

| name | class | habitat | cost | group | tier | weight | max live |
|---|---|---|---|---|---|---|---|
| dog | monster_dog | walk | 6 | 3-4 | 0 | 16 | 12 |
| knight | monster_knight | walk | 10 | 2-3 | 0 | 18 | 8 |
| fiend | monster_demon1 | crawl | 14 | 2-3 | 0 | 2 | 4 |
| hellknight | monster_hell_knight | walk | 70 | 1 | 1 | 10 | 3 |
| saucer | monster_wizard (adopt 0) | fly | 30 | 1-2 | 1 | 12 | 4 |
| robot2 | monster_enforcer (adopt 4) | walk | 40 | 1-2 | 1 | 16 | 4 |
| robot0 | monster_enforcer (adopt 2) | walk | 75 | 1 | 2 | 6 | 3 |
| robot1 | monster_enforcer (adopt 3) | wide | 110 | 1 | 2 | 3 | 2 |
| yeti | monster_shambler (adopt 1) | wide | 145 | 1 | 2 | 2 | 1 |

Tier 0 is available at once, tier 1 after 75 s of mission and tier 2 after 150 s (halved for swarms and waves).
The shotgun grunt (`monster_army`) is not in the table; see the roster section.

The pacing round (2026-12-11) moved the weights away from dogs, knights and fiends (30, 26, 18 before) toward the
ranged middle tier (hell knight, saucer, hover-disc elf), raised the fiend's cost from 8 to 14 and cut its group
to 2-3 and its live cap to 4. The aim is a mission whose fiends, roster and director together, are near 10% of
its monsters (the stock maps' median is 1%, their 95th percentile 11%; `reports/quake-encounter-economy`).

## Players on a platform nothing walks to

The generated start platform is often reached only by jetpack, so the walking region around the players is
smaller than the spawn ring and no walking spawn spot exists. The director detects that (the near field's
farthest cell is under `terrain_director_min`) and, until the players are somewhere with a walking region, spawns
only flyers (saucers), through the air at a straight ring distance. Without this, a party that stays at the
start was never attacked (found by the hub loopback test). `director_status` prints how many candidate cells were
refused for each reason, and the farthest cell of each field.

## Monster handling

Spawned monsters are awake with a player as enemy (the progs' `FoundTarget`). Host monsters are preloaded at
map load (spawned then freed) so no late precache happens. A monster that is stuck (the walk code's own 3 s
no-progress test) or far, and that no player can see, is reclaimed silently after `terrain_director_reclaim`
seconds. Reclaim is not a kill: it decrements `total_monsters` and counts nothing. Objectives, bosses, the worm
and anything with a targetname are never reclaimed. Corpses unseen for 40 s are freed. `sv_enemies.c` now prunes
dead yeti and robot entries after 20 s (its table holds 32).

Arrival means the monster came within 350 units of a player (a straight measure; it does not need to hit).

## Cvars

| cvar | default | meaning |
|---|---|---|
| terrain_director | 1 | master switch |
| terrain_director_min / _max | 700 / 2200 | spawn path ring |
| terrain_director_behind | 0.35 | share placed behind the players |
| terrain_director_relax | 25 | seconds of RELAX |
| terrain_director_peak | 6 | seconds of PEAK |
| terrain_director_swarm | 180 | seconds between swarms (0 = off) |
| terrain_director_reclaim | 8 | seconds stuck or lost before silent reclaim |
| terrain_director_max_live | 24 | live director monsters cap |
| terrain_director_budget | 1 | threat target multiplier |
| terrain_director_difficulty | normal | `normal` or `hard` pacing (see Difficulty) |
| terrain_director_tokens | 0 | attack tokens (see below) |
| terrain_director_rate | 3 | spawns per second at most |
| terrain_director_quiet | 20 | seconds with no spawns after load |
| terrain_director_near | 450 | no spawn closer than this straight distance to a player |
| terrain_roster_grunts | 0 | 1 restores monster_army in generated caves |
| terrain_karst_roster | 14 | monsters the full Karst recipes place, targets included (2 to 41) |
| terrain_karst_fiends | 4 | crawling fiends among them |
| terrain_drop_chance | 0.5 | share of kills that leave a backpack (0 is off) |
| terrain_drop_ratio | 0.5 | ammo damage a kill gives back per point of the monster's health, on average |
| terrain_monster_steps | 1 | movement sounds of awake moving monsters (0 is off) |
| terrain_monster_steps_volume | 1 | multiplier on the table's volumes |
| terrain_monster_steps_interval | 0.9 | seconds between one monster's sounds |
| terrain_monster_steps_max | 4 | movement sounds a director tick (0.2 s) at most |
| terrain_director_cues | 1 | a sight sound where a burst's group spawns (0 is off) |
| terrain_director_cue_volume | 1 | its volume |
| terrain_director_warn_volume | 0.5 | the swarm warning's volume (1 was the old level) |
| terrain_start_clear | 1400 | path units around the start with no roster monster (0 = off) |

## Console commands

`director_status`, `director_swarm` (force a swarm now), and for tests: `director_test` (tops health up),
`director_goto <start|target0|target1|beacon>`, `director_kill <n|target0|target1>`, `director_roster`.

## Roster handover (pacing round)

The full Karst recipes (5 to 7) place `terrain_karst_roster` monsters (14; it was a fixed 41), the two survey
targets included, and the director brings the rest of a mission's monsters through its pacing.
`terrain_karst_fiends` (4, was 12) of the ordinary ones are crawling fiends. The ordinary draw is knight, ogre,
ogre, dog, knight and the old grunt slot (a knight unless `terrain_roster_grunts 1`), so a 14 roster is the ogre
and hell knight targets, 4 fiends and about 4 knights, 2.7 ogres and 1.3 dogs. The menu's "Crawling fiends" row
and `tests/play-karst.sh` (`KARST_FIENDS`) default to 4 as well. `terrain_karst_roster 41 +terrain_karst_fiends
12` gives the old roster.

## Supply and kill drops (pacing round)

Recipes 5 to 7 place 4 more `item_spikes` (supply room, upper and lower galleries, junction), 1 more
`item_rockets` (lower gallery) and 3 more `item_health` (supply room, upper gallery, approach). They are optional
rows: a spot that does not fit is skipped instead of failing the map.

A monster that dies (director or roster) leaves a backpack with chance `terrain_drop_chance` (0.5). It is built
the way the progs' `DropBackpack` does it (`progs/backpack.mdl`, `BackpackTouch`, `SUB_Remove` after 120 s,
tossed up), with one kind of ammunition: one the killer's weapons use (shells always; nails with a nailgun,
rockets with a launcher, cells with the Thunderbolt), the emptier the likelier. The amount averages
`terrain_drop_ratio` (0.5) x the monster's health in damage (a shell 24, a nail 9, a rocket 100, a cell 30) over
the kills that drop, kept within 3-20 shells, 6-40 nails, 1-5 rockets or 3-15 cells. The grunt and the ogre are
left out: the progs' own death functions drop their shells and rockets. The backpack's classname is
`item_backpack`, which is not an ammo classname, so coop's 30 s ammo respawn (`SV_IsCoopAmmoRespawnCandidate`,
`world.c`) never refills it. The director's file records each as a `drop` (class, health, ammo, n) and the footer
totals them; the session telemetry's pickups give them source `drop`.

## Sounds (pacing round)

Movement sounds: every director tick (0.2 s) the awake monsters that moved 24 units or more since their last
sound and are within 1200 units of a living player, nearest first and at most `terrain_monster_steps_max` (4) a
tick, play a step; every third is the class's idle instead. Each monster waits `terrain_monster_steps_interval`
(0.9 s, jittered 0.75-1.25x) between sounds. Roster monsters and crawlers are included. They go out through
`SV_StartSound` (channel auto, attenuation 1, normal), so a client plays them through Steam Audio like any
other sound. No terrain occlusion. Placeholder id1 samples, volume before `terrain_monster_steps_volume`:

| monster | step | idle (every third) | burst cue |
|---|---|---|---|
| fiend | demon/dland2.wav 0.35 | demon/idle1.wav 0.5 | demon/sight2.wav |
| dog | player/land.wav 0.25 | dog/idle.wav 0.45 | dog/dsight.wav |
| knight | player/land.wav 0.3 | knight/idle.wav 0.4 | knight/ksight.wav |
| hell knight | player/land2.wav 0.35 | hknight/idle.wav 0.45 | hknight/sight1.wav |
| ogre (roster) | player/land2.wav 0.35 | ogre/ogdrag.wav 0.45 | ogre/ogwake.wav |
| saucer | none | wizard/widle1.wav 0.4 | wizard/wsight.wav |
| robot0 / robot1 | player/land2.wav 0.35 / 0.45 | enforcer/idle1.wav 0.4 (a beep on the robots) | enforcer/sight1.wav |
| robot2 (hover disc) | none | enforcer/idle1.wav 0.4 | enforcer/sight1.wav |
| yeti | player/land2.wav 0.5 | shambler/sidle.wav 0.5 | shambler/ssight.wav |
| anything else | player/land.wav 0.3 | none | none |

Cues: the first monster of each group a burst spawns (swarm, wave1, return, chase) plays its class's sight sound
at full `terrain_director_cue_volume`, attenuation 1, where it spawned. Groups the BUILD phase adds have no cue
(the progs' own sight sound plays when they are woken). The swarm warning still plays at every player with
attenuation 0, now at `terrain_director_warn_volume` (0.5; it was full volume).

The footer counts `sounds` (steps, idles, cues, warnings); the session telemetry's `/server/perf` has `svc_sound`
(sound messages written to all clients that second) and `snd` (the director's by kind), and `/client/perf` has
`svc_sound` (sound messages the client parsed, also with `-nosound`).

## Roster changes (separate commit)

`monster_army` no longer appears in the generated roster, in any Karst recipe or the plain `drg*` caves
(replaced by dog or knight). The start clearing keeps roster monsters out of a path distance, a 960 straight
distance and sight of the start room. Marked survey targets may fall back, since they must always be placed.
Why players were surrounded before: the vault and glacier recipes only excluded sites by 640 straight units from
the start, and crawling fiends wake by `terrain_crawler_sense` (900 straight units, seen or not), so a fiend
behind a wall woke at once and walked in. Path distance and sight were never checked, and recipe 5 had no
exclusion at all.

## Telemetry

`<gamedir>/flight/director-<seed>-<stamp>.jsonl`, one JSON object per line, `t` is mission seconds.
Types: header (cvars, type table), phase, spawn (id, kind, path, side, exposed, reason, group, pos, live), burst,
objective, swarm_warn, swarm, return_leg, arrive, death, reclaim (why, alive, exposed), stuck_visible, dmg,
player_death, drop, footer (duration, cycles, per-type counts, phase_secs, reclaim totals, sounds, drops,
frame_ms_mean and _max).
`tools/director/pacing_report.py TESTDIR...` (with `uv run --with mcap`) prints one JSON line per seed of a
`tests/director_mission.sh` scratch folder: phases, spawns, roster, fiend share, damage, pickups by source, kill
drops and sound messages per second.
Summarise with `python3 -I tools/director/summary.py FILE...`.

## Attack tokens

`terrain_director_tokens 1` limits how many awake director monsters may attack at once by pushing the
QuakeC `attack_finished` field of the extras forward (the progs' `CheckAttack` honours it). It is a hook that
needs no QuakeC change, but it is lightly tested; default off.

## Tests

- `tests/director_mission.sh [seeds]`: dedicated server plus one headless client walking the mission, then
  `tests/director_check.py` checks the gate (cycles, swarm warning lead, waves, ring, exposure, arrival, stuck,
  cap, completion).
- `tests/karst_roster.sh [seeds]`: lists every roster monster's class and path distance from the start at load.
  `ROSTER_ARGS="+terrain_roster_grunts 1 +terrain_start_clear 0"` gives the old numbers.

## Pacing round results (2026-12-11, sayu)

`tests/director_mission.sh 1 20 53`, run twice each on `utw-instrument` 6b1547fb (before; seed 53 once) and on
`utw-pacing` (after). Numbers from `tools/director/pacing_report.py`. The test player has 1000 health and only
"kills" director monsters (`director_kill`), so roster monsters that reach it keep attacking: damage taken and
the pressure are inflated, and the threat stays over the target at nearly every phase change in both versions
(after: threat alone over target at 48 of 55 changes in the first run). The handover's effect on how much the
director spawns therefore does not show here; it needs a run where the roster gets killed (a playtest).

| | before | after |
|---|---|---|
| roster | 41 (12 fiends) | 14 (4 fiends) |
| director spawns per mission | 34, 42, 33; 53, 43 | 28, 43, 36; 41, 36, 42 |
| arrival | 68, 95, 79%; 66, 98% | 43, 79, 89%; 71, 92, 88% |
| fiends in the mission (roster + director) | 19 to 23% | 7 to 11% |
| phase seconds build/peak/relax (seed 1) | 56/49/140 | 54/50/145 |
| gate | PASS 1, 20 (twice); 53 FAIL (ended at 100 s) | first run FAIL 1 (arrival 43%), FAIL 20 (2 knights stuck in sight), PASS 53; second run PASS all |
| kill drops (engine) | none | 14 to 24 a mission, 1500 to 2900 damage of ammunition |
| director sounds a second (steps + idles) | none | 2.2 to 3.3; cues 11 to 16 a mission |
| svc_sound a second, server sent / client parsed | not counted | 3.5 to 6.9 / the same within 0.02 |

Economy (ammunition damage over monster health, the corpus measure: shell 24, nail 9, rocket 100): placed ammo
4720 -> 6120. Over the roster alone the old layout was 1.28 to 1.62 (1.72 to 1.83 with ogre drops); over a whole
mission (roster plus the director's spawns, 5300 to 6600 health) 0.72 to 0.89 (0.84 to 1.06 with ogre drops).
After, a whole mission (4150 to 5630 health) is 1.09 to 1.47 placed, and 1.72, 1.77 and 2.07 (mean 1.85) when
every monster is killed and drops at the expected rate (`terrain_drop_ratio` 0.5, chance 0.5, the bounds above;
ogres 2 rockets). Longer missions drift down toward the drops' own rate, about 0.6 to 0.75.

## Known gaps

Robots, yeti and some saucers often fail to arrive (stuck at spawn); see the measured numbers in the commit
notes. A bolt-on test teleports the player, which leaves some monsters behind and shows as stuck_visible.
