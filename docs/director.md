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

Scripted beats, each a burst of groups bought from the threat target:
- swarm every `terrain_director_swarm` seconds (180), warned about 6 s before by a centerprint and a sound;
- wave from behind when the first survey target dies (wave1);
- return leg when the second dies: repopulation ahead (return) and a higher behind share (chase).

No spawns in the first `terrain_director_quiet` seconds (20).

## Types

| name | class | habitat | cost | group | tier | weight | max live |
|---|---|---|---|---|---|---|---|
| dog | monster_dog | walk | 6 | 3-5 | 0 | 30 | 12 |
| knight | monster_knight | walk | 10 | 2-3 | 0 | 26 | 8 |
| fiend | monster_demon1 | crawl | 8 | 2-4 | 0 | 18 | 8 |
| hellknight | monster_hell_knight | walk | 70 | 1 | 1 | 8 | 3 |
| saucer | monster_wizard (adopt 0) | fly | 30 | 1-2 | 1 | 10 | 4 |
| robot2 | monster_enforcer (adopt 4) | walk | 40 | 1-2 | 1 | 8 | 4 |
| robot0 | monster_enforcer (adopt 2) | walk | 75 | 1 | 2 | 5 | 3 |
| robot1 | monster_enforcer (adopt 3) | wide | 110 | 1 | 2 | 3 | 2 |
| yeti | monster_shambler (adopt 1) | wide | 145 | 1 | 2 | 2 | 1 |

Tier 0 is available at once, tier 1 after 75 s of mission and tier 2 after 150 s (halved for swarms and waves).
The shotgun grunt (`monster_army`) is not in the table; see the roster section.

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
| terrain_director_tokens | 0 | attack tokens (see below) |
| terrain_director_rate | 3 | spawns per second at most |
| terrain_director_quiet | 20 | seconds with no spawns after load |
| terrain_director_near | 450 | no spawn closer than this straight distance to a player |
| terrain_roster_grunts | 0 | 1 restores monster_army in generated caves |
| terrain_start_clear | 1400 | path units around the start with no roster monster (0 = off) |

## Console commands

`director_status`, `director_swarm` (force a swarm now), and for tests: `director_test` (tops health up),
`director_goto <start|target0|target1|beacon>`, `director_kill <n|target0|target1>`, `director_roster`.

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
player_death, footer (duration, cycles, per-type counts, phase_secs, reclaim totals, frame_ms_mean and _max).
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

## Known gaps

Robots, yeti and some saucers often fail to arrive (stuck at spawn); see the measured numbers in the commit
notes. A bolt-on test teleports the player, which leaves some monsters behind and shows as stuck_visible.
