# Pressure gallery · a swarm-first room experiment

Open tools/rooms/basin.html directly. This is a 16-unit height-field experiment independent of the live generator. Seed numbers identify these sketch variations only. The top-down view cannot represent overhangs or stacked paths. Use halls.html for the overpass section. Try removing a solid, swapping Workshop and Agartha, changing the threat, or displaying the direct fire overlay.

## Design direction from S

Build for mobile co-op against numerous fragile climbers. Existing Quake meshes, health, damage and movement are expected to change. Treat hitscan as a stress case. Do not spend the layout budget reproducing shotgun soldier engagements or sculpt the cave around ogre dimensions.

Use the expedition graph for longer connections. For the next fixture compose a brief compressed approach, a first view of a landmark across open floor, a branching ascent to an overlook, a drop with another way back, a refuge with a narrow mouth, and a continuous circulation route around the objective. An opposing wall projection can screen the mouth or expose a flank. Choose which relationship is wanted before adding detail. A cubby buys a moment to regroup but becomes dangerous when climbers reach it. An overlook previews the next space but should not give permanent protection.

The current experiment fixes those relations and varies wall noise and placement candidates. It does not generate a campaign. The next step is to vary the order and adjacency of motifs independently of the exterior. Use longer connectors to let the team regroup and choose tools between encounters. Measure actual quiet time, first warning to contact, split and rejoin time, useful dig shortcuts, and times to rescue or exit. If crawlers can follow every shortcut instantly, test a warning beat or delay the next front before lengthening rooms.

## Positive solids

Plan load-bearing props with the room. Reserve the loop, drill clearance and connectors, propose deposits, score the new space and reject blocked routes. The example proposes 112 × 144 or 144 × 112 unit solids. Prioritize distinct angles of approach and cap detours through a soft cost on the longest path. Direct fire screening is a weak tie breaker. Measure retained floor along with shelter. Compare docs/karst-cover-study.md, which measures a different quantity (shelter after a walk).

The client selects r_terrain_style locally. Keep physical shape, support and damage server-authoritative. Generate a shared anchor, footprint, top and interaction class first. Suitable terrain masses can be stamped into the editable field. Use a server entity with collision for a breakable named object, with a common visible fallback when the client lacks the art. Give each mass compatible crate-stack or plinth dressing. Decorative ribbons, runes, candle clusters and chips stay cosmetic. Avoid letting a toggle remove visible cover. Recheck support after an edit, clear unsupported overlays, update navigation, and test two differently themed clients on the same replay.

## Probe and limits

Browser check on seeds 63–74 and zero through three solids (48 cases). All passed the sampled party loop, links from the entry to exit, drill, overlook and pocket with both footprint sizes, and three finite crawler paths. Also exercised a click breach and restore, the overlay and theme switch. Seed 63, two solids, 3255 matched floor cells. East-source visible count went from 2793 to 2078. Walkable count went from 3453 to 3255. Three distinct 45-degree arrival sectors remained at a 160-unit radius. No prediction of combat balance follows from this alone.

The path probe sums lateral movement and vertical travel over step faces, with diagonals on flat ground. It is a point estimate, with no wall traverse, ceiling, clearance, group congestion, jumping or attack model. The walking probes use 3×3 and 5×5 clearance and single-cell step links. The visibility probe samples eye rays against solid columns. Sector count can be inflated by close paths straddling a bin boundary. Check sustained angular separation, shared final path length and warning time in the next pass.

Next gate: in a standalone engine fixture, run Quake/sv_terrain.c's surface navigation (terrain_crawler_nav 2) before and after digging under a prop. The director already has HAB_CRAWL. Test converging wall and ceiling approaches, a player retreat loop and a co-op revive, with deliberate gaps between waves. Compare a single swarm front against staggered multi-front pressure. Only then vary room scale or build a new enemy population. No runtime, map distribution, balance or default settings changed.
