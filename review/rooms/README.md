# Authored rooms (B1): entry point for the integrator

Header: `Quake/terrain_rooms.h`. Code: end of `Quake/terrain_glacier.c`. Nothing calls it.

    int Terrain_GenerateGlacierRoom (terrain_t *t, int kind, unsigned variant, const double at[3],
                                     const int relief[RELIEF_PARAM_COUNT], terrain_room_t *out);

- kind: TERRAIN_ROOM_FOUNDRY (holdout hall, ~1300 across, footprint radius ~1200 with its tunnels) or TERRAIN_ROOM_VIADUCT (~1440 x 800, radius ~1200).
- variant: TERRAIN_ROOM_VARIANT(turn, mirror_u, mirror_v, cover). Used offline as turn=(seed-1)&3, mirror_u=(seed>>2)&1, mirror_v=(seed>>3)&1, cover=seed.
- at: region-centred x, y of the room centre and floor z (studies used 0, 0, -200 in drgbig, 10x10x5 chunks). world = origin + size*256 + point.
- Returns 0 and leaves terrain untouched when the footprint is not inside the region by 3 cells; reject the site.
- It stamps over a region that is solid there; it is not a union with an existing cave. B2 must connect the room's tunnel ends (ROOM_PT_PARTY pocket, ROOM_PT_EXIT pocket, Foundry ROOM_PT_FRONT0/1) to its graph and place anchors from `out->point` (add +8 z).
- Foundry icicle sites: out->trap (ceiling points over each run-in). sv_mission picks its own sites today; it would need a site override.
- Offline: `tests/rooms/build.sh OUT` builds hash_probe, room_probe, room_tool (no engine; offline_shim.h stubs engine types in terrain.h). `tests/rooms/sweep.py`, `tools/rooms/make_sheet.py`.
- hashes-before.txt and hashes-after.txt: terrain hashes of recipes 7 (drgbox, drgbig), 6, 5, 4, 3 for seeds 1, 8, 20, 42, 80, before and after the change.
