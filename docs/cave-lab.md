# Expedition cave lab

Run `tests/play-lab.sh 63` or `tests/play-lab.sh 18` from a built Linux checkout with the expedition assets staged under run/id1. This launches the Vulkan desktop renderer with a private game directory, a frozen roster, no director reinforcements, god mode and noclip. The launcher compiles an enlarged, private drgbig shell with the pinned qbsp. It replaces the previous lab maps symlink in its own cache and leaves practice assets untouched. The generator builds a local snapshot before applying edits. The client validates the snapshot checksum, then replays edits as usual.

For a short comparison, start on 18. Press F2 then 1 to face the Cistern, click on the pier, then try F3 and 1. Use Tab and B to compare the larger network at F4. F1–F4 regenerate immediately and keep your seed, crew insert and light settings.

| Keys | Action |
| --- | --- |
| F1 | Previous maximum dimensions, four galleries, original shaft |
| F2 / F3 | Six galleries, 275% tunnels, 180% galleries and a 960-unit entrance radius. Counterweight Cistern or Cantilever Split. |
| F4 | Maximum dimensions and eight galleries. Keeps the chosen entrance. |
| B | Cycle through boxes and connectors, connectors alone, and off. Works in both views, even with H hiding the panel. |
| Left click / right click / C | In first person place a flare on the aimed terrain, undo the last placement, or clear them all. |
| Tab | Toggle cutaway and first-person material view |
| Mouse, wheel | Orbit with mouse look, change orbit radius with the wheel |
| [ and ] | Lower or raise the cut in 64-unit steps. Amber marks the cut edge. Floor grid spacing is 128 units, four player widths. Standing hull height is 56. |
| F | Toggle orbit about the player or the mean of the mission landmarks |
| WASD, Q/E | Fly, descend or ascend |
| 1–8 | Jump to entrance, lower gallery, upper gallery, exit, supply, approach, junction or rim. This also places the orbit focus there. |
| Up/down, left/right | Select and change a setting. A star marks a pending rebuild. |
| Enter | Regenerate. A same-seed rebuild keeps the view when the saved eye is clear of rock. Press 1 to return to the entrance. |
| L | In first person, switch between live lighting and fully lit materials without fog. The toggle leaves ambient, lamp and model settings untouched. |
| H | Hide the panel for screenshots |
| F5 / F9 | Save the displayed parameters or load them and rebuild. One slot in build-drg/cave-lab/id1/cave-preset.cfg. Copy this file elsewhere to keep several variants. |

## Reading the generator

Blue boxes show the solver's oriented room envelopes before noise, carving and decoration. Green marks entry and red marks extraction. Pink outlines the stitched template bounds. Amber lines follow the generated main tunnel spines, violet shows other edges including loops and drops, and pale yellow shows the straight links cut for a crew room and its connectivity repairs. These are construction paths. A path can end at a portal, overlap another room or pass through a later edit. They do not certify a walkable route. The overlay looks through walls and ignores the cut plane.

Tube reaches 400% nominal radius. Hall reaches 250% nominal radius and height. Entry reaches 400% for the original shaft. The Cistern and Split use absolute radii of 720–1200 so they can fit their central structures. Halls adds up to four galleries, two loop attempts and another elevation tier. Larger inputs grow the terrain grid from 5120 by 5120 to 10240 by 10240 units. Actual occupied space depends on the solver. F4 is deliberately extreme and can take tens of seconds. The frozen mission still uses the same objective chain.

The two new starts are geometry studies. Cistern has a collared ice pier and a high curved shelf. Split has a diagonal bridge above an open floor with opposing ramps. The lift, deep trench and final materials are still concept work.

Inspection lights use the gameplay flare color, intensity and falloff at full burn. They stay fixed until cleared or the map reloads. You can place as many as you like. The nearest 32 are active, reserving half of the engine light pool for other effects. Aim at terrain rather than a model. Use L to return from full lighting before judging falloff.

Hub selects the seed default, a frozen waterfall or a hanging crown. Room requests the solo layout, Bell Foundry or Split Viaduct. A room that cannot be stitched falls back to the base cave. The console prints the actual placement. Arbitrary combinations are experimental. Restart the launcher if a mission placement fails.

Style switches between Workshop, Glacier and Agartha. Models toggles the unbaked lighting preview for enemies, props and BSP ruins. Alias models accept dynamic lights. Direct brush surfaces use a cool base and a fixed short light based on view depth. This approximation does not reproduce the terrain's local flare response. Ambient and Lamp adjust the terrain. Inspect lighting in first person. The cutaway intentionally isolates the terrain mesh.

For timed practice use `tests/play-expedition.sh 63`. This now enables the accepted traversal trial by default. Set ESCAPE=0 for the old controls. The lab preset has no effect on practice or network games.

For a headless Vulkan check run `tests/cave_lab_probe.sh` with sway and ffmpeg available. It compares baseline and edited terrain hashes, decoded screenshots for flare placement and removal, and two overlay modes.
