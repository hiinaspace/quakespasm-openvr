# Mission variants (hub portals)

The coop hub (`docs/coop.md`) has one portal per mission variant. Each variant is one row of `hub_table` in
`Quake/sv_hub.c` (name, label, difficulty line, `Hub_Mission`, the variant, the shell map, the cave recipe) and its
objective lives in `Quake/sv_mission.c`. Everything is engine code; the progs are stock. Finishing any of them counts
toward `terrain_hub_boss_after` (the Titan portal), and each returns everyone to the hub without a reconnect, the way
the Karst Survey does.

| Portal (`map` key) | Variant | Shell map | Cave | Objective |
|---|---|---|---|---|
| `karst_new` | Karst Survey | `drgbox` (`terrain_hub_cave`) | recipe 7, glacier | two glowing targets, then extraction (unchanged) |
| `vaults_new` | Vault Run | `drgbox` | recipe 6, vaults | key loop with a return ambush, then extraction |
| `holdout_new` | Drill Holdout | `drgbig` | recipe 7 at the larger size | start the drill, hold the area, then extraction |
| `worm_new` | Worm Hunt | `drgbig` | the plain sphere-carved cave | kill the worm or outlast its attacks, then back to the drop point |

The hub map (`tests/maps/workhub.map`) has the three new portals on the west wall (Vault Run), the east wall (Drill
Holdout) and in the south-east corner (Worm Hunt); the three earlier portals did not move. Rebuild it as
`docs/coop.md` says. **Every player needs `drgbig.bsp`** in `id1/maps` as well as `drgbox.bsp` and `workhub.bsp`:
build it from `tests/maps/drgbig.map` the same way (`qbsp -wadpath <wad dir> tests/maps/drgbig.map`).

## Vault Run (key loop)

Recipe 6 with the Karst Survey's two targets. The research's key loop (`reports/quarry-mission-structure`, template
`keyloop`) falls back to an interaction lock in a diggable world, since rock cannot be a door: here the lock is on
the second guardian.

- **O1:** the glowing ogre. When it dies it drops the vault key (the gold key model) where it fell.
- **The key:** any player who walks over it carries it. If the carrier dies or leaves, it falls where they were.
- **The return ambush:** taking the key arms it. Once the carrier is `mission_key_return` (900) units from where the
  key was taken, or 45 s have passed, the director gets two bursts: `keyreturn` ahead of the party (toward the
  warded guardian) of `mission_key_wave` (2) threat targets, and `keychase` behind it of 0.8 times that.
- **O2:** the glowing death knight is warded: it stands frozen (its think never runs, so its own start has not run
  and it takes no damage) with blue sparks around it. When the key carrier comes within `mission_ward_range` (220)
  units with a clear line, the ward breaks and the progs' own start runs, so it fights like any other.
- Then extraction as in the survey.

## Drill Holdout

Recipe 7 in `drgbig`, a 10 x 10 x 5 chunk region (drgbox is 7 x 7 x 4). A glacier region wider than 7 chunks gets
four galleries instead of three, and galleries 1.35 times wider and 1.25 times taller (`Params` and `Layout` in
`terrain_glacier.c`); drgbox's caves are unchanged (same hashes).

