# Expedition cave lab

Run `tests/play-lab.sh 63` or `tests/play-lab.sh 18` from a built Linux checkout with the expedition assets staged under run/id1. This launches the Vulkan desktop renderer with a private game directory, a frozen roster, no director reinforcements, god mode and noclip. The lab uses the real Vaults map and rebuilds both copies of its terrain. It does not measure mission times.

| Keys | Action |
| --- | --- |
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

Start with Tube at 125%, Hall at 120% and Entry at 150%. Try each separately to isolate its effect. Tube scales the nominal tunnel radius. Hall scales gallery radius and height. Entry scales the starting room. The layout solver can move other rooms. Percentages describe inputs, not guaranteed clear widths. The authored room insert keeps its own dimensions.

Hub selects the seed default, a frozen waterfall or a hanging crown. Room requests the solo layout, Bell Foundry or Split Viaduct. A room that cannot be stitched falls back to the base cave. The console prints the actual placement. Arbitrary combinations are experimental. Restart the launcher if a mission placement fails.

Style switches between Workshop, Glacier and Agartha. Models toggles the unbaked lighting preview for enemies, props and BSP ruins. Alias models accept dynamic lights. Direct brush surfaces use a cool base and a fixed short light based on view depth. This approximation does not reproduce the terrain's local flare response. Ambient and Lamp adjust the terrain. Inspect lighting in first person. The cutaway intentionally isolates the terrain mesh.

For timed practice use `tests/play-expedition.sh 63`. This now enables the accepted traversal trial by default. Set ESCAPE=0 for the old controls. The lab preset has no effect on practice or network games.
