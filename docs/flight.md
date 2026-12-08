# Tasting flights

A flight is a 20 to 25 minute run of short fights ("cells") that a playtester plays once, alone or
(on a coop server) together with others; see "Coop flights".
The fights come in pairs that differ in exactly one thing. After each pair the player says which
fight was better, and the engine writes a JSON-lines file of what happened. One solo flight gives one
file per player (a coop flight gives one file on the server, with every player in it); a handful of files side by side say which variants to keep, drop or tune.

Everything is engine side (`Quake/sv_flight.c`) and changes no QuakeC. It does nothing unless a
flight is started.

## Running one

From a build in `build-drg` with `run/` as the basedir:

    tests/flight-desktop.sh            # the built-in `first` flight
    tests/flight-desktop.sh smoke      # two pairs with 8 second caps, for a quick look

That starts the engine (`-novr`, skill 1), binds `[` to `flight_mark bad` and `]` to
`flight_mark good`, and runs `flight <name>`. Any engine you already have can do the same from the
console: `flight first`.

During a flight:

- A fight starts after a 3 second "Fight N of M" count. It ends when every monster is dead, when
  its time cap passes (default 90 s), or when you die. Dying does not restart the map.
- Press `[` or `]` whenever a moment felt bad or good. Each press is recorded with where you were
  and what last hurt you.
- After the second fight of a pair, the monsters go away and you are asked which fight was
  better: `1` first, `2` second, `3` no difference (number keys, or `flight_vote 1|2|same`). Or shoot
  one of the three labelled balls in front of you ("1 FIRST", "2 SECOND", "3 SAME"): fire while aiming
  at it, with the weapon hand in VR or the view on a desktop, so no binding is needed in a headset. The
  trigger must have been released once since the vote opened, so a held trigger votes nothing. The vote has no
  time limit. Then a one-key tag, `1` annoying, `2` unfair, `3` confusing,
  `4` great, `5` nothing to add (`flight_tag <word>|none`). The tag times out after 10 s as "none". The tag prompt is keys only.
- You never see which variant is which; the order inside each pair is shuffled from the seed.

While a flight runs, the Single Player menu (Escape, then Single Player) has two extra rows: "End this
fight", where the cursor starts, and "Stop the flight". They do what `flight_skip` and `flight_stop` do.

At the end the engine prints the result path and shows it on screen. The file is
`<gamedir>/flight/<flight>-<player>-<YYYYMMDD-HHMMSS>.jsonl` (for the stock layout,
`run/id1/flight/`). With `flight_demos 1` (the default) each fight also records a demo beside it,
named by cell number so the name does not say which variant it was.

Commands: `flight <name> [return_map]` (a local server: single-player, listen or dedicated; several slots need `coop 1` and `deathmatch 0`), `flight_stop`, `flight_status`,
`flight_skip` (end the current fight early), `flight_mark good|bad`, `flight_vote 1|2|same`,
`flight_tag <word>|none`. Cvars: `flight_seed` (0 picks one from the clock; the value used is
logged in the header, set it to repeat an order), `flight_demos` and `flight_vote_style` (`1`, the default:
the targets appear as well as the keys; `0`: keys only).
Every cvar a manifest changes is put back when the flight ends or is stopped.

## Manifests

A flight is a line-based text file, `flights/<name>.flight` in the game directory (found through the
normal file search, so it can sit in a pak or loose). `first` and `smoke` are also built in; a file
with the same name wins. Blank lines and lines starting `#` are ignored. Directives, one per line:

    flight <name>             the flight's name (letters, digits, _ -)
    pair <id>                 starts a pair; everything below belongs to it until the next pair
    question <text>           what the player is asked after the pair
    shell <map>               the map both fights load: drgarena (flat arena) or drgbox (cave)
    shell.a <map>             ...or a different map for variant A only (shell.b for B)
    cap <seconds>             time cap per fight, 3 to 900, default 90
    pre <console command>     run before the map loads (cvars, mostly)
    post <console command>    run when the player has spawned, before the count
    pre.a / pre.b / post.a / post.b   the same, for one variant only

