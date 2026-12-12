# Playtest telemetry

Every playtest leaves a session folder that agents can read without being told what happened, and that
`tools/session/` turns into one HTML page and a Rerun recording per map. Engine side only (`Quake/telemetry.c`,
`Quake/telemetry_mcap.c`); no QuakeC changes, nothing in the game changes.

## Where it goes

    <gamedir>/sessions/<stamp>/
        server-<map>-<seed>.mcap      one per map the server ran (seed 0 for a map without a cave)
        <map>-<seed>-cave.glb         the cave as the server generated it at map start (Quake units, Z up)
        <map>-bsp.glb                 the world brushes of a plain map (the hub)
        client-<name>.mcap            one per client connection
        client-<name>-NN.dem          one demo per map on that client (tel_demo 1)
        server-console.log / client-console.log   (tests/coop-server.sh, tests/coop-join.sh)
        out/                          what convert.py and report.py write

`<stamp>` is the `tel_session` cvar when set (the coop scripts set it to the start time), else the time the
process first recorded. `tests/coop-server.sh` and `tests/coop-join.sh` print the folder when they start.
`tel_status` prints which files are open.

## What records

| cvar | default | |
| --- | --- | --- |
| `tel_record` | -1 | -1: a dedicated server records, and a client records while connected to a remote server. 1: always (also a listen server and its own client). 0: never |
| `tel_rate` | 20 | Hz of the per-tick topics (`/server/players`, `/server/monsters`); 0 or more than the server rate means every server frame |
| `tel_session` | "" | the session folder's name |
| `tel_mesh` | 1 | export the level mesh at map start; 2 also at map end (after the digging); `tel_mesh_export` writes one now |
| `tel_demo` | 0 | client: record a demo per map into the session folder (the coop join script sets 1) |
| `tel_slowframe` | 50 | server frames at least this many ms are `slow_frame` events |
| `tel_hitch` | 100 | client frames at least this many ms are `hitch` events |
| `tel_stuck` | 6 | seconds an awake monster in a player's line of sight may make no progress before `stuck_visible` |
| `tel_bind` | 1 | bind F7 to `bookmark` the first time a map loads, when F7 is free |

**Solo play on a listen server records nothing by default** (as briefed: only dedicated servers and remote
clients). For a solo session use `+tel_record 1` (and `+tel_demo 1` for the demo).

## Bookmarks

`bookmark [note]`, bound to F7 when F7 is free (the flights use F8/F9 in `tests/play-karst.sh`; the flight's own
`flight_mark good|bad` stays as it is and works only inside a fight). On a client it writes a `bookmark` event
to the client file and forwards the command to the server, which writes a `bookmark` event (player, position,
view, health, note) to the server file, and answers with a "Marked" centerprint and a hidden `//tel_mark <id>
<server time>` that the client records as `bookmark_ack` and that its demo carries. On the dedicated server's
console it marks with slot -1. A VR player has no key for it yet (not bound to a controller).

## Topics

Log time is wall-clock nanoseconds in every file, so the server's and the clients' files line up; every payload
also has `t`, the game clock in seconds (server time for server topics, `cl.time` for client ones). Message
encoding `json`, schemas `jsonschema` (descriptive only).

**/server/players** (every tick): `p`, one object per spawned player: `s` slot, `n` name, `o` origin, `a` view
angles, `v` velocity, `h` health, `ar` armour, `am` [shells, nails, rockets, cells], `w` weapon, `tool` the
workshop tool held (its view model name, or null) and `tool_ammo`, `alive`, `hook` (0 none, 1 flying, 2
holding) and `hk` its position, `ping` ms, `q` the private movement queue depth, `frags`.

