# Coop hub

A lobby map with portals (one per mission variant, the tasting flight and the Titan), for a coop server that runs one cave after another without anyone
reconnecting. Everything is engine side (`Quake/sv_hub.c`) plus one map; the game uses the stock
`progs.dat`.

## Build the hub map

The map source is `tests/maps/workhub.map`. It is not named `drg*`, which is how the engine knows it
is a plain map: only `drg*` maps get a cave (`SV_Terrain_NewMap`). Compile it with ericw-tools. The
textures come from the stock pak, through a small wad made from it:

    mkdir -p /tmp/hub
    python3 -I tests/maps/pak-textures-to-wad.py run/id1/pak0.pak /tmp/hub/hub.wad
    nix shell nixpkgs#ericw-tools -c qbsp -wadpath /tmp/hub tests/maps/workhub.map
    mv tests/maps/workhub.bsp run/id1/maps/      # run/id1 holds symlinks to the game data; never commit pak files

(`vis` is optional and the map is small. The nixpkgs `ericw-tools` is version 0.18.1, built without
Embree, and its `light` stops with "no backend available"; so the BSP from `qbsp` alone is unlit and
the hub has no baked light. A `light` built with Embree would fix that; this
was not done.) The cave map is the usual `drgbox.bsp`, see
`docs/under-the-workshop.md`. Every player needs both maps locally, as the engine does not send maps.

## Start and join

    tests/coop-server.sh [port]          dedicated server, 4 slots, coop, hub map (port 26000)
    tests/coop-join.sh 127.0.0.1:26000   a desktop client

The dedicated server needs no GPU, window or sound (`-dedicated` skips video, input and audio).
The script sets `terrain_hub workhub`. A listen server works as well: start the engine, then
`maxplayers 4`, `coop 1`, `deathmatch 0`, `terrain_hub workhub`, `map workhub`.

## The portals

Each portal is a stock `trigger_changelevel` (with the no-intermission flag) whose `map` is a name
the engine reserves; `Host_Changelevel_f` asks `SV_Hub_Portal` first, so no BSP of that name is looked
for. The names live in one table, `hub_table` in `Quake/sv_hub.c`.

| Name | Does |
| --- | --- |
| `karst_new` | Picks a new seed (1 to 80, never the one before; the cave recipe was audited only for 1 to 80, see `docs/karst-seed-audit.md`, so the range stays), sets the settings of the Karst menu's default cave (glacier, all features), keeps maxplayers and coop, and changelevels everyone to the cave map (`terrain_hub_cave`, default `drgbox`). The seed is printed to the server console. Skill and `terrain_karst_fiends` stay as the server has them. |
| `vaults_new`, `holdout_new`, `worm_new` | The mission variants: a Vault Run (key loop with a return ambush, recipe 6 on `drgbox`), a Drill Holdout (recipe 7 at a larger size on `drgbig`) and a Worm Hunt (the sphere-carved cave on `drgbig`). New seed as for `karst_new`; each counts toward the Titan. See `docs/missions.md`. Every player needs `drgbig.bsp`. |
| `flight_first` | Starts the tasting flight named by `terrain_hub_flight` (default `first`). On a one-slot server this is the solo flight. On a coop server (several slots, `coop 1`) it starts a coop flight for everyone connected, with the hub as the return map; see `docs/flight.md`, "Coop flights". On a server without `coop 1` it says the flight needs a coop server. The function is `Hub_FlightFirst`. |

| `titan` | The last fight: Clash at the North Pole (`giant_duel`) when its generated files are installed, else the Glacier Titan (`giant_glacier`); see `docs/glacier-titan.md`. Locked until `terrain_hub_boss_after` missions (default 2) have been completed in this server session. While locked, touching it only prints (console and a centerprint to every player) how many missions remain. Unlocked, it changelevels everyone to the Titan map as a hub run. See "The Titan". |

Labels: when a player is within about 96 units of a portal's volume, the engine centerprints its
label (again every 3 seconds while they stay). The Karst portal's label ends with the director's difficulty
(`terrain_director_difficulty`, see `docs/director.md`). The hub map has no text art.

`hub_portal <name>` on the server console does what touching that portal does (for tests). The hub map has the Titan portal on a pedestal at the north wall, behind and between the other two.

## Start loadout

Every level a portal starts (a Karst mission or the Titan), and the hub when a run returns there, begins each player on the same loadout,
`terrain_hub_loadout` (default `axe shotgun shells 25`, the stock new-player loadout; recipe 7 also puts a super
shotgun and shells at the start). Before, coop carried each player's items from level to level through the
progs' `SetChangeParms`, so a grenade launcher found in one cave, or held in the hub, was in hand at the start
of the next. Now changelevel runs `SetChangeParms` as before and then `SV_Hub_StartLoadout` (`sv_hub.c`) rewrites
parm1-9 of every client: `SetNewParms` first, then the cvar's words (weapons `axe`, `shotgun`, `supershotgun`,
`nailgun`, `supernailgun`, `grenadelauncher`, `rocketlauncher`, `lightning`, or `ssg`, `gl` and so on; amounts
`shells N`, `nails N`, `rockets N`, `cells N`, `health N`, `armor N`). The weapon in hand is the best one with
ammunition. Empty carries the weapons over as before. Only the stock parm layout is assumed.