Several commands on a line are separated by `;`. A pair's two cells are variant A and variant B:
the common (`pre`, `post`) lines run in both, the `.a` or `.b` lines only in theirs. Make the two
differ in one thing.

What a cell starts from. Before each cell every cvar the flight mentions is reset to its original
value, then a baseline is applied, then the pair's `pre` lines: `terrain_karst 0`, `terrain_seed 1`,
`terrain_crawlers 0`, `terrain_crawler_types monster_demon1:1:60:0.5`, `terrain_crawler_pounce 360`,
`terrain_worm 0`, `terrain_saucers 0`, `terrain_yetis 0`, `terrain_santabots 0`, `terrain_ruins 0`,
`terrain_pathfind 1`, `deathmatch 0`, `coop 0`. So the cave's random population is off in every cell
(that is `terrain_crawlers`, `terrain_worm`, `terrain_saucers`, `terrain_yetis`, `terrain_santabots`
and `terrain_ruins`); a pair turns on only what it tests. The map's own stock monsters are removed
when the player spawns (unless `terrain_karst` is on, which brings its own roster). Skill is whatever
the game is running at; the header records it.

Useful commands in `post`:

- `flight_spawn <monster_x|saucer|yeti|robot0|robot1|robot2> [count] [mindist] [maxdist]` puts
  monsters on free floor around the player (saucers in the air), at that distance range, from a
  random sequence seeded by the flight seed and the pair, so both cells of a pair get the same places.
- `terrain_wake` makes monsters hunt. In a flight it is held until the count ends, so nothing
  attacks during "Fight N of M".
- Any other console command works too (`terrain_spawnenemy`, `god`...), but `impulse 9` and similar
  cheats are not needed: every cell gives the same kit (all weapons, 100 shells, 200 nails,
  100 rockets, 200 cells, 100 health, no armor, super shotgun in hand).

### Worked example: adding a pair

Add to `flights/first.flight` (copy the built-in text into the file first), before the last pair:

    pair ogre_count
    question Which fight was the better ogre fight?
    shell drgarena
    cap 120
    post.a flight_spawn monster_ogre 1 400 800
    post.b flight_spawn monster_ogre 3 400 800
    post terrain_wake

The two fights differ only in how many ogres there are; the question names no variant. Run
`tests/flight-desktop.sh first` and check the cells with `flight_status`. To try a pair alone, make a
file with just `flight mine` and that pair and run `tests/flight-desktop.sh mine`.

## The result file

JSON lines, appended and flushed as things happen, so a crashed or quit run leaves a usable file
(it just has no `footer`). All times are seconds; `t` is time since the fight started.

