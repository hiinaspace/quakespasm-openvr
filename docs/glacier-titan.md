# The Glacier Titan

Finish the Glacier Karst survey and reach its extraction beacon to enter the
Titan arena. You can also go straight to the encounter with `map giant_glacier`.
The map, model, textures, and sounds ship in the embedded engine pack. The
arena uses the normal Quake game data and works with the desktop controls and
Workshop grapple. The original giant spike still runs on `map giant`.

1. Shoot both glowing knee locks. This powers the ground lift near the left
   boot.
2. Step onto the inlaid launch rune. Let the lift carry you to the shin deck.
   Ride the next two lifts past the knuckles to reach the gauntlet.
3. Stand on the gauntlet deck to expose its relay. Break it, then take the lifts up the ribs
   to the chest deck and break the chest relay.
4. Take the shoulder lift and shoot the heart from the deck. The inner edge
   gives you a clear shot down into the chest. Reaching the heart is enough
   to expose it for the whole team.
5. When the boss charges a pulse, move outside the ring of sparks. The pulse
   marks a fixed spot and has a smaller footprint on the upper decks.

The arena supplies a double-barrelled shotgun and keeps a reserve of shells
available to anyone who respawns or runs low. Use **3** for the shotgun and
**9** for the desktop grapple. The deck launch keeps its horizontal momentum
when you release movement during the flight. Teammates can shoot exposed
parts from other positions while a rider occupies the correct deck.

## Model and map

The original 250 m Agarthan colossus (8,000 Quake units) used two approved front/back model sheets
drawn with ImageGen from the supplied references. Tripo Smart Mesh Nexus v2
produced the textured mesh and Tripo's Mixamo-compatible biped rig. The source
GLB includes the skin weights and inverse bind matrices. Quake uses a baked
IDPO alias model, so the Workshop grapple can continue following a point on a
moving triangle. The decks use the existing BSP pusher physics and translate
with nearby rigged vertices. The decks stay level for riders.

To rebuild the data, install NumPy and Pillow, use a local base Quake PAK for
the fallback palette, and point the script at ericw-tools (tested with
2.0.0-alpha11).

```sh
python3 tools/giant/build_glacier_titan.py Misc/titan_assets/agarthan-titan.glb \
    --pak /path/to/pak0.pak --tools /path/to/ericw-tools
```

The script bakes idle, charge, attack, and defeat poses, atlas and emissive
textures, the relay model, the sealed BSP arena, and the two pulse sounds. ImageGen generated the violet relay albedo. The bake
uses the same texture for both shield states and derives the powered glow mask.
The beveled lift sockets use matching ImageGen basalt fascia and sampled
mount points from the colossus's bind pose.
The engine's normal embedded pack target collects the results.

## Design reference

Serious Sam 4's shipped Ugh-Zan model data includes six copies of a jumper
model attached at bone-local placements. Two mount to the hips, two to the
left lower leg, and two to the right lower leg. Its puppet configuration
exposes separate jumper radius, height, speed, elevation, and flight-time
parameters. The shipped battle scripts also advance the encounter as the
remaining body-mounted rods are destroyed. The archive data establishes the
mounts and tuning fields. The native contact checks and trajectory formula
were outside this inspection.

The Glacier Titan uses its own route. Each lift aims at a separate landing
deck with a ballistic launch based on the server's gravity. The relay gates
check for a live player standing on the appropriate deck. The lowest deck is
anchored to the arena and the upper decks follow the Titan's pose. The
implementation uses original models, textures, arena geometry, and sounds.

## Verification

Run the GDB fight check against a debug build on a working desktop display.
Use a disposable base directory containing your Quake PAK.

```sh
gdb -batch -x tests/glacier-titan.gdb --args build-drg/vkquake \
    -novr -window -nosound -basedir /path/to/test-basedir +map giant_glacier
```

The check covers pulse damage, the locked first jump, shotgun damage,
fastload, landing on all six moving decks, phase gates, and victory.

## Rig the Titan (standalone greybox)

Run `tests/play-rig.sh` with a built `build-drg/vkquake` and a local
`run/id1/pak0.pak`. The launcher generates the separate `giant_rig` BSP,
model and skins using uv and the lab qbsp tool. F2 restarts this map.
The hub still goes to `giant_glacier`. For LAN play, generate the assets on
each machine, start the same build on the server with `+coop 1 +deathmatch 0
+terrain_escape 1 +map giant_rig` and connect with the same game data.

1. Select grapple with 9. Hold fire on the purple disk in the open palm.
   Ride close enough to hear the catch. Turn toward the striped winch while
   still holding. Release and fire again at the winch. A teammate can also
   connect this end. A missed return leaves the hand attached.
