/*
 * Where the Drill Holdout's drill stands on recipe 7, ported from sv_terrain.c (KarstFloor, KarstFullGround,
 * KarstStartLevel, KarstVaultSpawnSites, KarstVaultEncounterSpot, and the two placements the roster makes first:
 * i = 0 the lower target, i = 1 the upper target, which Holdout_Activated turns into the drill). Same arithmetic,
 * cvars at their defaults (terrain_start_clear 1400, terrain_karst_roster 14, glacier route class 0).
 * Included by room_tool.c, which owns T, NAV, NX/NY and Terrain_NavFlood scratch.
 */
#include <stdbool.h>

typedef float vec3_t_[3];

static bool BsFloor (const int point[3], bool actor, float out[3])
{
	const terrain_t *t = T;
	const float		 mins[3] = {actor ? -32.0f : -16.0f, actor ? -32.0f : -16.0f, -24.0f}, maxs[3] = {actor ? 32.0f : 16.0f, actor ? 32.0f : 16.0f, 64.0f};
	const float		 from[3] = {(float)(t->origin[0] + point[0]), (float)(t->origin[1] + point[1]), (float)(t->origin[2] + point[2] + 58)};
	const float		 end[3] = {from[0], from[1], from[2] - 96};
	terrain_hit_t	 hit;
	if (!Terrain_TraceBox (t, from, mins, maxs, end, &hit) || hit.startsolid || hit.normal[2] < 0.75f)
		return false;
	memcpy (out, from, 12);
	out[2] -= 96 * hit.fraction - 2;
	return !Terrain_BoxOverlaps (t, out, mins, maxs);
}
static bool BsGround (const int center[3], int dx, int dy, bool actor, float out[3])
{
	const int local[] = {center[0] + dx, center[1] + dy, center[2]};
	int		  point[3];
	Terrain_KarstSlicesPoint (T, local, point);
	return BsFloor (point, actor, out);
}

typedef struct
{
	float	 origin[3];
	bool	 ground_route;
	unsigned tie;
	int		 level;
} bs_spot_t;
#define BS_SPOTS 1024

static float		  bs_start[3];
static const uint16_t *bs_from_start;
static bool			  bs_start_known;

static int BsStartLevel (const float spot[3])
{
	if (!bs_start_known)
		return 0;
	const float d[3] = {spot[0] - bs_start[0], spot[1] - bs_start[1], spot[2] - bs_start[2]};
	if (sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) < 960.0f)
		return 2;
	const float	  eye[3] = {bs_start[0], bs_start[1], bs_start[2] + 40.0f}, pt[3] = {spot[0], spot[1], spot[2] + 24.0f}, zero[3] = {0, 0, 0};
	terrain_hit_t hit;
	if (!Terrain_TraceBox (T, eye, zero, zero, pt, &hit))
		return 2;
	if (bs_from_start)
	{
		const float feet[3] = {spot[0], spot[1], spot[2] - 16.0f};
		const int	cell = Terrain_NavFindStand (&NAV, 0, feet, 1, 2);
		if (cell >= 0 && bs_from_start[cell] != TERRAIN_NAV_FAR && (float)bs_from_start[cell] * 16.0f < 1400.0f)
			return 1;
	}
	return 0;
}

static int BsSites (const int center[3], const float start[3], const uint16_t *dist, bs_spot_t sites[BS_SPOTS])
{
	static const int heights[] = {-20, 0, 72, 128, 176, 216};
	int				 count = 0;
	for (int y = -384; y <= 384; y += 48)
		for (int x = -384; x <= 384; x += 48)
		{
			if (x * x + y * y > 384 * 384)
				continue;
			float last_z = -65536.0f;
			for (size_t k = 0; k < sizeof (heights) / sizeof (*heights); ++k)
			{
				const int local[] = {center[0], center[1], center[2] + heights[k]};
				float	  spot[3];
				if (!BsGround (local, x, y, true, spot) || fabsf (spot[2] - last_z) < 32.0f)
					continue;
				last_z = spot[2];
				const float dx = spot[0] - start[0], dy = spot[1] - start[1];
				if (dx * dx + dy * dy < 640.0f * 640.0f)
					continue;
				const float feet[3] = {spot[0], spot[1], spot[2] - 16.0f};
				const int	cell = Terrain_NavFindStand (&NAV, 0, feet, 1, 2);
				bs_spot_t  *site = &sites[count++];
				memcpy (site->origin, spot, 12);
				site->ground_route = cell >= 0 && dist[cell] != TERRAIN_NAV_FAR;
				site->level = BsStartLevel (spot);
				site->tie = (unsigned)(x + 400) * 2654435761u ^ (unsigned)(y + 400) * 40503u ^ (unsigned)k * 65599u;
				if (count == BS_SPOTS)
					return count;
			}
		}
	return count;
}