| type | fields |
| --- | --- |
| `header` | `flight`, `schema` (2; the readers still take 1), `mode` (`solo` or `coop`), `engine`, `player`, `date`, `seed`, `skill`, `gamedir`, `demos`, `pairs` (list of `id`, `question`, `first`: which variant the player met first, `a` or `b`) |
| `cell_start` | `pair`, `variant` (`a`/`b`), `order` (1 or 2), `cell`, `shell`, `cap`, `load_s`, `commands`, `monsters`, `roster` (kind to count) |
| `dmg` | `pair`, `variant`, `order`, `t`, `take`, `save` (absorbed by armor), `inflictor`, `attacker` (classname), `kind` (`saucer`, `yeti`, `robot0..2`, `crawler` or null), `health` after. Hits in the same server frame are merged. |
| `monster` | `pair`, `variant`, `class`, `kind`, `health0`, `born`, `first_dmg` and `death` (seconds since the monster appeared, null if it did not happen), `stuck_total`, `stuck_longest` (seconds it was hunting but moved under 16 units in a second), `dist` (travelled), `hurt_player`, `closest` (nearest approach to the player) |
| `mark` | `pair`, `variant`, `order`, `kind` (`good`/`bad`), `t`, `pos`, `angles`, `last_attacker`, `last_hit_ago`, `health` |
| `cell_end` | `pair`, `variant`, `order`, `reason` (`cleared`, `cap`, `death`, `skip`, `stopped`), `duration`, `kills`, `total`, `dmg_total`, `dmg_by_class`, `terrain_ops` (digs during the fight), `pos` (the player once a second), `demo`, `player_health` |
| `vote` | `pair`, `raw` (`1`, `2`, `same`: the answer), `variant` (`a`, `b`, `same`: resolved), `seconds` to answer, `via` (how it was cast: `key`, `cmd` for `flight_vote`, `target` for a shot; absent in older files) |
| `tag` | `pair`, `word` |
| `player_join`, `player_leave` | schema 2: `pid` (stable for the flight, from 1), `name`, `t`; a player who joins mid-flight gets a `player_join` then. |
| `player_end` | schema 2, one per player of each fight: `pid`, `name`, `pair`, `variant`, `pos`, `health`, `dmg_total`, `dmg_by_class`, `terrain_ops`, `died`, `left`. In a coop file `cell_end` keeps the shared numbers (the damage is the players' sum) and the per-player ones live here. |
| `death` | schema 2: `pid`, `name`, `pair`, `variant`, `t`, `last_attacker` |
| `vote_close` | schema 2: `pair`, `reason` (`all`, `timeout`, `nobody`), `voted` (pids), `missing` (pids) |
| `footer` | `completed`, `duration`, `cells`, `note` |

`tools/flight/summary.py FILE [MORE...]` prints it per pair (see below), `tools/flight/report.py` builds a
page from it (next section). `tests/flight_check.py FILE` checks a file's structure. Damage the player did to
themselves (their own grenades and rockets) is logged with attacker `player`; both tools label it "self".

## The report page and bookmark pictures

    python3 -I tools/flight/report.py run/id1/flight/<file>.jsonl [MORE.jsonl ...] -o OUTDIR [--clips]

writes `OUTDIR/index.html`, one self-contained page (images and clips are sibling files under
`OUTDIR/clips/`, linked relatively; no script, no network). It has, per pair: the question; the verdict
(which variant won, with the tally); what A and B actually were (the manifest commands that differ,
from `cell_start.commands`, plus map, cap and starting monsters); one row per player with the answer, the
variant it resolved to, how it was cast, the time taken and the tag; the numbers `summary.py` computes
for each variant (end reason, length, damage by attacker, monster life under fire, stuck time, load);
and every bookmark with its pictures. Given several files it also says whether the votes follow the
variant or the order the fights were met in (this can only be told apart when the players' orders differ).
Light and dark follow the browser.

`--clips` first runs `tools/flight/clips.py`, which, for each `mark`, replays the demo of that fight
(`cell_end.demo`, the `.dem` beside the JSONL) headless in the engine and saves 13 frames from 5 s before
the mark to 1 s after (`--frames`, `--before`, `--after`), with one exactly at the mark; the page shows the
still, the frames as a strip and, when `ffmpeg` is on the PATH (or `nix shell nixpkgs#ffmpeg`), a small webm. It needs
the engine built in `build-drg`, uses the GPU through `tests/run-headless.sh`, and refuses to start while
another `vkquake` runs (`--wait SECONDS` waits). A bookmark whose demo is missing (demos off, file not
beside the JSONL) gets a note on the page instead of a picture. Results are kept in
`OUTDIR/clips/index.json`; marks that already have pictures are not captured again (`--redo`).

Demo time against the mark's `t`: the file records seconds since the fight started, not the server clock
at that moment, so each demo is replayed once at a coarse step to trace the player's position over the
demo clock, and the offset is found by matching that trace to the `pos` list in `cell_end` (once a second)
and to the mark's own `pos`. The frame at the mark is the one where the replayed position is nearest the mark's
`pos`; `index.json` and the page give the distance (a limit of 64 units marks a capture as checked, anything
more is shown as "check this one"). A player standing still at the mark makes the exact moment ambiguous by the
time they stood there.

## For agents helping a playtester

Adding or changing a pair: edit the manifest as above, not the engine. Keep a pair to one
difference, keep the question neutral (it must not name a variant), keep the cap short enough that a
fight ends. New enemies or placements need `flight_spawn` kinds that already exist; anything else is
an engine change. Check a changed manifest by running it (`tests/flight-desktop.sh <name>` or
`tests/run-headless.sh tests/flight_first.gdb`, which walks every cell of `first`; `tests/flight_smoke.gdb` and
`tests/flight_vote_target.gdb` give a quick file for `tests/flight_check.py`, the latter casting a vote by aiming
and firing: `flight_debug_lookat <n>` turns the view toward target n) and reading the
`cell_start` roster and `load_s`: a cell that spawned fewer monsters than the pair says has a
placement problem.

Reading a result: build the page (`python3 -I tools/flight/report.py FILES -o OUTDIR --clips`) and open
`OUTDIR/index.html`; or print the text summary, `python3 -I tools/flight/summary.py run/id1/flight/<file>.jsonl`. For each pair it
prints the question, the player's vote resolved to A, B or no difference, the tag, and per variant the
fight length and how it ended, damage taken by attacker class, the median time a monster lived once
first hurt, the total seconds monsters were stuck, and the marks. Several files together also get a
vote tally per pair.

What the numbers do and do not show:

- Four players is a tiny sample. Treat a pair as keep, drop or tune evidence only when the votes are
  near-unanimous and the numbers agree with them (the preferred variant is not the one with a stuck
  or never-arriving enemy). A split vote means "no evidence", not "the same".
- Order is shuffled, but a player can still prefer the second fight because they warmed up. Look at
  whether votes follow the variant or follow the order.
- Metrics and bots can show that an enemy is broken (stuck, never reached the player, killed the
  player in seconds) but not that it is fun. Never decide a fun question from damage totals.
- Marks and tags are the player's own words; the report page shows the moment of each mark from the demo
  recorded for that cell (the same demo can be played in the engine with `playdemo flight/<name>`).
- Send the raw `.jsonl` back to whoever asked for it, unedited. Do not tidy or summarise it first.

## Coop flights

On a server with `coop 1`, `deathmatch 0` and several slots, `flight <name> [return_map]` (or the hub's
flight portal, see `docs/coop.md`) runs the flight for everyone connected. Cells load with `changelevel`,
so nobody reconnects; the flight waits until every connected player has spawned (at most 25 s), and a
player who joins later is given the loadout and takes part from the next cell. After the last vote
everyone goes back to `return_map` (the hub when started from its portal). No demos are recorded for a coop flight.

- Votes are private. Each player has their own prompt, answers with the number keys or `flight_vote`,
  and then sees "waiting for others". A pair's vote closes when every connected player has answered
  or after `flight_vote_timeout` seconds (default 30); a player who leaves stops counting. The tag
  prompt after it works the same way per player. One shuffle seed and one result file serve everyone.
- Target voting: the vote targets are shared entities, so a remote player cannot be given private text
  labels. Instead the two targets are coloured (blue for 1, red for 2, both for "same") and the prompt's
  centerprint says which is which. Shooting a target votes for the shooter only. Text labels are drawn
  only for the host of a listen server. Keys and `flight_vote` work for everyone.
- Numbers are per player: damage taken, bookmarks (`flight_mark`), deaths, positions once a second and
  digs, each tagged with the player's `pid` and name. Terrain edits carry no owner, so a dig is credited
  to the nearest player within 768 units (a guess).
- A fight ends when the roster is cleared, at the time cap, or when every player in it is dead. A dead
  player waits for the next cell; there is no respawn in the middle of a fight. Everyone is respawned
  for the vote so the targets can be reached.
- The server logs "flight: vote open ...", "vote recorded ..." and "vote ... closed (all|timeout|nobody)".
- `tools/flight/summary.py` and `report.py` show a vote row and a column of numbers for each player;
  `tests/flight_check.py FILE [--min-players N] [--differ] [--expect-timeout]` validates the file;
  `tests/coop_flight_loopback.sh` is the end-to-end test.