2. Watch for the Christmas lights and guard the drill for 16 powered seconds.
   Switch to the double shotgun with 3. Knights near the pad drain integrity,
   as do the Titan's blows. Standing on the green cross pad behind the winch
   repairs the drill. A stall pauses progress until there is power again.
3. Falls land on a recovery floor. Hook the gallery or use the two stairways.
   The test ends with the first takedown. No terrain or additional boss phases.

`terrain_director 0` disables the knight waves for traversal practice.
On this fixed map the director uses authored approaches and the stock knight
spawn function. It sends up to one knight per living player per wave, up
to four per wave and six alive, with fewer enemies and longer gaps solo.
The map uses ordinary entity updates and the objective snapshot. The
client reconstructs a decorative light string from the relay skin and
position. There is no rope simulation.

Use `nix develop -c bash tests/rig-solo.sh` and
`nix develop -c bash tests/rig-loopback.sh` with Vulkan and headless sway.
These drive aim and inputs and reposition players for repeatable views.
The solo probe disables waves and speeds up missed strikes to test repair.
The dedicated test requires player one to ride and player two to hook
the winch and checks that both clients receive victory.

## Clash at the North Pole (giant_duel)

Use the same local run/id1 and engine build as giant_rig. Run
`tests/play-duel.sh` to generate the separate BSP, both animated mechs and the
service and socket markers. Each machine needs its own pak0.pak. Use the same build
and generated files on all peers. For the dedicated server use
`+coop 1 +deathmatch 0 +terrain_escape 1 +map giant_duel`.

* 9 selects the grapple. Hold fire on any ledge, mast, chained platform or
  either mech. Near a ledge the hook lifts the player over its lip. The hook
  also catches the body behind a repair cross or a powerup that is aimed at.
* Three beacons, one on each main level, call Santa. Stand by one to light it.
  `duel_wait_beacons 0` or `giant_summon` skips them, and he comes by himself
  after two minutes. He digs for six seconds before the hatch breaks.
* Both mechs are solid to players, who can stand on heads and shoulders and are
  carried along. Letting go of a hook beside a mech climbs its nearest edge, or
  hops clear. Shots and monsters pass through the bodies.
* Every spawn carries all weapons. Ammunition runs out and comes from the crates.
  After the chainsaw lands, the next pair of sockets opens: knees, arms,
  shoulders, then chest and back. That part of the Titan glows orange. The
  window is 18 seconds alone, 14 for two players and 11 for more. Damage carries
  over between swings.
* Each counterattack breaks a part of Santa: chainsaw, shoulders or boiler.
  Hang or stand beside its cross for 1.6 player-seconds. He strikes as soon as
  he is repaired, or damaged after a wait (14, 9 or 5 seconds by player count).
  A repair while the sockets are open extends the window. Two faults stop his
  swings until one is repaired. F2 restarts the trial.
* The Titan's beam and rockets go for a spot marked 1.6 seconds ahead. Its thorn
  pods follow one player each, turn slowly and can be shot down. Walls, pillars
  and the mechs' bodies stop all three.
* Quad Damage rides the Titan's shoulder after the first counterattack, and the
  pentagram sits on Santa's head while he is stalled. Ledges hold ammunition,
  health and armour. The platform hanging in the middle holds a megahealth.

Settings, all on the server:

| cvar | default | effect |
| --- | --- | --- |
| `duel_health` | 0.8 | socket health multiplier |
| `duel_player_scale` | 0.65 | socket health added for each player past the first |
| `duel_open` | 0 | seconds the sockets stay open, 0 for the times above |
| `duel_damage` | 1 | damage of the beam, rockets and pods |
| `duel_enemies` | 1 | how many monsters the director keeps alive |
| `duel_cull` | 5 | seconds a monster may be out of reach before it is removed |
| `duel_grapple_pull` | 1.35 | grapple pull, times `workshop_grapple_pull` |
| `duel_grapple_reach` | 1.5 | grapple range, times `workshop_grapple_range` |

Socket health follows players who join or leave. The director spawns near a
player and on that player's level, adds tougher types with each broken pair, and
eases off while sockets are open. `duel_trace 1` logs every removal.

The local Vulkan tests use scripted positioning and aiming. Run
`nix develop -c bash tests/duel-solo.sh` for beacons, pickups,
sockets, stall, repair, raid, cleanup and victory. It uses god mode and
accelerates waits. `tests/duel-climb.sh` climbs between every pair of levels and
repairs Santa on a real hook. `tests/duel-solid.sh` stands on, rides and hooks
the mechs. `tests/duel-shots.sh` takes hits, shoots a pod and runs rockets down. `tests/duel-film.sh` records the set pieces.
`nix develop -c bash tests/duel-loopback.sh` checks two independent
shooters, a shared raid, repair and a forced finish on both clients.

