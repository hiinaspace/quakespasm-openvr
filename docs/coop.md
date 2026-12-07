# Coop hub

A lobby map with two portals, for a coop server that runs one cave after another without anyone
reconnecting. Everything is engine side (`Quake/sv_hub.c`) plus one map; the game uses the stock
`progs.dat`.

## Build the hub map

The map source is `tests/maps/workhub.map`. It is not named `drg*`, which is how the engine knows it
is a plain map: only `drg*` maps get a cave (`SV_Terrain_NewMap`). Compile it with ericw-tools. The
textures come from the stock pak, through a small wad made from it:

    mkdir -p /tmp/hub
    python3 -I tests/maps/pak-textures-to-wad.py run/id1/pak0.pak /tmp/hub/hub.wad
    nix shell nixpkgs#ericw-tools -c qbsp -wadpath /tmp/hub tests/maps/workhub.map
    mv tests/maps/workhub.bsp run/id1/maps/

(`light` and `vis` are optional; the map is small.) The cave map is the usual `drgbox.bsp`, see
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
| `karst_new` | Picks a new seed (1 to 80, never the one before), sets the settings of the Karst menu's default cave (glacier, all features), keeps maxplayers and coop, and changelevels everyone to the cave map (`terrain_hub_cave`, default `drgbox`). The seed is printed to the server console. Skill and `terrain_karst_fiends` stay as the server has them. |
| `flight_first` | Starts `flight first` when the server has one player slot, otherwise tells everyone "Coop flights are not available yet". The function is `Hub_FlightFirst`; a coop flight replaces only that. |

Labels: when a player is within about 96 units of a portal's volume, the engine centerprints its
label (again every 3 seconds while they stay). The hub map has no text art.

`hub_portal <name>` on the server console does what touching that portal does (for tests).

## Returning to the hub

`terrain_hub <map>` (empty by default) names the hub. When a cave that was entered through the
`karst_new` portal is finished (a player reaches the extraction beacon after both targets), the world
freezes and the result shows as before. When every client has been sent the result and
`terrain_hub_dwell` seconds (15) have passed, the server changelevels everyone to the hub. With
`terrain_hub` empty, or for a cave started any other way (the Karst menu, `map drgbox`), nothing
changes from before: the intermission just stays up. `karst_finish` on the server console ends a
running Survey the way reaching the beacon does (for tests).

## Test

`tests/coop_hub_loopback.sh` starts a loopback server and two headless clients, goes
hub, cave, hub, cave through the portal command and compares each client's terrain hash with the
server's. It needs a GPU and sway like `tests/run-headless.sh`. It has not been run yet.

## Known not to work for remote clients

Inherited from `docs/under-the-workshop.md`: lava particles, falling ice bodies and the worm debug
view are drawn from server memory, so a remote client does not see them. The cave itself and digging
are networked (seed plus op log), and only clients on the pinned protocol get the cave.