- **The drill** (the Titan's relay model, `progs/titan/relay.mdl`) stands where the death knight target would; that
  monster is removed, and the ogre target is an ordinary monster. The director's objective field leads to the drill
  (both mission targets point at it), so `director_goto target0` goes there.
- **Start:** a living player within 96 units of the drill.
- **The hold:** `mission_hold_time` (90) seconds in `mission_hold_stages` (3) stages. Each stage starts with a burst
  of (0.8 + 0.5 x (stage - 1)) x `mission_hold_waves` threat targets from behind the party, which around the drill
  means any unseen spot on the director's ring; every `mission_hold_topup` (15) seconds within a stage another 0.5.
  The timer runs only while a living player is within `mission_hold_radius` (700) units ("DRILL STALLED" otherwise).
  Every player sees a centerprint countdown with the stage.
- **Ice traps:** when the drill starts, up to `mission_ice_traps` (5) icicles grow from the ceiling within about
  160 to 420 units of it (fill ops, so every client gets them; a spot needs room under the tip). Any shot near one
  (a bullet, a nail or a blast within 60 units of its axis) cuts its neck, and it falls as the falling ice does
  (`sv_terrain_ice.c`): a rigid body that crushes monsters under it and freezes back into the cave. The countdown
  says so while any hang. A remote client sees the icicle vanish and reappear where it lands; the falling body
  itself is drawn only on a listen server (as all falling ice).
- **Pacing** (`terrain_holdout_pacing`, default 1; 0 is the old behavior above): the director owns the whole defense. The
  independent swarm, the build phase's groups and the mission's own top-ups stand down for the hold and for
  `terrain_holdout_recover` (12) seconds after it. Waves are scheduled by drill seconds (a stall or pause moves
  nothing): a stage's wave `terrain_holdout_settle` (4) s after the stage change, then a 0.8-target top-up every
  `mission_hold_topup` s unless it would land within the settle time of the stage's end. Stage 1 comes from the west,
  stage 2 from the east, stage 3 from both (south and north when the cave offers those lanes; a lane needs 6 walkable
  cells at spawn distances, at most `terrain_holdout_path_max` (1400) path units away). Each wave is announced
  `terrain_holdout_warn` (4) s ahead by a centerprint, the warning sound and a line in the countdown. A stalled
  countdown now says so at once and every 4 s. The return and the chase start after the recovery window. The telemetry
  file has `hold_sched` (every decision with its reason), `hold_lanes`, `hold_warn`, and arrivals carry `hold_d`.
  `tests/holdout_pacing.sh "8 80 1" "0 1"` compares the two modes.
- When the timer ends, the beacon opens (the survey's extraction, with the director's return-leg bursts).

## Worm Hunt

The plain cave (recipe 0, the sphere-carved worm cave) in `drgbig`, with the worm on (`terrain_worm`). The director
does not run here (it is armed only for Karst recipes), so the threats are the worm and `drgbox.map`'s own monsters
moved onto the cave floor.

- **The objective:** kill the worm (its head, or all but three segments), or outlast `mission_worm_bursts` (8) of
  its attacks (a burst out of the rock). If no worm appears within 15 s, a 150 s timer stands in.
- **Extraction:** the drop point, a beacon at the player start.
- In coop each hunt goes after the next living player in turn (it used to be the first player only), and its touch
  hurts any player, not only the hunted one.

## Telemetry

The server's `map_start` event has `mission` (the variant name). `sv_mission.c` writes a `mission` event
(`variant`, `phase`, `detail`) to `/server/events` at each step, and the same as a `mission` record in the director's
jsonl file when the director runs. `tools/session/report.py` shows them as "Mission phases" and in the director's
beats. Phases: `start`; vaults `key_dropped`, `key_taken`, `return_ambush`, `ward_broken`; holdout `hold_started`,
`hold_stage`, `hold_stalled`, `hold_resumed`, `ice_traps`, `ice_trap_dropped`, `hold_done`; worm `worm_seen`, `worm_burst`, `worm_missing`, `worm_done`,
`extracted`. The director's own bursts carry the reasons `keyreturn`, `keychase`, `hold1`..`hold3`, `holdtop`.

## Console (server)

`mission_status`, `mission_next <survey|vaults|holdout|worm|none>` (the next map loaded is that variant, without
touching cvars; for tests), `mission_key` (the first player takes the key), `mission_goto <key|ward|drill|beacon>`,
`holdout_finish` (the drill is through now), `mission_trap [n]` (a shot at ice trap n), `worm_kill` (the worm's head to 0 health). `karst_finish` also ends a
worm hunt.

## Tests

- `tests/coop_variants_loopback.sh [port] [variant ...]`: hub, then each variant through its portal with two headless
  clients, its objective run through its own mechanics, the return to the hub and the mission count; after two the
  Titan portal opens.
- `DIRECTOR_MISSION=vaults|holdout tests/director_mission.sh SEEDS`: the director gate on a variant.
- `tools/session/topdown.py CAVE.glb OUT.png [name:x,y,z ...]`: a top-down and side view of a cave mesh.

## Measured (sayu, 2026-12-12)

- Generation on the server: Vault Run 170-210 ms (drgbox, recipe 6), Drill Holdout 620-1370 ms (drgbig, recipe 7;
  seed 20 is the slow one), Worm Hunt 515-550 ms (drgbig, plain). A dedicated server process from start to the
  map loaded took 0.1-0.6 s longer than the bare hub for the survey and the vault run, 0.6-2.1 s for the holdout,
  about 0.5 s for the worm hunt. From `hub_portal` to both loopback clients showing the server's hash: 1.8 s
  (vaults), 2.3-4.1 s (holdout), 2.0 s (worm; one run read 8.1 s because the worm's digs kept moving the hash the
  test compares, while the clients had the cave within a probe).
- `tests/coop_variants_loopback.sh` passes for all three; Karst Survey hashes for fixed seeds are unchanged.
- `DIRECTOR_MISSION=vaults tests/director_mission.sh 1 20 42` passes the director gate on all three seeds.
- `DIRECTOR_MISSION=holdout` completes the mission on seeds 1, 20 and 42, but the gate fails by design on its
  survey-shaped checks (no `wave1` after objective 1, no `return` after objective 2: the holdout has neither), and
  seed 1's arrival rate was 57-60% against a 60% floor (13-15 reclaims in the bigger cave).

## Known gaps

- The director does not run in the worm hunt (its threat is the worm and the map's own monsters).
- The variant state is not saved. Loading a save made during a variant (the coop autosaves are loaded only by hand)
  gives a plain Karst survey, and a Vault Run's warded guardian stays frozen in it.
- Vault Run: when the two guardians stand close together the key breaks the ward the moment it is taken.
- Ice traps: a remote client sees a falling icicle vanish and reappear where it lands (as all falling ice).