**/server/monsters** (every tick): `m`, the monsters that changed since the last tick (moved more than half a
unit, health, enemy or sight changed; a new think function alone does not count); every second `full` is true and `m` lists all of them;
`gone` lists edicts no longer tracked. Each: `e` edict, `c` class (the director's type name, the engine's
enemy kind, else the classname), `dir` 1 when the director spawned it (0 roster), `o`, `yaw`, `h`, `en` enemy
edict (0 asleep), `th` the progs' think function (its AI state, e.g. `dog_run3`), `np` seconds awake without
getting 40 units from where it was, `sf` the engine walker's own stuck seconds, `vis` a live player has line
of sight (eye to its middle or top, checked four times a second), `fov` also within about 50 degrees of where
that player looks. `sessionlib.expand_monsters` turns this back into the full state per tick.

**/server/events** (`type`):

| type | when, fields |
| --- | --- |
| `map_start`, `map_end` | map, seed, recipe, hub_run, file; why, terrain ops, kills |
| `join`, `leave` | a player spawned in / left |
| `shot` | a player's ammunition went down: slot, weapon, ammo type, n. A workshop tool's charge going down is a shot with ammo `tool`. The axe uses none and is not counted |
| `damage` | `dir` `taken` (a player, from the engine's damage message: amount, armor, by, by_slot, inflictor classname, weapon when a player did it) or `dealt` (a monster's health went down; the attacker is taken to be its enemy right after the hit, which the progs set to whoever hurt it: by, by_slot, weapon) |
| `pickup` | a trigger touch that gave something or was taken: item classname, model, source (`map` for items there at map start, `drop` for a backpack the director dropped for a kill, `backpack` for any other backpack (a dead player's, an ogre's), else `other`), what it gave. Before the pacing round map items counted as `drop`: they were looked for by solid, which the progs set a moment after the map starts |
| `death` | a monster died: class, director, killer (its last attacker), weapon, lived, position |
| `player_death` | killer (the last damage within 3 s, else unknown), inflictor, weapon, weapon held, position |
| `respawn` | a dead player is alive again |
| `director` | `rec` is the director's own jsonl record, unchanged (phase, spawn, burst, swarm_warn, swarm, objective, return_leg, arrive, death, reclaim, stuck_visible, dmg, player_death, header, footer; docs/director.md) |
| `stuck_visible` | any monster (director, roster, crawlers included) awake, in a player's line of sight, `tel_stuck` seconds without progress; once until it moves again: class, director, stuck, engine_stuck, fov, ranged, crawler, nearest player distance, think, position |
| `queue_overflow` | the private movement queue overflowed (`resync`, `gap`, `discontinuity`), with the server state (`active`, `results`, `paused`, `loading`, `loadgame`), queue depth and the last frame's length |
| `queue_discard` | once a second while movement commands are dropped quietly on the results screen |
| `slow_frame` | a server frame of `tel_slowframe` ms or more and its split (clients, physics, finish, send) |
| `terrain_ops` | once a second when the op log grew: ops, new |
| `hub` | portal (which, and what it did), mission_complete, countdown, return |
| `bookmark` | see above |
| `mesh_export` | file, triangles, ms |