- The workshop tools (grapple, platform gun, flares) are engine state, not items, and stay.
- Weapons picked up in a mission are kept through deaths by the coop respawn rules as before (the keep-weapons
  rule, and the team weapon set from 983cc1d9, which starts empty on every map).
- Nothing carries back to the hub from a run (a completed mission, the defeated Titan or `hub_return`).
- The Titan map gives everyone its own full arsenal when it starts (`sv_giant.c`), whatever the loadout.

`hub_loadout` on the server console prints each player's weapons, ammunition and health.
`tests/coop_loadout_loopback.sh [port]` (default 27963) checks it with a dedicated server and two clients: a
rocket launcher given on the hub is gone in mission 1, a grenade launcher given in mission 1 survives a death
there, every return to the hub and mission 2 start both players on exactly the start loadout, and the Titan
duel arms both.

Players cannot hurt each other on the beta server: `Packaging/utw/server.cfg` sets `sv_nofriendlyfire 1`, which
shields teammates during the progs' own callbacks (`sv_phys.c`) and in the grapple's and platform gun's engine
damage (`SV_Workshop_Damage`). The engine default is still off.

## Returning to the hub

`terrain_hub <map>` (empty by default) names the hub. When a cave that was entered through the
`karst_new` portal is finished (a player reaches the extraction beacon after both targets), the world
freezes and the result shows as before. When every client has been sent the result, the server waits
`terrain_hub_dwell` seconds (15) and then changelevels everyone to the hub; the clients stay
connected, and the changelevel makes each one free its cave (`//terrain_init none`). If the result has
not reached every client `terrain_hub_timeout` seconds (20) after the mission ended, the server
returns everyone anyway. With `terrain_hub` empty, or for a cave started any other way (the Karst menu,
`map drgbox`), nothing changes from before: the intermission just stays up.

