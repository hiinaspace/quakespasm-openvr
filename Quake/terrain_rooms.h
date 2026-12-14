/*
 * Authored glacier rooms (terrain_glacier.c): two isolated templates, reached only through
 * Terrain_GenerateGlacierRoom. Nothing selects them by default; no mission, hub or recipe dispatch calls them.
 *
 * This file is distributed under the same terms as the rest of the engine (GPL-2.0-or-later).
 */
#ifndef TERRAIN_ROOMS_H
#define TERRAIN_ROOMS_H

#include "terrain.h"

enum
{
	TERRAIN_ROOM_NONE,
	TERRAIN_ROOM_FOUNDRY, // Bell Foundry: a holdout hall, about 1300 across
	TERRAIN_ROOM_VIADUCT, // Split Viaduct: a survey hall, about 1440 x 800
	TERRAIN_ROOM_KINDS
};

// Variant bits: bits 0-1 quarter turns, bit 2 mirror along the room's long axis (u), bit 3 mirror across it (v).
// The remaining bits (variant >> 4) seed cover placement inside the reserved pockets. Identity and sightlines
// do not change with the variant.
#define TERRAIN_ROOM_VARIANT(turn, mirror_u, mirror_v, cover) ((unsigned)((turn) & 3) | ((mirror_u) ? 4u : 0u) | ((mirror_v) ? 8u : 0u) | ((unsigned)(cover) << 4))

// Named points. All coordinates are region-centred Quake units, the frame of Terrain_KarstGlacierLayout's anchors:
// world = terrain->origin + terrain->size * TERRAIN_CHUNK_UNITS / 2 + point. z is the standing floor (add 8 for an
// anchor, as the layout does).
enum
{
	ROOM_PT_PARTY,	   // where the party arrives (Foundry: rear shelf; Viaduct: west landing)
	ROOM_PT_OBJECTIVE, // Foundry: the drill; Viaduct: the common landing's centre
	ROOM_PT_EXIT,	   // extraction beacon (the pocket at the end of the exit tunnel)
	ROOM_PT_FRONT0,	   // Foundry: enemy spawn pocket of entry mouth 0 (hidden behind its bend)
	ROOM_PT_FRONT1,	   // Foundry: pocket of mouth 1. Viaduct: unused
	ROOM_PT_MOUTH0,	   // where mouth 0 opens into the hall (Viaduct: the high rail's west foot)
	ROOM_PT_MOUTH1,	   // Foundry: mouth 1 (Viaduct: the trench's west entrance)
	ROOM_PT_SHELF,	   // Foundry: centre of the rear shelf top. Viaduct: the rail's midpoint
	ROOM_PT_SHELF_EXIT0, // Foundry: foot of shelf ramp 0. Viaduct: foot of crossover 0 in the trench
	ROOM_PT_SHELF_EXIT1, // Foundry: foot of shelf ramp 1. Viaduct: foot of crossover 1
	ROOM_PT_COVER0,	   // cover island / pocket centres (up to 4)
	ROOM_PT_COVER1,
	ROOM_PT_COVER2,
	ROOM_PT_COVER3,
	ROOM_PT_COUNT
};

#define TERRAIN_ROOM_MAX_TRAPS 8

typedef struct terrain_room_s
{
	int		kind;
	unsigned variant;
	double	at[3];		  // floor origin passed in
	double	radius;		  // footprint circle about at[0], at[1]
	double	bounds[6];	  // minx miny minz maxx maxy maxz
	double	point[ROOM_PT_COUNT][3];
	int		have_point[ROOM_PT_COUNT];
	double	clear_radius; // Foundry: flat open floor kept around the objective
	int		num_traps;	  // Foundry: ceiling points over the two visible run-ins (icicle sites); z is the ceiling there
	double	trap[TERRAIN_ROOM_MAX_TRAPS][3];
	double	rail_z, trench_z, pit_z; // Viaduct levels, relative to at[2]
} terrain_room_t;

// Carves the room into a region that is solid there (a fresh region, or one whose room-sized part is to be
// replaced: the template's field overwrites every sample it reaches, it is not a union with what was there).
// at: region-centred x, y of the room's centre and the floor z. relief: as Terrain_GenerateKarstGlacier (NULL: defaults).
// Returns 1 when written. Returns 0, leaving the terrain untouched, when the footprint does not fit the region
// (reject the site) or the kind is unknown. out may be NULL. Deterministic for equal arguments on every peer.
int Terrain_GenerateGlacierRoom (terrain_t *t, int kind, unsigned variant, const double at[3], const int relief[RELIEF_PARAM_COUNT], terrain_room_t *out);

#endif