**/server/perf** (once a second): frames, `mean`/`max` frame ms and the mean split (`clients_ms`,
`physics_ms`, `finish_ms`, `send_ms`), `tel_ms`/`tel_max` (telemetry's own time a frame), edicts, live
monsters tracked, server state, `cl` per client (ping, queue depth now, max, max ms, overflows, discards this
second), `dir` (phase, live, pressure, target, mission time), `svc_sound` (sound messages written to clients this
second, all clients together), `snd` (the director's own sounds this second: steps, idles, cues, warnings), file
bytes and messages so far.

**/client/perf** (once a second): frames, mean/max frame ms, fps, ping (the scoreboard's, -1 when the server
does not send it), `msg_gap_max` (longest time without a server message), datagrams sent, resent, received,
duplicates, dropped, short, signon, `svc_sound` (sound messages parsed this second; counted also with
`-nosound`), map. **/client/audio** (once a second): mixer channels playing; with Steam
Audio: active sources, and per second underrun frames, dropped ring frames (voice streams and self), clipped,
non-finite, snapshot misses, max render ticks, output peak, and the running totals. **/client/events**:
`map_load` (map, server, demo file, protocol), `level_change`, `disconnect`, `bookmark`, `bookmark_ack`,
`hitch`, `close`.

## Files from a killed process

The writer flushes every second, so a killed server or client (SIGKILL, a crash) leaves everything up to the
last second on disk, without the closing DataEnd/Footer records. `tools/session/sessionlib.py` reads such a
file with the streaming reader up to its last whole record and says so (`complete` false); `convert.py` and
`report.py` work on it as on any other. Tools that need the footer (Rerun's or Foxglove's MCAP loaders) want a
closed file: `mcap recover in.mcap -o out.mcap` (the Go `mcap` CLI) rewrites one, or convert it with
`convert.py`. A quit, a map change, a disconnect and the server's shutdown close the files cleanly.

## Tools

    uv run --with mcap --with rerun-sdk --with polars --with numpy python tools/session/convert.py SESSION_DIR
    uv run --with mcap --with numpy python tools/session/report.py SESSION_DIR [--stills]
    uv run --with rerun-sdk rerun SESSION_DIR/out/server-<map>-<seed>.rrd

`convert.py` writes `out/<server file>.rrd` per map (the level mesh as Mesh3D, players and monsters as
Points3D on the timelines `game` and `wall`, view arrows, the grapple line, deaths, bookmarks and stuck monsters
as points, events as TextLog, health, armour, ammo, ping, frame times, director pressure and the clients'
perf and audio as Scalars; the clients' data joins each map by wall clock) and
`out/parquet/<file>/<topic>.parquet` (players and monsters long form, one row per player or listed monster per
tick). `report.py` writes `out/index.html`: per map a timeline (director phases, deaths, bookmarks, stuck
monsters, queue trouble, slow frames), player deaths and causes, damage taken by source, kills by weapon,
health/armour and ammunition curves per player, what each fired and picked up, the director's spawns,
arrivals and reclaims by type and its beats, monsters stuck in sight, overflows and discards, slow frames,
server frame time, each client's frame time, ping, message gaps and audio drops, and the bookmarks. With
`--stills` it first runs `tools/session/stills.py`, which replays each bookmark's client demo headless on the
GPU (through `tools/flight/clips.py`'s script and `tests/run-headless.sh`) and takes a screenshot at the
bookmark's server time (a demo's clock is the server's); run that through `local-job`.

## The results screen

While a hub-launched Karst Survey shows its result (`terrain_hub_dwell`, 15 s), the server centerprints
"Returning to the hub in N" once a second, and the client draws a one-line centerprint that arrived in the
last 1.5 s under the intermission result (stock Quake draws no centerprint on that screen). The world is
frozen then (`SV_Physics` returns early), so the server now drops incoming private movement commands quietly
instead of queueing them until the queue overflows ("private WALK trial command queue overflow;
resynchronising" every few frames); the count shows as `queue_discard`.

## Recording cost and size

Sizes and frame cost are below.

Measured on sayu, 2026-12-11 (tests/telemetry_loopback.sh, one headless client, tel_rate 20):

| file | size | span | rate |
|---|---|---|---|
| server-drgbox-49.mcap (Karst cave, 41 monsters) | 180 KB | 28 s | 0.39 MB/min |
| server-workhub-0-2.mcap (hub) | 111 KB | 15 s | 0.44 MB/min |
| client-PlayerA.mcap | 16 KB | 45 s | 0.02 MB/min |
| drgbox-49-cave.glb (cave mesh, once per map) | 5.7 MB | | |

A dedicated drgbox seed 1 server with no player and tel_record 1 printed
`sv_framestats: 1015 frames, mean 0.050 ms, p99 0.1 ms, max 1.61 ms`; the monster topic dominates the size
when monsters move (1.6 MB over 25 s on that idle server before think-only changes stopped counting).
The tel_record 0 vs 1 and tel_rate 20 vs 0 comparison on director_mission is `tests/telemetry_cost.sh`;
it was not run this round (see the round report).

While the results screen is up the game clock stands still (`t` stays put on the events); the MCAP log time
is wall clock and keeps moving, so order and spacing there are real.