### Duel arena sources

`tools/giant/duel_arena.py` builds the cave, its ledges and cover,
`duel_textures.py` the rock, temple and workshop textures, and `duel_sky.py` two
skyboxes: `cavern` for the fight and the credits, `inners` for the reveal under
the clouds. `build_rig.py --duel --map` rebuilds these in seconds without baking
the mechs. Lighting comes from the pinned ericw-tools in `ericw-tools.nix`.

### Duel art sources

The duel launcher needs NumPy, Pillow and SciPy through uv. Both models are posed
offline. The engine plays standard MDL frame sequences. It interpolates
vertices linearly between keys, so a fast rotation can still compress a
part between two rigid poses. The original Glacier and rig models are separate.

* `tools/giant/foundry.py` builds Santa from 14 independent pieces with
  planted boots during attacks. Three fourteen-key saw passes (double cut,
  rising cut and low sweep) share nine idle and five hit keys. The ogre sound
  remains. No ogre mesh or pose data is used.
* `tools/giant/rigid_titan.py` separates the original Titan by face, caps
  each connected cut rim separately and fits rigid transforms to nine
  sections. The greaves pivot about the ankles during attacks. The shoulder
  and hand sections follow the source rig's punch and hit tracks.
* `tools/giant/duel_models.py` writes the MDLs and textures. The damageable
  sockets have separate closed and open shutter poses and throw off the
  same individual plates on breakage. Whole limbs stay attached. The Titan is
  drawn in five groups, four with a second orange skin, and Santa as a body and
  four parts that each have a wrecked twin. Duel_Pieces keeps them in step.
* `tools/giant/duel_solids.py` cuts each casting into convex hulls and stores its
  transform per pose. `Quake/titan_solid.inc` moves the hulls on the server.
  Client prediction is off beside a mech.
* `tools/giant/duel_glb.py` exports the same keys as named rigid objects
  and clips in `run/id1/progs/titan/{santa,duel}.glb`. Blender imports
  these for inspection and editing. Rebuilding overwrites the exports.
  Save edits elsewhere. The Python bake remains the source of truth.
  Each bake checks the fitted rigid transforms against the key poses.

After each counter, the server rotates both roots 20 degrees around the
arena over 1.8 seconds. The twelve sidestep keys compensate for the
1440-unit radius so the supporting boot stays planted. The GLBs contain
the local step only. A stall delays the step until repair. Exposure windows
stay stationary. The attack cycle advances independently of socket damage.

The upper-arm and forearm direction tracks in tools/giant/duel_motion.json
come from UnarmedAttackR1, UnarmedAttackR2, UnarmedAttackR3 and UnarmedGetHitF1 in Explosive LLC's
[RPG Animations GLB FREE](https://store.godotengine.org/asset/explosive-llc/rpg-character-animations-pack-free/).
Include [the MIT notice](../tools/giant/duel_motion.LICENSE) with derived builds.
To resample from the original Unarmed.glb, use
`uv run --no-project --with numpy --with pillow python tools/giant/sample_duel.py /path/to/Unarmed.glb`.
The baked poses keep the target's bind twist and use authored torso movement.

### Ranged attack art preview

For all three previews, leave a knee intact and leave two parts of Santa broken.
The Titan aims during knee exposure and cycles attacks while Santa is
stalled. Arm and back exposures keep the original stationary targets.
The lock picks a living player in rotation and remembers their position
at the start of the turn. Dodge sideways to see the shot pass. These
effects cannot hurt players, collide with cover or chase a moving player.

* The crown projects twin lightning beams. The right hand fires eight
  finned rockets. The left releases eight violet pods on curling paths.
* The three GLB clips show the same windup and recoil at a sample heading.
  The MDL contains thirteen headings at 30 degree intervals. Only the upper
  castings traverse. The server can unwind a turn interrupted by repair
  before the next sidestep.
* The server uses a six-second timeline in Quake/titan_barrage.inc.
  Duel_AimFrame selects the heading and pose. Duel_FireFX samples the
  moving eye and palm vertices after Giant_UpdateWorld. The contracting
  dial runs from 1.0 to 2.6 seconds, then the beam lasts 1.2 seconds or
  missiles launch in turn. Duel_FlyShots steers them. Only the first bank's
  attacks turn the body, so that the later sockets hold still.
* Quake/cl_tent.c scales the two boss beam channels. TE_EXPLOSION2 with an empty
  colour range asks for a mech-sized blast, smoke or dust (Quake/r_part.c).
  Ordinary rockets keep the standard explosion. Tune shard count in Duel_Burst and shard size in
  tools/giant/duel_models.py.
