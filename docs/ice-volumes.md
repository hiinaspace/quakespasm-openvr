# Ice volumes · visual review

Review packet on natto in /home/s/.codex/visualizations/2026/12/17/01a282f0-721f-7752-81b1-c9788238e390/ice-volumes. source.png is seed 63 at setpos 229 1584 -166 15 -90 0, r_terrain_style 0, r_terrain_smooth 0, r_terrain_lamp 610, r_terrain_lamp_strength .83, r_terrain_ambient .44. Generated hash 8dfa3a6f140ad855. blocks.png and glass.png are ImageGen paintovers of that same frame. Keep the engine's tunnel and near pillar. The new silhouettes, highlights and distant warm light are illustrative.

## Material hypothesis

In LibreGloom frost.py the high-contrast stratum coordinate includes Y + X. When terrain.frag swaps dominant projection axes, that diagonal turns a corner. Separate a low-contrast, mostly isotropic grain tile from the strata. Derive one slowly warped height in world XYZ, reuse the Expedition shader's fold, and put a small group of closely spaced milky bands at select heights. Let rare, bounded cross joints offset that height. Compare the existing tunnel and lift views with identical smooth normals and Wind crust snow.

Prim theater-rock 5c1e883, worlds/grown-theater/build_theater_r3.py and paris_blocks.py, uses several scales of interlocking oblique blocks anchored to a solid host. Borrow a large joint family and a secondary angled cut per formation. Keep the host behind crevices. In the 16-unit UTW field, block out a few 6–14-cell faces with 2–4-cell offsets. Leave fine chipping to shading. Prim's static baked maps would need rebuilding after each dig.

Use the first concept for opaque host ice. Place the glass treatment in broad coherent lenses in select exposures. Keep it opaque to avoid seeing through cover. Try a dark teal depth ramp, thin branching stress lines fixed in the lens frame, trapped bubbles and a light-dependent grazing highlight. Preserve snow on shelves. Compare an orbit, a moving light and a detached block. Glass should fade to darkness without the lamp. The tunnel must keep its readable center. No new replicated ID until an appearance test warrants one.

## Construction study

Open tools/rooms/halls.html directly. Toggle fractured margins to see the simple volumes. Vary cuts changes only the margins. Each 16-unit sample column receives a floor, roof and protected standing space from the plan. The overpass keeps two elevations at one XY and subtracts three cells of deck from the air union. The sketches have explicit paths and a hand-defined crossing. This is a study of the resulting volumes, not a general grammar. Top views use lighter shades for higher floors. The section runs north to south at the midpoint.

The browser test exercised the default plan, plain margins and 24 further seeds. Assertions check the local swept core and sample each path center every quarter cell for a floor within one cell vertically and four cells of air. No player hull, jumps, nav, collision or terrain edits have been tested here.

Earlier tests/bake-karst-slices.py sampled three LibreQuake world hulls into binary occupancy. KarstStampSlice in terrain.c reconstructed distances. Use the entry compression, offset reveals, crossfire and changes of level as references. The earlier layout-analysis corpus/MESOSCALE.md reports 128-unit typical corridor widths and substantially wider galleries. The study reserves eight cells across each route as a starting scale.

First engine experiment: build one independent Overpass fixture beside BuildViaduct in terrain_glacier.c. Emit a split, rising branch, lower dogleg and rejoin using RAir, RSlab, RWedge and RPoint. Separate required air and required support volumes from the exterior relief. RoomCore and RoomPocketCore apply XY ownership in parts of the pipeline. RoomStamp mode 2 already unions air and preserves a floor band. Inspect the actual stamp mode and anchor exclusions before replacing any code. Test a cross-section after the crew stitch. Verify routes with hull sweeps, a shot above and below the crossing, a blast through the deck and a replay hash comparison. Once verified, grow the family by varying junction order, deck orientation and side pockets before trying recursive branching. Keep existing recipes stable.