static bool BsEncounter (const bs_spot_t *sites, int n, float occupied[][3], int occ, unsigned salt, int level, float out[3])
{
	int best = -1;
	for (int i = 0; i < n; ++i)
	{
		const bs_spot_t *s = &sites[i];
		if (!s->ground_route || s->level > level)
			continue;
		int spacing = 320 * 320;
		for (int j = 0; j < occ; ++j)
		{
			const float d[3] = {s->origin[0] - occupied[j][0], s->origin[1] - occupied[j][1], s->origin[2] - occupied[j][2]};
			const int	sq = (int)(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
			spacing = sq < spacing ? sq : spacing;
		}
		if (spacing < 72 * 72)
			continue;
		const unsigned tie = s->tie ^ salt;
		const int	   score = spacing + (int)((tie ^ (tie >> 13)) & 2047);
		if (score > best)
		{
			memcpy (out, s->origin, 12);
			best = score;
		}
	}
	return best >= 0;
}

// The drill's floor point in region-centred coordinates, or 0 when the roster would not fit (the game errors out then).
// Needs T generated and NAV built.
static int BaselineDrill (terrain_karst_layout_t *layout_out, double drill[3])
{
	terrain_karst_layout_t layout;
	Terrain_KarstGlacierLayout (T, KARST_FULL_ALL, &layout);
	if (layout_out)
		*layout_out = layout;
	static bs_spot_t sites[3][BS_SPOTS];
	int				 counts[3];
	int				 p[3], entry[3];
	Terrain_KarstSlicesPoint (T, layout.point[KARST_APPROACH], p);
	Terrain_KarstSlicesPoint (T, layout.point[KARST_START], entry);
	const float hub[3] = {(float)(T->origin[0] + p[0]), (float)(T->origin[1] + p[1]), (float)(T->origin[2] + p[2] + 8)};
	const float start[3] = {(float)(T->origin[0] + entry[0]), (float)(T->origin[1] + entry[1]), (float)(T->origin[2] + entry[2])};
	const int	hub_cell = Terrain_NavFindStand (&NAV, 0, hub, 1, 1);
	if (hub_cell < 0)
		return 0;
	uint16_t *dist = (uint16_t *)malloc ((size_t)NAV.count * sizeof (*dist)), *from_start = (uint16_t *)malloc ((size_t)NAV.count * sizeof (*from_start));
	Terrain_NavFlood (&NAV, 0, &hub_cell, 1, dist);
	memcpy (bs_start, start, 12);
	bs_start_known = true;
	const int start_cell = Terrain_NavFindStand (&NAV, 0, start, 1, 2);
	bs_from_start = NULL;
	if (start_cell >= 0)
	{
		Terrain_NavFlood (&NAV, 0, &start_cell, 1, from_start);
		bs_from_start = from_start;
	}
	static const int galleries[] = {KARST_LOWER, KARST_UPPER, KARST_JUNCTION};
	for (int room = 0; room < 3; ++room)
		counts[room] = BsSites (layout.point[galleries[room]], start, dist, sites[room]);
	float	 occupied[4][3];
	int		 emitted = 0, ok = 1;
	float	 spot[3] = {0};
	for (int i = 0; i < 2 && ok; ++i)
	{
		const int	 room = i % 3;
		const unsigned salt = T->seed * 1812433253u + (unsigned)i * 2246822519u;
		int			 found = 0;
		for (int level = 0; level < 3 && !found; ++level)
			found = BsEncounter (sites[room], counts[room], occupied, emitted, salt, level, spot);
		if (!found)
		{
			ok = 0;
			break;
		}
		memcpy (occupied[emitted++], spot, 12);
	}
	free (dist);
	free (from_start);
	bs_from_start = NULL;
	if (!ok)
		return 0;
	// the upper target stands at spot; the drill is at its feet (a hell knight's box starts 24 below its origin)
	drill[0] = spot[0] - CEN[0], drill[1] = spot[1] - CEN[1], drill[2] = spot[2] - 24 - CEN[2];
	return 1;
}