Server console commands for tests and admins: `hub_portal <name>` (what touching that portal does),
`karst_finish` (ends a running Survey the way the beacon does), `hub_return` (everyone back to the hub
now, from any level, e.g. to abandon a cave), `terrain_hash` (the server's cave hash and op count),
`terrain_dig_at` / `terrain_fill_at [x y z] [radius]` (a sphere edit; without a point, at the first
player). A client started with `+cl_terrain_probe 1` prints one line a second:
`probe: map <name> signon <n> client <hash> ops <n>`.

## The Titan

A mission is finished when a hub-launched cave is complete (the beacon, or `karst_finish`); the hub counts them in `hub_missions`, which lives for the server session. A new server (the `map` command) starts it at 0, a changelevel does not. `terrain_hub_boss_after` (default 2) is how many it takes to open the `titan` portal. The count is printed to the server console: `hub: mission 1 complete, 1 remaining before the Titan`.

A hub-launched mission never goes on to the Titan by itself: on a hub run the finale of `terrain_karst_finale` is suppressed whatever the cvar says, and extraction returns everyone to the hub as before. Outside a hub run nothing changed: `map giant_glacier` or a Karst menu run with the cvar at 1 behave as on `drg-terrain`.

The `titan` portal marks the Titan level as a hub run. When the Titan is defeated (the finale state in `sv_giant.c`, after its collapse), the server waits `terrain_hub_dwell` seconds (15) with the finale text up, changelevels everyone to the hub without a reconnect, and sets the mission count to 0, so the Titan is locked again. If every player dies on the Titan map, whatever stock coop respawn does happens; nothing was added. `giant_defeat` on the server console breaks every lock at once, so the Titan falls on the next frame (for tests, like `karst_finish`).

The Titan is a map with no cave. A dedicated server runs it without trouble in the loopback test (the server builds the 8000 unit body, the lift sockets and decks are brush pushers moved from the server's frame, and two remote clients stay connected through the entry and the return). The test checks logs and the clients' signon, not what a client draws, and nobody played the Titan from a remote client; the lift riding for a remote player is not verified.

## Test

`tests/coop_hub_loopback.sh [port]` (default 27960) starts a dedicated server on 127.0.0.1 and three
headless clients (two first, the third joins the running cave), and checks from the logs: the server
starts on the hub; two clients join and sit on the hub; `karst_new` puts both in `drgbox` with a
client hash equal to the server's; after a dig, a fill and a dig the hashes still match with 3 ops; the
late client gets the same hash and op count; `karst_finish` returns all three to the hub with the cave
freed (client hash 0) and one `Connecting to` line per client (no reconnect); a second `karst_new` draws
a different seed and the hashes match again. Also `tests/coop_titan_loopback.sh [port]` (default 27962): dedicated server with `terrain_hub_boss_after 2` and two headless clients; hub, `hub_portal titan` refused (message names 2 remaining), two missions each with a `karst_finish` and equal client and server cave hashes, then `hub_portal titan` takes both to `giant_glacier`, `giant_defeat` returns both to the hub with one `Connecting to` line each, and the portal is locked again. It needs a GPU and sway like `tests/run-headless.sh`, and
should be run through `local-job --`. Set `HUB_TEST_DIR` for the log directory. It passed on 2026-12-07
(seeds 35 then 44). Not covered: the 20 second fallback, a client that reconnects mid-cave, and four
real players.

Each client or server instance needs its own `-basedir`: the engine ignores `-userdir` here. The test
makes one of symlinks into `run/` per instance. A client that runs a looping `wait` alias from
`+exec` never finishes signon, which is why the probe is an engine cvar and not a config script.

## What a remote client does not see

The listen-server player sees these; a client on a dedicated server does not.

- Lava particles (the lava is drawn from server memory, with no netsync).
- Falling ice bodies while they move: the cut and the stamp where the body comes to rest are ops and
  arrive, so the cave matches, but the moving body is drawn from server memory.
- The worm debug view.
- The in-game `terrain_dig`, `terrain_fill`, `terrain_spawn` and `terrain_probe` commands need a local
  server, so a remote client cannot use them (use `terrain_dig_at` on the server).
- `terrain_clhash` on a dedicated server does not exist; use `terrain_hash` there.

Not looked at: what the three clients actually draw. The test used headless windows and compared
hashes and log lines; nobody saw a frame. So whether the above is the complete list is not known, and
the dark hub, sound, and the VR view of a remote client were not checked. Only clients on the pinned
protocol get the cave.

## Testing a coop flight

`tests/coop_flight_loopback.sh [port]` (default 27961) runs a dedicated coop server with `terrain_hub_flight smoke` and two headless clients. The clients are scripted through the cvar `cl_test_cmdfile <file>`: every whole line appended to that file runs as a console command on that client (checked every 0.2 s while connected; the line is printed as "test command: ..."). It starts the flight from the hub portal, has one client vote 1 and the other 2, lets a second pair time out with one voter, checks both clients are back on the hub without reconnecting, validates the file with `tests/flight_check.py` and builds a report page. Run it through `local-job`.

## The lava sprayer is off in coop

The lava sprayer's particles are drawn from server memory (`SV_Terrain_LavaView2`), so a remote client sees nothing while the server melts terrain, drains the tank and spends emitters. On a dedicated server or any server with more than one slot the sprayer is therefore off unless the cvar `workshop_lava_coop` is 1 (default 0). Selecting it by impulse 72 or `workshop_tool lavagun` prints "lava sprayer is off in coop" to that player, the tool wheel skips it, `SV_Terrain_LavaSpray` and every other emitter (`terrain_lava_emit`, the host's `+terrain_lava`) refuse, so nobody takes damage from lava they cannot see. Solo and a one-slot listen server are unchanged. The client keeps the "-" key bind and its name in the workshop key message: the client cannot know cheaply whether the server is allowing it, so the server's line is the only hint. Syncing the liquid to clients is not done. `tests/coop_lava_loopback.sh [port [workshop_lava_coop]]` checks it (with 1 it shows the old behaviour: before the change a remote client holding fire made 821 particles and 11 terrain ops in 4 s).

## Slow server frames and the movement queue

A client keeps sending movement commands while one server frame runs; the server reads them all at the start of the next frame and queues them per client. That queue used to hold 32 commands or 250 ms, so one server frame longer than that (or about 160 ms with a 200 fps client) overflowed it: the server printed "private WALK trial command queue overflow; resynchronising", dropped the queued input and waited for a resume marker from the client, and did it again on every slow frame. The queue now holds 64 commands (the client's prediction journal) or 1 s (after which an arrival gap is a discontinuity anyway), and the command-time credit counts the real time of a long frame, so the input is caught up over the next frames.

To capture evidence in a real session, start the server with `+sv_private_queue_debug 1`: once a second per player it prints a `pqdebug:` line (commands received and completed, overflows, frame spacing, queue depth, input phase), and every server frame of 50 ms or more prints a `slowframe:` line with its split (clients, physics, autosave, send). `sv_private_queue_debug 2` raises that threshold to 100 ms; add `sv_speeds 1` to fill in the thinks figure. `sv_debug_stall_ms N` (with `sv_debug_stall_every K`) lengthens every Kth server frame for tests. `tests/coop_stall_loopback.sh [port] [stall ms] [every N frames]` (defaults 27980, 400, 40) checks that a client holding +forward through 400 ms stalls loses no input.
