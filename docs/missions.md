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
  Once it breaks the ward it is spent: nobody carries it, it never drops again and cannot be taken again.
- **The return ambush:** taking the key arms it. Once the carrier is `mission_key_return` (900) units from where the
  key was taken, or 45 s have passed, the director gets two bursts: `keyreturn` ahead of the party (toward the
  warded guardian) of `mission_key_wave` (2) threat targets, and `keychase` behind it of 0.8 times that. If the
  key breaks the ward first, the ambush still comes on the same rule, measured from where the key was used (a fixed
  spot, so a player who later takes the carrier's client slot cannot set it off).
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
- **Start:** a living player within 200 units of the drill.
- **The hold:** `mission_hold_time` (90) seconds in `mission_hold_stages` (3) stages. Each stage starts with a burst
  of (0.8 + 0.5 x (stage - 1)) x `mission_hold_waves` threat targets from behind the party, which around the drill
  means any unseen spot on the director's ring; every `mission_hold_topup` (15) seconds within a stage another 0.5.
  The timer runs only while a living player is within `mission_hold_radius` (700) units ("DRILL STALLED" otherwise,
  shown as soon as it stalls and again every 3 s while it stays stalled).
  Every player sees a centerprint countdown with the stage.
- **Ice traps:** when the drill starts, up to `mission_ice_traps` (5) icicles grow from the ceiling within about
  160 to 420 units of it (fill ops, so every client gets them; a spot needs room under the tip). Any shot near one
  (a bullet, a nail or a blast within 60 units of its axis) cuts its neck, and it falls as the falling ice does
  (`sv_terrain_ice.c`): a rigid body that crushes monsters under it and freezes back into the cave. The countdown
  says so while any hang. A remote client sees the icicle vanish and reappear where it lands; the falling body
  itself is drawn only on a listen server (as all falling ice).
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

## Objective snapshot

So a late or returning player can name the team's next action, the server sends every pinned-protocol client a
small snapshot of the current objective (`Quake/objective.h`), derived each frame from the same state the rules
above act on (`Obj_Build` in `sv_mission.c`, `SV_Hub_Objective` in `sv_hub.c`, `SV_Giant_Objective` in
`sv_giant.c`); there is no second quest script. It rides the reliable channel as a hidden stuffed command, like the
cave's own `//terrain_init`:

    //mission_obj <version 1> <generation> <seq> <kind> <phase> <count> <total> <timer> <carrier> <n> {<type> <id> <x> <y> <z>}*n "<action>"

- Sent after signon (a new, rejoining or late client gets it at once), on every change, a target's move alone at most
  every 0.5 s (and only past 24 units), and again every 5 s unchanged. A send that does not fit this frame is retried
  the next. `generation` counts map loads on the server; the client clears its snapshot on every new map, so nothing
  crosses maps. A client drops a snapshot that is malformed, of another version or out of range, and keeps the last
  good one; a client without the command ignores it (unknown hidden commands print only with `developer`).
- Works in the hub, the Karst Survey on any recipe (1-7), every cave variant and the Titan (none of it depends on
  `terrain_active`).
- The client draws `action` as one quiet line under the middle of the view (`cl_objective_line 0` hides it). The
  centerprints stay as they were for transitions and warnings; the Titan's pulse warning keeps its centerprint.
  The vault key's carrier sees "You have the key - go to the blue knight" instead of the escort line.
- Per variant: Survey shows both live targets, then the survivor, then the beacon. Vaults: the ogre, the key on the
  ground, the carrier (and the ward), then "Ward down - kill the knight", then the beacon. Holdout: the drill, then
  "Stay by the drill - 0:42 - wave 2/3" or "Paused - return to the drill - 0:42", then the beacon. Worm: "Kill the
  worm or outlast it - 3/8" (the worm's position is never sent), then the drop point. Titan: "Shoot both knee locks -
  1/2", then per relay the deck it opens from ("Ride the lifts to the ...") until a player stands on it, then the
  relay ("Break the ...").
- Logs: the server prints `objective: gen .. seq .. kind .. phase ..` at each step (not each second of a countdown);
  with `cl_objective_debug 1` each client prints `mission_obj: received ...` at each step, and its `cl_terrain_probe` line ends with
  `obj <generation>/<seq> phase <phase>`. `mission_status` prints the current snapshot.
- Other client code reads it only through `CL_Objective_Get` (`cl_terrain.c`).

## Console (server)

`mission_status`, `mission_next <survey|vaults|holdout|worm|none>` (the next map loaded is that variant, without
touching cvars; for tests), `mission_key` (the first player takes the key), `mission_goto <key|ward|drill|beacon>`,
`holdout_finish` (the drill is through now), `giant_break <0-4>` (breaks one Titan lock), `mission_trap [n]` (a shot at ice trap n), `worm_kill` (the worm's head to 0 health). `karst_finish` also ends a
worm hunt.

## Tests

- `tests/coop_variants_loopback.sh [port] [variant ...]`: hub, then each variant through its portal with two headless
  clients, its objective run through its own mechanics, the return to the hub and the mission count; after two the
  Titan portal opens.
- `DIRECTOR_MISSION=vaults|holdout tests/director_mission.sh SEEDS`: the director gate on a variant.
- `tests/coop_objective_loopback.sh [port] [vault seed] [holdout seed]`: the objective snapshot as two headless clients
  receive it through the hub, a vault (deaths before and after the ward, rejoin), a holdout (mid-hold join, stall),
  a map reset and the Titan's phases.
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
- Objective snapshot: a demo played backwards or seeked, or recorded from mid-map, has only the snapshots in its own
  stream (the line can be stale or missing until the next change or 5 s heartbeat); a listen server catching up
  several ticks in one frame sends at most one snapshot for them; a vault key handed over while the server is
  paused shows the old carrier until it runs again.
