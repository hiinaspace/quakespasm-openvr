/*
 * Offline study tool for the authored rooms (B1): metrics and ray-marched views, no engine needed.
 *
 *   room_tool metrics foundry|viaduct|base SEED VARIANT [DX DY DZ]
 *   room_tool render  foundry|viaduct OUTDIR [VARIANT]
 *   room_tool plan    foundry|viaduct|base SEED VARIANT OUT.ppm [W]       (thumbnail plan)
 *   room_tool baseview SEED OUTDIR DX DY DZ                                (plan + one eye view of an existing site)
 *
 * "base" is recipe 7 in the drgbig shell with the drill at (DX, DY, DZ) (region-centred, from the engine log).
 * Rooms are generated into a fresh drgbig-sized region (10 x 10 x 5 chunks) with the floor at z -200.
 */
#include "terrain_rooms.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SPHERE 700.0f
#define EYE	   46.0f

static const int32_t SIZE[3] = {10, 10, 5};
static terrain_t	*T;
static double		 CEN[3]; // world position of the region centre

static double Now (void)
{
	struct timespec ts;
	clock_gettime (CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec * 1e-6;
}

/* ---- the local frame of a variant (mirrors RxPt in terrain_glacier.c) ---- */
typedef struct
{
	double rc, rs;
	int	   mu, mv;
	double z0;
} frame_t;
static frame_t Frame (unsigned variant, double z0)
{
	static const int rc[4] = {1, 0, -1, 0}, rs[4] = {0, 1, 0, -1};
	frame_t			 f = {rc[variant & 3], rs[variant & 3], (variant & 4) ? -1 : 1, (variant & 8) ? -1 : 1, z0};
	return f;
}
static void FPt (const frame_t *f, double u, double v, double z, float out[3]) // region-centred -> world
{
	u *= f->mu, v *= f->mv;
	out[0] = (float)(CEN[0] + u * f->rc - v * f->rs);
	out[1] = (float)(CEN[1] + u * f->rs + v * f->rc);
	out[2] = (float)(CEN[2] + f->z0 + z);
}
static void FVec (const frame_t *f, double u, double v, double out[2])
{
	u *= f->mu, v *= f->mv;
	out[0] = u * f->rc - v * f->rs;
	out[1] = u * f->rs + v * f->rc;
}

static void ToWorld (const double p[3], float out[3])
{
	for (int i = 0; i < 3; ++i)
		out[i] = (float)(CEN[i] + p[i]);
}

/* ---- terrain access ---- */
static int Open (const float p[3])
{
	return Terrain_SampleWorld (T, p) > 0.5f;
}
static int Los (const float a[3], const float b[3])
{
	const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
	const float len = sqrtf (dx * dx + dy * dy + dz * dz);
	const int	n = (int)(len / 6.0f) + 1;
	for (int i = 1; i < n; ++i)
	{
		const float f = (float)i / n, p[3] = {a[0] + dx * f, a[1] + dy * f, a[2] + dz * f};
		if (!Open (p))
			return 0;
	}
	return 1;
}

/* ---- nav helpers ---- */
static terrain_nav_t NAV;
static uint16_t		*DIST;
static int			 NX, NY, NZ;

static int CellOf (int x, int y, int z)
{
	if (x < 0 || y < 0 || z < 0 || x >= NX || y >= NY || z >= NZ)
		return -1;
	return x + NX * (y + NY * z);
}
static void CellXYZ (int c, int *x, int *y, int *z)
{
	*x = c % NX, *y = (c / NX) % NY, *z = c / (NX * NY);
}
static int StandAt (const float feet[3])
{
	return Terrain_NavFindStand (&NAV, 0, feet, 3, 3);
}
static int IsStand (int c)
{
	return c >= 0 && (NAV.flags[c] & (TERRAIN_NAV_STAND << 0));
}
static int WideAt (int c) // a 5 x 5 block of stand cells round it, within a level: a 128-wide way
{
	int x, y, z;
	CellXYZ (c, &x, &y, &z);
	for (int dy = -2; dy <= 2; ++dy)
		for (int dx = -2; dx <= 2; ++dx)
		{
			int ok = 0;
			for (int dz = -1; dz <= 1 && !ok; ++dz)
				ok = IsStand (CellOf (x + dx, y + dy, z + dz));
			if (!ok)
				return 0;
		}
	return 1;
}
static void Centre (int c, float out[3])
{
	Terrain_NavCellCenter (&NAV, c, out);
}
static double PathLen (int from, int to) // walking length along the flood field to `to`; -1 if unreachable
{
	Terrain_NavFlood (&NAV, 0, &to, 1, DIST);
	if (from < 0 || to < 0 || DIST[from] == TERRAIN_NAV_FAR)
		return -1;
	double len = 0;
	int	   c = from;
	for (int guard = 0; guard < 20000 && c != to; ++guard)
	{
		const int n = Terrain_NavNext (&NAV, 0, DIST, c);
		if (n < 0)
			return -1;
		float a[3], b[3];
		Centre (c, a);
		Centre (n, b);
		len += sqrt ((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
		c = n;
	}
	return c == to ? len : -1;
}
#include "baseline_site.h"

static void BlockDisc (const float centre[2], float r, int on)
{
	for (int c = 0; c < NAV.count; ++c)
	{
		int x, y, z;
		CellXYZ (c, &x, &y, &z);
		const float px = NAV.origin[0] + (x + 0.5f) * TERRAIN_NAV_CELL, py = NAV.origin[1] + (y + 0.5f) * TERRAIN_NAV_CELL;
		if ((px - centre[0]) * (px - centre[0]) + (py - centre[1]) * (py - centre[1]) <= r * r)
			Terrain_NavSetBlocked (&NAV, c, on);
	}
	Terrain_NavRefreshAll (&NAV, T);
}
static void BlockSector (const float drill[2], float a0, float a1, float r0, float r1, int on)
{
	for (int c = 0; c < NAV.count; ++c)
	{
		int x, y, z;
		CellXYZ (c, &x, &y, &z);
		const float dx = NAV.origin[0] + (x + 0.5f) * TERRAIN_NAV_CELL - drill[0], dy = NAV.origin[1] + (y + 0.5f) * TERRAIN_NAV_CELL - drill[1];
		const float r = sqrtf (dx * dx + dy * dy);
		if (r < r0 || r > r1)
			continue;
		float a = atan2f (dy, dx) * 57.29578f - a0;
		a -= 360.0f * floorf (a / 360.0f);
		if (a <= a1 - a0)
			Terrain_NavSetBlocked (&NAV, c, on);
	}
	Terrain_NavRefreshAll (&NAV, T);
}

typedef struct
{
	int	   cells;	   // reachable stand cells inside the sphere
	double area_k;	   // thousands of square units
	double ring_deg;   // azimuth covered by reachable, 128-wide floor 220..520 from the drill
	double ring_any;   // the same without the width test
	double drop_max;   // drill floor minus the lowest reachable floor in the sphere
	double rise_max;   // highest reachable floor in the sphere minus the drill floor
	int	   low_cells;  // reachable cells 48+ below the drill's floor
	int	   high_cells; // 48+ above
	double see_frac;   // reachable sphere cells with a line to the drill (eye to chest)
	int	   n_see;
} hold_t;

// Everything reachable from the drill's cell, measured inside the 3D sphere.
static hold_t Hold (int drill_cell, const float drill[3], int with_los)
{
	hold_t h;
	memset (&h, 0, sizeof (h));
	Terrain_NavFlood (&NAV, 0, &drill_cell, 1, DIST);
	float dc[3];
	Centre (drill_cell, dc);
	int	  bins_w[72] = {0}, bins_a[72] = {0};
	float lo = 1e9f, hi = -1e9f;
	int	  los_n = 0, los_hit = 0, k = 0;
	for (int c = 0; c < NAV.count; ++c)
	{
		if (!IsStand (c) || DIST[c] == TERRAIN_NAV_FAR)
			continue;
		float p[3];
		Centre (c, p);
		const float dx = p[0] - dc[0], dy = p[1] - dc[1], dz = p[2] - dc[2];
		if (dx * dx + dy * dy + dz * dz > SPHERE * SPHERE)
			continue;
		h.cells++;
		lo = fminf (lo, p[2]), hi = fmaxf (hi, p[2]);
		if (dz < -48)
			h.low_cells++;
		if (dz > 48)
			h.high_cells++;
		const float r = sqrtf (dx * dx + dy * dy);
		if (r >= 220 && r <= 520 && fabsf (dz) < 40)
		{
			int b = (int)(((atan2f (dy, dx) * 57.29578f) + 180.0f) / 5.0f) % 72;
			bins_a[b] = 1;
			if (WideAt (c))
				bins_w[b] = 1;
		}
		if (with_los && (k++ % 3) == 0)
		{
			const float a[3] = {p[0], p[1], p[2] - 16 + EYE}, b[3] = {drill[0], drill[1], drill[2] + 40};
			los_n++;
			los_hit += Los (a, b);
		}
	}
	for (int i = 0; i < 72; ++i)
		h.ring_deg += bins_w[i] * 5.0, h.ring_any += bins_a[i] * 5.0;
	h.area_k = h.cells * 1024.0 / 1000.0;
	h.drop_max = h.cells ? dc[2] - lo : 0;
	h.rise_max = h.cells ? hi - dc[2] : 0;
	h.n_see = los_n;
	h.see_frac = los_n ? (double)los_hit / los_n : 0;
	return h;
}

static void PrintHold (const char *key, const hold_t *h)
{
	printf (
		"\"%s\":{\"cells\":%d,\"area_k\":%.1f,\"ring_wide\":%.0f,\"ring_any\":%.0f,\"drop_max\":%.0f,\"rise_max\":%.0f,\"low_cells\":%d,\"high_cells\":%d,\"see\":%.3f}",
		key, h->cells, h->area_k, h->ring_deg, h->ring_any, h->drop_max, h->rise_max, h->low_cells, h->high_cells, h->see_frac);
}

/* ---- terrain generation ---- */
static terrain_room_t ROOM;
static double		  GEN_MS;

static void Generate (const char *what, unsigned seed, unsigned variant)
{
	int32_t origin[3];
	for (int i = 0; i < 3; ++i)
		origin[i] = -SIZE[i] * TERRAIN_CHUNK_UNITS / 2, CEN[i] = 0;
	T = Terrain_Create (origin, SIZE, seed);
	const double t0 = Now ();
	if (!strcmp (what, "base"))
		Terrain_GenerateKarstGlacier (T, terrain_relief_defaults, KARST_FULL_ALL);
	else
	{
		const double at[3] = {0, 0, -200};
		if (!Terrain_GenerateGlacierRoom (T, !strcmp (what, "foundry") ? TERRAIN_ROOM_FOUNDRY : TERRAIN_ROOM_VIADUCT, variant, at, NULL, &ROOM))
		{
			fprintf (stderr, "room did not fit\n");
			exit (3);
		}
	}
	GEN_MS = Now () - t0;
}
static void NavBuild (double *ms)
{
	const double t0 = Now ();
	Terrain_NavInit (&NAV, T);
	Terrain_NavRefreshAll (&NAV, T);
	NX = NAV.dim[0], NY = NAV.dim[1], NZ = NAV.dim[2];
	DIST = (uint16_t *)malloc ((size_t)NAV.count * sizeof (uint16_t));
	*ms = Now () - t0;
}
static int ChunksUsed (void)
{
	int n = 0;
	for (int i = 0; i < T->size[0] * T->size[1] * T->size[2]; ++i)
		n += T->chunks[i].sdf != NULL;
	return n;
}

/* ---- the metrics ---- */
static void SectorSweep (int drill_cell, const float drill[3], double base_cells, const char *key)
{
	// the worst single 45-degree sector of the ring 330..650 round the drill, blocked in turn
	double worst = 1e9, sum = 0, ring_worst = 1e9;
	for (int s = 0; s < 8; ++s)
	{
		const float a0 = -180.0f + 45.0f * s, a1 = a0 + 45.0f, c2[2] = {drill[0], drill[1]};
		BlockSector (c2, a0, a1, 330, 650, 1);
		const hold_t h = Hold (drill_cell, drill, 0);
		BlockSector (c2, a0, a1, 330, 650, 0);
		const double ratio = base_cells > 0 ? h.cells / base_cells : 0;
		worst = fmin (worst, ratio), sum += ratio, ring_worst = fmin (ring_worst, h.ring_deg);
	}
	printf ("\"%s\":{\"worst_ratio\":%.3f,\"mean_ratio\":%.3f,\"worst_ring_wide\":%.0f}", key, worst, sum / 8, ring_worst);
}

static void MetricsFoundry (unsigned variant)
{
	const frame_t f = Frame (variant, -200);
	NavBuild (&(double){0});
	float drill[3], party[3], exitp[3], front[2][3], mouth[2][3], shelf[3];
	ToWorld (ROOM.point[ROOM_PT_OBJECTIVE], drill);
	ToWorld (ROOM.point[ROOM_PT_PARTY], party);
	ToWorld (ROOM.point[ROOM_PT_EXIT], exitp);
	ToWorld (ROOM.point[ROOM_PT_SHELF], shelf);
	for (int m = 0; m < 2; ++m)
		ToWorld (ROOM.point[ROOM_PT_FRONT0 + m], front[m]), ToWorld (ROOM.point[ROOM_PT_MOUTH0 + m], mouth[m]);
	const int cd = StandAt (drill), cp = StandAt (party), ce = StandAt (exitp), cs = StandAt (shelf), cf0 = StandAt (front[0]), cf1 = StandAt (front[1]);
	printf ("{\"conn\":{\"drill\":%d,\"party\":%d,\"exit\":%d,\"shelf\":%d,\"front0\":%d,\"front1\":%d}", cd >= 0, cp >= 0, ce >= 0, cs >= 0, cf0 >= 0, cf1 >= 0);
	Terrain_NavFlood (&NAV, 0, &cd, 1, DIST);
	printf (",\"reach\":{\"party\":%d,\"exit\":%d,\"front0\":%d,\"front1\":%d}", cp >= 0 && DIST[cp] != TERRAIN_NAV_FAR, ce >= 0 && DIST[ce] != TERRAIN_NAV_FAR,
		cf0 >= 0 && DIST[cf0] != TERRAIN_NAV_FAR, cf1 >= 0 && DIST[cf1] != TERRAIN_NAV_FAR);
	// open and flat inside the clear core: every cell of a 200 radius disc round the drill stands at the drill's level
	{
		float dc[3];
		Centre (cd, dc);
		int total = 0, bad = 0;
		for (int c = 0; c < NAV.count; ++c)
		{
			float p[3];
			int	  x, y, z;
			CellXYZ (c, &x, &y, &z);
			if (z != (cd / (NX * NY)))
				continue;
			Centre (c, p);
			if ((p[0] - dc[0]) * (p[0] - dc[0]) + (p[1] - dc[1]) * (p[1] - dc[1]) > 200.0f * 200.0f)
				continue;
			total++;
			bad += !IsStand (c);
		}
		printf (",\"core\":{\"cells\":%d,\"not_standable\":%d}", total, bad);
	}
	const hold_t h0 = Hold (cd, drill, 1);
	printf (",");
	PrintHold ("hold", &h0);
	printf (",");
	SectorSweep (cd, drill, h0.cells, "sectors");
	// circulation with each real approach blocked: the mouth at the hall wall, the way in from the shelf
	for (int m = 0; m < 2; ++m)
	{
		const float c2[2] = {mouth[m][0], mouth[m][1]};
		BlockDisc (c2, 150, 1);
		const hold_t h = Hold (cd, drill, 0);
		Terrain_NavFlood (&NAV, 0, &cd, 1, DIST);
		const int other_ok = (cf0 >= 0 && m == 1 ? DIST[cf0] != TERRAIN_NAV_FAR : 1) && (cf1 >= 0 && m == 0 ? DIST[cf1] != TERRAIN_NAV_FAR : 1);
		printf (",\"block_mouth%d\":{\"ratio\":%.3f,\"ring_wide\":%.0f,\"ring_any\":%.0f,\"other_front_reach\":%d,\"party_reach\":%d}", m, h0.cells ? (double)h.cells / h0.cells : 0,
			h.ring_deg, h.ring_any, other_ok, cp >= 0 && DIST[cp] != TERRAIN_NAV_FAR);
		BlockDisc (c2, 150, 0);
	}
	// path lengths
	printf (",\"path\":{\"party_drill\":%.0f,\"front0_drill\":%.0f,\"front1_drill\":%.0f,\"drill_exit\":%.0f,\"front0_front1\":%.0f,\"party_shelf_ramp0\":%.0f}", PathLen (cp, cd),
		PathLen (cf0, cd), PathLen (cf1, cd), PathLen (cd, ce), PathLen (cf0, cf1), PathLen (cp, StandAt ((float[3]){0, 0, 0}) >= 0 ? cd : cd));
	// sightlines
	{
		const float de[3] = {drill[0], drill[1], drill[2] + 40};
		float		a[3];
		int			vis_shelf = 0, vis_mouth[2], vis_front[3], k = 0;
		a[0] = shelf[0], a[1] = shelf[1], a[2] = shelf[2] + EYE;
		vis_shelf = Los (a, de);
		for (int m = 0; m < 2; ++m)
		{
			float p[3] = {mouth[m][0], mouth[m][1], mouth[m][2] + EYE};
			vis_mouth[m] = Los (p, de);
		}
		// is a spawn pocket seen from the drill, the shelf, or a hall floor cell?
		const float *seen_from[2] = {de, shelf};
		(void)seen_from;
		int hall_cells = 0, hall_sees[2] = {0, 0};
		for (int c = 0; c < NAV.count; c += 1)
		{
			if (!IsStand (c))
				continue;
			float p[3];
			Centre (c, p);
			const float dx = p[0] - drill[0], dy = p[1] - drill[1];
			if (dx * dx + dy * dy > 620.0f * 620.0f || fabsf (p[2] - drill[2]) > 40)
				continue;
			if ((k++ % 3) != 0)
				continue;
			hall_cells++;
			const float e[3] = {p[0], p[1], p[2] - 16 + EYE};
			for (int m = 0; m < 2; ++m)
			{
				const float s[3] = {front[m][0], front[m][1], front[m][2] + EYE};
				hall_sees[m] += Los (e, s);
			}
		}
		for (int m = 0; m < 2; ++m)
		{
			const float s[3] = {front[m][0], front[m][1], front[m][2] + EYE};
			vis_front[m] = Los (s, de);
		}
		const float sh_e[3] = {shelf[0], shelf[1], shelf[2] + EYE};
		const float f0[3] = {front[0][0], front[0][1], front[0][2] + EYE}, f1[3] = {front[1][0], front[1][1], front[1][2] + EYE};
		vis_front[2] = Los (sh_e, f0) || Los (sh_e, f1);
		printf (",\"los\":{\"shelf_drill\":%d,\"mouth0_drill\":%d,\"mouth1_drill\":%d,\"spawn0_drill\":%d,\"spawn1_drill\":%d,\"shelf_spawn\":%d,\"spawn0_floor_frac\":%.3f,\"spawn1_floor_frac\":%.3f}", vis_shelf,
			vis_mouth[0], vis_mouth[1], vis_front[0], vis_front[1], vis_front[2], hall_cells ? (double)hall_sees[0] / hall_cells : 0, hall_cells ? (double)hall_sees[1] / hall_cells : 0);
		// exit landmark seen from the shelf and from each mouth
		float ex[3] = {exitp[0], exitp[1], exitp[2] + 120};
		const float lm[3] = {(float)(CEN[0] + 0), (float)(CEN[1] + 0), 0};
		(void)lm;
		const float exit_mouth[3] = {ROOM.point[ROOM_PT_EXIT][0] * 0.57f + (float)CEN[0], ROOM.point[ROOM_PT_EXIT][1] * 0.57f + (float)CEN[1], ROOM.point[ROOM_PT_EXIT][2] + 90 + (float)CEN[2]};
		printf (",\"exit_view\":{\"shelf_exit_tunnel\":%d,\"mouth0\":%d,\"mouth1\":%d}", Los (sh_e, exit_mouth), Los ((float[3]){mouth[0][0], mouth[0][1], mouth[0][2] + EYE}, exit_mouth),
			Los ((float[3]){mouth[1][0], mouth[1][1], mouth[1][2] + EYE}, exit_mouth));
		(void)ex;
		(void)f;
	}
	printf (",\"traps\":%d", ROOM.num_traps);
}

static void MetricsViaduct (unsigned variant)
{
	const frame_t f = Frame (variant, -200);
	NavBuild (&(double){0});
	float pt[ROOM_PT_COUNT][3];
	for (int i = 0; i < ROOM_PT_COUNT; ++i)
		if (ROOM.have_point[i])
			ToWorld (ROOM.point[i], pt[i]);
	float west[3], east[3];
	FPt (&f, -560, 0, 0, west);
	FPt (&f, 570, 0, 0, east);
	const int cw = StandAt (west), ce = StandAt (east), cparty = StandAt (pt[ROOM_PT_PARTY]), cexit = StandAt (pt[ROOM_PT_EXIT]);
	printf ("{\"conn\":{\"west\":%d,\"east\":%d,\"party\":%d,\"exit\":%d}", cw >= 0, ce >= 0, cparty >= 0, cexit >= 0);
	Terrain_NavFlood (&NAV, 0, &cparty, 1, DIST);
	printf (",\"reach\":{\"exit\":%d}", cexit >= 0 && DIST[cexit] != TERRAIN_NAV_FAR);
	const hold_t h0 = Hold (ce, east, 1);
	printf (",");
	PrintHold ("hold_common_landing", &h0);
	const double len_all = PathLen (cw, ce);
	// block each lane in turn: rail (the foot ramp and the rail's middle), trench (the chicane's first gap), each crossover, the recovery ramp
	struct
	{
		const char *name;
		double		u, v, r;
	} blocks[] = {{"rail", 0, 322, 200}, {"trench", 0, -300, 200}};
	double len_rail = -1, len_trench = -1;
	printf (",\"block\":{");
	for (size_t i = 0; i < sizeof (blocks) / sizeof (*blocks); ++i)
	{
		float c3[3];
		FPt (&f, blocks[i].u, blocks[i].v, 0, c3);
		const float c2[2] = {c3[0], c3[1]};
		BlockDisc (c2, (float)blocks[i].r, 1);
		const int w = StandAt (west), e = StandAt (east);
		const double len = PathLen (w, e);
		printf ("%s\"%s\":{\"west_to_east\":%d,\"len\":%.0f}", i ? "," : "", blocks[i].name, len >= 0, len);
		if (i == 0)
			len_trench = len; // the rail is blocked: the lower route remains
		if (i == 1)
			len_rail = len;
		BlockDisc (c2, (float)blocks[i].r, 0);
	}
	printf ("}");
	printf (",\"path\":{\"west_east\":%.0f,\"party_exit\":%.0f,\"rail_only\":%.0f,\"trench_only\":%.0f,\"trench_over_rail\":%.3f}", len_all, PathLen (cparty, cexit), len_rail, len_trench,
		len_rail > 0 ? len_trench / len_rail : 0);
	// the crossovers: rail midpoint to trench midpoint, with each crossover blocked in turn
	{
		float rm[3], tm[3];
		FPt (&f, 0, 322, 128, rm);
		FPt (&f, 0, -300, 0, tm);
		printf (",\"loop\":{");
		const char *nm[4] = {"open", "cross0_blocked", "cross1_blocked", "both_blocked"};
		for (int k = 0; k < 4; ++k)
		{
			float b0[3], b1[3];
			FPt (&f, -130, -20, 0, b0);
			FPt (&f, 130, -20, 0, b1);
			const float c0[2] = {b0[0], b0[1]}, c1[2] = {b1[0], b1[1]};
			if (k & 1)
				BlockDisc (c0, 90, 1);
			if (k == 2 || k == 3)
				BlockDisc (c1, 90, 1);
			const int a = StandAt (rm), c = StandAt (tm);
			printf ("%s\"%s\":%.0f", k ? "," : "", nm[k], PathLen (a, c));
			if (k & 1)
				BlockDisc (c0, 90, 0);
			if (k == 2 || k == 3)
				BlockDisc (c1, 90, 0);
		}
		printf ("}");
	}
	// levels the party can stand on
	{
		float rail[3], pit[3], tr[3];
		FPt (&f, 0, 322, 128, rail);
		FPt (&f, 0, 40, -130, pit);
		FPt (&f, 0, -300, 0, tr);
		const int cr = StandAt (rail), cpit = StandAt (pit), ct = StandAt (tr);
		float a[3] = {0, 0, 0}, b2[3] = {0, 0, 0}, c3[3] = {0, 0, 0};
		if (cr >= 0)
			Centre (cr, a);
		if (cpit >= 0)
			Centre (cpit, b2);
		if (ct >= 0)
			Centre (ct, c3);
		printf (",\"levels\":{\"rail_minus_trench\":%.0f,\"trench_minus_pit\":%.0f,\"pit_to_landing_walk\":%.0f}", a[2] - c3[2], c3[2] - b2[2], cpit >= 0 ? PathLen (cpit, ce) : -1);
	}
	// cross-lane visibility: rail samples vs trench samples, eye to eye, on the floor under them
	{
		int pairs = 0, seen = 0, rail_with_any = 0, rail_n = 0;
		for (int ru = -180; ru <= 180; ru += 60)
		{
			float r3[3];
			FPt (&f, ru, 322, 128 + EYE, r3);
			int any = 0;
			rail_n++;
			for (int tu = -400; tu <= 400; tu += 100)
			{
				float t3[3];
				FPt (&f, tu, -310, EYE, t3);
				// only floor the party can stand on
				float ft[3] = {t3[0], t3[1], t3[2] - EYE};
				if (StandAt (ft) < 0)
					continue;
				pairs++;
				const int s = Los (r3, t3);
				seen += s;
				any |= s;
			}
			rail_with_any += any;
		}
		// the void side: the same trench points from the pit's lip and the crossover tops
		printf (",\"los\":{\"rail_trench_pairs\":%d,\"rail_trench_seen\":%.3f,\"rail_points_seeing_trench\":%.3f}", pairs, pairs ? (double)seen / pairs : 0, rail_n ? (double)rail_with_any / rail_n : 0);
		// the common landing seen from the rail midpoint and from the trench midpoint
		float rm[3], tm[3], cl[3];
		FPt (&f, 0, 322, 128 + EYE, rm);
		FPt (&f, 0, -330, EYE, tm);
		FPt (&f, 570, 0, 40, cl);
		float rw[3], tw[3];
		FPt (&f, -300, 322, 90 + EYE, rw);
		FPt (&f, -300, -300, EYE, tw);
		printf (",\"los2\":{\"rail_mid_landing\":%d,\"trench_mid_landing\":%d,\"rail_to_trench_mid\":%d}", Los (rm, cl), Los (tm, cl), Los (rm, tm));
		(void)rw;
		(void)tw;
	}
	// circulation: ring metrics are for a drill; here the loop is rail -> crossover -> trench -> landing
	{
		float c3[3];
		FPt (&f, 0, 0, 0, c3);
		(void)c3;
	}
}

static void MetricsBase (unsigned seed)
{
	NavBuild (&(double){0});
	terrain_karst_layout_t layout;
	double				   dr[3];
	terrain_active = T;
	if (!BaselineDrill (&layout, dr))
	{
		printf ("{\"error\":\"roster does not fit\"}\n");
		return;
	}
	const float drill[3] = {(float)(CEN[0] + dr[0]), (float)(CEN[1] + dr[1]), (float)(CEN[2] + dr[2])};
	printf ("{\"drill_at\":[%.0f,%.0f,%.0f],", dr[0], dr[1], dr[2]);
	float start[3], exitp[3];
	{
		int sp[3], ep[3];
		Terrain_KarstSlicesPoint (T, layout.point[KARST_START], sp);
		Terrain_KarstSlicesPoint (T, layout.point[KARST_EXIT], ep);
		for (int i = 0; i < 3; ++i)
			start[i] = (float)(T->origin[i] + sp[i]), exitp[i] = (float)(T->origin[i] + ep[i]);
	}
	float dw[3] = {drill[0], drill[1], drill[2] + 8};
	const int cd = StandAt (dw), cs = StandAt (start), ce = StandAt (exitp);
	printf ("\"conn\":{\"drill\":%d,\"start\":%d,\"exit\":%d}", cd >= 0, cs >= 0, ce >= 0);
	if (cd < 0)
	{
		printf (",\"error\":\"no floor at the drill\"}\n");
		return;
	}
	Terrain_NavFlood (&NAV, 0, &cd, 1, DIST);
	printf (",\"reach\":{\"start\":%d,\"exit\":%d}", cs >= 0 && DIST[cs] != TERRAIN_NAV_FAR, ce >= 0 && DIST[ce] != TERRAIN_NAV_FAR);
	{
		float dc[3];
		Centre (cd, dc);
		int total = 0, bad = 0;
		for (int c = 0; c < NAV.count; ++c)
		{
			float p[3];
			int	  x, y, z;
			CellXYZ (c, &x, &y, &z);
			if (z != (cd / (NX * NY)))
				continue;
			Centre (c, p);
			if ((p[0] - dc[0]) * (p[0] - dc[0]) + (p[1] - dc[1]) * (p[1] - dc[1]) > 200.0f * 200.0f)
				continue;
			total++;
			bad += !IsStand (c);
		}
		printf (",\"core\":{\"cells\":%d,\"not_standable\":%d}", total, bad);
	}
	const hold_t h0 = Hold (cd, dw, 1);
	printf (",");
	PrintHold ("hold", &h0);
	printf (",");
	SectorSweep (cd, dw, h0.cells, "sectors");
	printf (",\"path\":{\"start_drill\":%.0f,\"drill_exit\":%.0f}", PathLen (cs, cd), PathLen (cd, ce));
	// how much of the shell wall is near the drill: the nearest solid in the drill's own level within 200
	{
		float best = 1e9f;
		for (int a = 0; a < 360; a += 10)
		{
			for (float r = 16; r < 400; r += 8)
			{
				const float p[3] = {dw[0] + r * cosf (a * 0.0174533f), dw[1] + r * sinf (a * 0.0174533f), dw[2] + 30};
				if (!Open (p))
				{
					best = fminf (best, r);
					break;
				}
			}
		}
		printf (",\"drill_wall\":%.0f", best);
	}
	(void)seed;
}

/* ============================== rendering ============================== */
typedef struct
{
	int	  kind; // 0 capsule, 1 sphere, 2 cone (a to b, r at a, r2 at b)
	float a[3], b[3], r, r2;
	float col[3];
} prop_t;
static prop_t PROPS[64];
static int	  NPROPS;

static void AddCapsule (const float a[3], const float b[3], float r, const float col[3])
{
	prop_t *p = &PROPS[NPROPS++];
	p->kind = 0, p->r = r, p->r2 = r;
	memcpy (p->a, a, 12), memcpy (p->b, b, 12), memcpy (p->col, col, 12);
}
static void AddCone (const float a[3], const float b[3], float r1, float r2, const float col[3])
{
	prop_t *p = &PROPS[NPROPS++];
	p->kind = 2, p->r = r1, p->r2 = r2;
	memcpy (p->a, a, 12), memcpy (p->b, b, 12), memcpy (p->col, col, 12);
}
// a player: feet at f, 56 tall, 32 wide. Orange.
static void AddFigure (const float f[3], const float col[3])
{
	const float a[3] = {f[0], f[1], f[2] + 14}, b[3] = {f[0], f[1], f[2] + 36}, h0[3] = {f[0], f[1], f[2] + 47}, h1[3] = {f[0], f[1], f[2] + 49};
	AddCapsule (a, b, 13, col);
	AddCapsule (h0, h1, 8, col);
}
static void AddDrill (const float f[3]) // three stepped evergreen tiers, a beacon on top, 56 plus 40 tall
{
	const float col[3] = {0.95f, 0.55f, 0.12f}, beacon[3] = {1.0f, 0.92f, 0.5f};
	const float z[5] = {0, 22, 44, 66, 90};
	const float rr[4] = {34, 26, 18, 10};
	for (int i = 0; i < 4; ++i)
	{
		const float a[3] = {f[0], f[1], f[2] + z[i]}, b[3] = {f[0], f[1], f[2] + z[i + 1]};
		AddCone (a, b, rr[i], rr[i] * 0.6f, col);
	}
	const float t0[3] = {f[0], f[1], f[2] + 96}, t1[3] = {f[0], f[1], f[2] + 98};
	AddCapsule (t0, t1, 6, beacon);
}

static void AddIcicles (void)
{
	static const float pale[3] = {0.78f, 0.92f, 1.0f};
	for (int i = 0; i < ROOM.num_traps; ++i)
	{
		const float a[3] = {(float)(CEN[0] + ROOM.trap[i][0]), (float)(CEN[1] + ROOM.trap[i][1]), (float)(CEN[2] + ROOM.trap[i][2] + 6)};
		const float b[3] = {a[0], a[1], a[2] - 110};
		AddCone (a, b, 18, 1.5f, pale);
	}
}

static float PropD (const float p[3], const prop_t *q, int *ret)
{
	(void)ret;
	const float bax = q->b[0] - q->a[0], bay = q->b[1] - q->a[1], baz = q->b[2] - q->a[2];
	const float pax = p[0] - q->a[0], pay = p[1] - q->a[1], paz = p[2] - q->a[2];
	float		h = (pax * bax + pay * bay + paz * baz) / (bax * bax + bay * bay + baz * baz + 1e-9f);
	h = h < 0 ? 0 : h > 1 ? 1 : h;
	const float dx = pax - bax * h, dy = pay - bay * h, dz = paz - baz * h;
	return sqrtf (dx * dx + dy * dy + dz * dz) - (q->r + (q->r2 - q->r) * h);
}
static float SceneD (const float p[3], int *prop)
{
	float d = Terrain_SampleWorld (T, p);
	*prop = -1;
	for (int i = 0; i < NPROPS; ++i)
	{
		const float e = PropD (p, &PROPS[i], NULL);
		if (e < d)
			d = e, *prop = i;
	}
	return d;
}

typedef struct
{
	float pos[3], fwd[3], right[3], up[3];
	float fov; // vertical half-angle tangent; unused when ortho
	int	  ortho;
	float scale; // ortho: world units per pixel
	float start; // ortho: ray begins this far along fwd from pos
	int	  W, H;
} camera_t;

static void Norm3 (float v[3])
{
	const float l = sqrtf (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	for (int i = 0; i < 3; ++i)
		v[i] /= l;
}
static void LookAt (camera_t *c, const float pos[3], const float tgt[3], float fov_deg)
{
	memcpy (c->pos, pos, 12);
	for (int i = 0; i < 3; ++i)
		c->fwd[i] = tgt[i] - pos[i];
	Norm3 (c->fwd);
	const float up[3] = {0, 0, 1};
	c->right[0] = c->fwd[1] * up[2] - c->fwd[2] * up[1], c->right[1] = c->fwd[2] * up[0] - c->fwd[0] * up[2], c->right[2] = 0;
	Norm3 (c->right);
	c->up[0] = c->right[1] * c->fwd[2] - c->right[2] * c->fwd[1], c->up[1] = c->right[2] * c->fwd[0] - c->right[0] * c->fwd[2], c->up[2] = c->right[0] * c->fwd[1] - c->right[1] * c->fwd[0];
	c->fov = tanf (fov_deg * 0.5f * 0.0174533f);
	c->ortho = 0;
}

static float LIGHT_POS[4][3];
static int	 NLIGHT;
static float LIGHT_COL[4][3];

static void MatColour (const float p[3], const float n[3], float col[3])
{
	uint8_t m = 0;
	const int lx = (int)floorf ((p[0] - T->origin[0]) / TERRAIN_CELL + 0.5f), ly = (int)floorf ((p[1] - T->origin[1]) / TERRAIN_CELL + 0.5f), lz = (int)floorf ((p[2] - T->origin[2]) / TERRAIN_CELL + 0.5f);
	Terrain_Sample (T, lx, ly, lz, &m);
	static const float pal[5][3] = {{0.50f, 0.68f, 0.82f}, {0.66f, 0.72f, 0.80f}, {0.28f, 0.52f, 0.66f}, {0.86f, 0.88f, 0.92f}, {0.9f, 0.7f, 0.4f}};
	const float *c = pal[m < 5 ? m : 0];
	// a fine mottle so large faces are not flat
	const float mot = 0.96f + 0.04f * sinf (p[0] * 0.21f + p[2] * 0.13f) * sinf (p[1] * 0.17f);
	for (int i = 0; i < 3; ++i)
		col[i] = c[i] * mot;
	(void)n;
}

static void Shade (const camera_t *cam, const float p[3], const float n[3], int prop, float col[3], float dist)
{
	float base[3];
	if (prop >= 0)
		memcpy (base, PROPS[prop].col, 12);
	else
		MatColour (p, n, base);
	// ambient occlusion by the distance field along the normal
	float ao = 0, w = 1;
	for (int k = 1; k <= 5; ++k)
	{
		const float q[3] = {p[0] + n[0] * 14 * k, p[1] + n[1] * 14 * k, p[2] + n[2] * 14 * k};
		const float d = Terrain_SampleWorld (T, q);
		ao += w * fmaxf (0.0f, 14 * k - d) / (14.0f * k);
		w *= 0.62f;
	}
	ao = 1.0f - fminf (1.0f, ao * 0.7f);
	// a headlamp from the camera, the cave's own ambient, and the warm lamps
	float lv[3] = {cam->pos[0] - p[0], cam->pos[1] - p[1], cam->pos[2] - p[2]};
	const float ld = sqrtf (lv[0] * lv[0] + lv[1] * lv[1] + lv[2] * lv[2]) + 1e-3f;
	for (int i = 0; i < 3; ++i)
		lv[i] /= ld;
	float head = fmaxf (0.0f, n[0] * lv[0] + n[1] * lv[1] + n[2] * lv[2]) / (1.0f + ld * ld / 3.5e5f);
	if (cam->ortho)
		head = fmaxf (0.0f, -(n[0] * cam->fwd[0] + n[1] * cam->fwd[1] + n[2] * cam->fwd[2])) * 0.8f;
	const float sky = 0.5f + 0.5f * n[2];
	float		lit[3] = {0.0f, 0.0f, 0.0f};
	for (int i = 0; i < 3; ++i)
		lit[i] = (0.20f + 0.15f * sky) * ao + 0.62f * head * (0.55f + 0.45f * ao);
	for (int l = 0; l < NLIGHT; ++l)
	{
		float v[3] = {LIGHT_POS[l][0] - p[0], LIGHT_POS[l][1] - p[1], LIGHT_POS[l][2] - p[2]};
		const float d = sqrtf (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) + 1e-3f;
		for (int i = 0; i < 3; ++i)
			v[i] /= d;
		const float k = fmaxf (0.0f, n[0] * v[0] + n[1] * v[1] + n[2] * v[2]) * 60000.0f / (d * d + 60000.0f);
		for (int i = 0; i < 3; ++i)
			lit[i] += k * LIGHT_COL[l][i] * ao;
	}
	const float fog = 1.0f - expf (-dist / 2600.0f);
	const float fogc[3] = {0.05f, 0.09f, 0.14f};
	for (int i = 0; i < 3; ++i)
	{
		float v = base[i] * lit[i];
		v = v * (1.0f - fog) + fogc[i] * fog;
		col[i] = v;
	}
}

// Renders one view to a PPM. cut: for ortho views, solid at the ray's start is the cut face.
static void Render (const camera_t *cam, const char *path, float cut_col[3], int cut_hatch)
{
	const int W = cam->W, H = cam->H;
	uint8_t	 *img = (uint8_t *)malloc ((size_t)W * H * 3);
	uint8_t	 *mask = (uint8_t *)calloc ((size_t)W * H, 1);
#pragma omp parallel for schedule(dynamic, 4)
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x)
		{
			float o[3], d[3];
			const float sx = (x + 0.5f - W * 0.5f), sy = (H * 0.5f - y - 0.5f);
			if (cam->ortho)
			{
				for (int i = 0; i < 3; ++i)
					o[i] = cam->pos[i] + cam->right[i] * sx * cam->scale + cam->up[i] * sy * cam->scale + cam->fwd[i] * cam->start, d[i] = cam->fwd[i];
			}
			else
			{
				const float k = cam->fov / (H * 0.5f);
				for (int i = 0; i < 3; ++i)
					d[i] = cam->fwd[i] + cam->right[i] * sx * k + cam->up[i] * sy * k, o[i] = cam->pos[i];
				Norm3 (d);
			}
			float col[3] = {0.03f, 0.05f, 0.08f};
			float t = 0;
			int	  prop = -1, hit = 0;
			const int solid_start = cam->ortho && !(Terrain_SampleWorld (T, o) > 0.0f);
			if (solid_start)
			{
				mask[(size_t)y * W + x] = 1;
				const int hatch = cut_hatch && (((x + y) / 6) & 1);
				for (int i = 0; i < 3; ++i)
					col[i] = cut_col[i] * (hatch ? 0.8f : 1.0f);
			}
			else
			{
				float p[3];
				for (int s = 0; s < 700 && t < 6000; ++s)
				{
					for (int i = 0; i < 3; ++i)
						p[i] = o[i] + d[i] * t;
					const float dd = SceneD (p, &prop);
					if (dd < 0.6f)
					{
						hit = 1;
						break;
					}
					t += dd < 2 ? 1.2f : dd * 0.85f;
				}
				if (hit)
				{
					for (int i = 0; i < 3; ++i)
						p[i] = o[i] + d[i] * t;
					float n[3];
					const float e = 3.0f;
					int			pp;
					for (int a = 0; a < 3; ++a)
					{
						float q0[3] = {p[0], p[1], p[2]}, q1[3] = {p[0], p[1], p[2]};
						q0[a] -= e, q1[a] += e;
						n[a] = SceneD (q1, &pp) - SceneD (q0, &pp);
					}
					Norm3 (n);
					Shade (cam, p, n, prop, col, cam->ortho ? 0.0f : t);
					if (cam->ortho)
					{
						// height tint: floors by level, so a plan reads as levels
						const float hz = (p[2] - (float)(CEN[2] - 340)) / 340.0f;
						col[0] *= 0.55f + 0.75f * hz, col[1] *= 0.6f + 0.6f * hz, col[2] *= 0.9f + 0.1f * hz;
					}
				}
			}
			uint8_t *px = img + ((size_t)y * W + x) * 3;
			for (int i = 0; i < 3; ++i)
			{
				float v = powf (fmaxf (0.0f, fminf (1.0f, col[i])), 1.0f / 2.0f);
				px[i] = (uint8_t)(v * 255.0f + 0.5f);
			}
		}
	if (cam->ortho)
		for (int y = 1; y < H - 1; ++y)
			for (int x = 1; x < W - 1; ++x)
			{
				const size_t i = (size_t)y * W + x;
				if (mask[i] && (!mask[i - 1] || !mask[i + 1] || !mask[i - W] || !mask[i + W]))
				{
					uint8_t *px = img + i * 3;
					px[0] = 235, px[1] = 245, px[2] = 255;
				}
			}
	free (mask);
	FILE *fp = fopen (path, "wb");
	fprintf (fp, "P6\n%d %d\n255\n", W, H);
	fwrite (img, 1, (size_t)W * H * 3, fp);
	fclose (fp);
	free (img);
}

static void PlanCam (camera_t *c, const float centre[3], float cutz, float px_per_unit, int W, int H)
{
	const float up[3] = {0, 1, 0};
	memset (c, 0, sizeof (*c));
	c->ortho = 1, c->W = W, c->H = H, c->scale = 1.0f / px_per_unit;
	c->pos[0] = centre[0], c->pos[1] = centre[1], c->pos[2] = cutz;
	c->fwd[0] = 0, c->fwd[1] = 0, c->fwd[2] = -1;
	c->right[0] = 1, c->right[1] = 0, c->right[2] = 0;
	memcpy (c->up, up, 12);
	c->start = 0;
}
// a vertical section through the plane containing `centre`, looking along `dir` (horizontal unit vector)
static void SectionCam (camera_t *c, const float centre[3], const float dir[2], float px_per_unit, int W, int H)
{
	memset (c, 0, sizeof (*c));
	c->ortho = 1, c->W = W, c->H = H, c->scale = 1.0f / px_per_unit;
	memcpy (c->pos, centre, 12);
	c->fwd[0] = dir[0], c->fwd[1] = dir[1], c->fwd[2] = 0;
	c->right[0] = dir[1], c->right[1] = -dir[0], c->right[2] = 0; // looking +y: right is +x ... (fwd x up) convention below
	c->up[0] = 0, c->up[1] = 0, c->up[2] = 1;
	c->start = 0;
}

static float CAMS[16][6];
static int	 NCAMS;

static void Pose (const float eye[3], const float look[3], float fov, int W, int H, const char *path)
{
	if (NCAMS < 16)
	{
		memcpy (CAMS[NCAMS], eye, 12);
		memcpy (CAMS[NCAMS] + 3, look, 12);
		NCAMS++;
	}
	camera_t c;
	memset (&c, 0, sizeof (c));
	LookAt (&c, eye, look, fov);
	c.W = W, c.H = H;
	const float cut[3] = {0, 0, 0};
	Render (&c, path, (float *)cut, 0);
}

/* ============================== the views ============================== */
static const float ORANGE[3] = {1.0f, 0.55f, 0.15f}, CYAN[3] = {0.2f, 0.9f, 0.9f}, CUTC[3] = {0.07f, 0.1f, 0.16f};

static void AddLights (const float drill[3])
{
	NLIGHT = 0;
	if (drill)
	{
		LIGHT_POS[0][0] = drill[0], LIGHT_POS[0][1] = drill[1], LIGHT_POS[0][2] = drill[2] + 150;
		LIGHT_COL[0][0] = 1.0f, LIGHT_COL[0][1] = 0.62f, LIGHT_COL[0][2] = 0.25f;
		NLIGHT = 1;
	}
}


static void WriteMeta (const char *dir, const char *what, unsigned variant, double ppu, int W, int H, double sec_ppu, int SW, int SH, double sec_z, const double sec_dir[2])
{
	char path[512];
	snprintf (path, sizeof (path), "%s/meta.json", dir);
	FILE *fp = fopen (path, "w");
	fprintf (fp, "{\"what\":\"%s\",\"variant\":%u,\"cen\":[%.1f,%.1f,%.1f],\"plan\":{\"ppu\":%.4f,\"w\":%d,\"h\":%d},", what, variant, CEN[0], CEN[1], CEN[2], ppu, W, H);
	fprintf (fp, "\"section\":{\"ppu\":%.4f,\"w\":%d,\"h\":%d,\"z\":%.1f,\"dir\":[%.4f,%.4f]},\"points\":{", sec_ppu, SW, SH, sec_z, sec_dir[0], sec_dir[1]);
	int first = 1;
	for (int i = 0; i < ROOM_PT_COUNT; ++i)
		if (ROOM.have_point[i])
			fprintf (fp, "%s\"%d\":[%.1f,%.1f,%.1f]", first ? "" : ",", i, ROOM.point[i][0], ROOM.point[i][1], ROOM.point[i][2]), first = 0;
	fprintf (fp, "},\"traps\":[");
	for (int i = 0; i < ROOM.num_traps; ++i)
		fprintf (fp, "%s[%.1f,%.1f,%.1f]", i ? "," : "", ROOM.trap[i][0], ROOM.trap[i][1], ROOM.trap[i][2]);
	fprintf (fp, "],\"cams\":[");
	for (int i = 0; i < NCAMS; ++i)
		fprintf (fp, "%s[%.1f,%.1f,%.1f,%.1f,%.1f,%.1f]", i ? "," : "", CAMS[i][0], CAMS[i][1], CAMS[i][2], CAMS[i][3], CAMS[i][4], CAMS[i][5]);
	fprintf (fp, "]}\n");
	fclose (fp);
}

static void RenderFoundry (unsigned variant, const char *dir)
{
	const frame_t f = Frame (variant, -200);
	char		  path[512];
	float		  drill[3], P[ROOM_PT_COUNT][3];
	for (int i = 0; i < ROOM_PT_COUNT; ++i)
		if (ROOM.have_point[i])
			ToWorld (ROOM.point[i], P[i]);
	memcpy (drill, P[ROOM_PT_OBJECTIVE], 12);
	AddDrill (drill);
	AddLights (drill);
	const int W = 1280, H = 720;
	// the eye-level views, each with a player-scale figure or two
	float eye[3], look[3], fig[3];
	const float *shelf = P[ROOM_PT_SHELF];
	// view 1 approach: from inside mouth 0's run-in, looking at the drill, a figure ahead
	{
		float m0[3];
		double d1[2];
		FVec (&f, -0.866, 0.5, d1);
		m0[0] = (float)(CEN[0] + 760 * d1[0]), m0[1] = (float)(CEN[1] + 760 * d1[1]), m0[2] = (float)(CEN[2] - 200);
		eye[0] = m0[0], eye[1] = m0[1], eye[2] = m0[2] + EYE;
		look[0] = drill[0], look[1] = drill[1], look[2] = drill[2] + 40;
		NPROPS = 0;
		AddDrill (drill);
		AddIcicles ();
		fig[0] = (float)(CEN[0] + 560 * d1[0]), fig[1] = (float)(CEN[1] + 560 * d1[1]), fig[2] = m0[2];
		AddFigure (fig, ORANGE);
		snprintf (path, sizeof (path), "%s/v1.ppm", dir);
		Pose (eye, look, 64, W, H, path);
	}
	// view 2 from the drill: standing where it stands, looking at the shelf; the party on it
	{
		NPROPS = 0;
		AddIcicles ();
		eye[0] = drill[0], eye[1] = drill[1], eye[2] = drill[2] + EYE;
		look[0] = shelf[0], look[1] = shelf[1], look[2] = shelf[2] - 10;
		float a[3] = {shelf[0], shelf[1], shelf[2]};
		double t[2];
		FVec (&f, 1, 0, t);
		a[0] += (float)(50 * t[0]), a[1] += (float)(50 * t[1]);
		AddFigure (a, ORANGE);
		a[0] -= (float)(110 * t[0]), a[1] -= (float)(110 * t[1]);
		AddFigure (a, CYAN);
		snprintf (path, sizeof (path), "%s/v2.ppm", dir);
		Pose (eye, look, 78, W, H, path);
	}
	// view 3 from the shelf: the drill and the exit landmark past it, figures at the drill
	{
		NPROPS = 0;
		AddDrill (drill);
		AddIcicles ();
		eye[0] = shelf[0], eye[1] = shelf[1], eye[2] = shelf[2] + EYE;
		double fw[2];
		FVec (&f, 0, 1, fw);
		look[0] = (float)(eye[0] + 900 * fw[0]), look[1] = (float)(eye[1] + 900 * fw[1]), look[2] = eye[2] - 70;
		double t[2];
		FVec (&f, 1, 0, t);
		float a[3] = {(float)(drill[0] + 70 * t[0]), (float)(drill[1] + 70 * t[1]), drill[2]};
		AddFigure (a, ORANGE);
		snprintf (path, sizeof (path), "%s/v3.ppm", dir);
		Pose (eye, look, 64, W, H, path);
	}
	// view 4 looking back: from the exit end of the hall toward the shelf and way in, both mouths at the edges
	{
		NPROPS = 0;
		AddDrill (drill);
		AddIcicles ();
		double fw[2];
		FVec (&f, 0, 1, fw);
		eye[0] = (float)(CEN[0] + 500 * fw[0]), eye[1] = (float)(CEN[1] + 500 * fw[1]), eye[2] = (float)(CEN[2] - 200 + EYE);
		look[0] = (float)(CEN[0] - 500 * fw[0]), look[1] = (float)(CEN[1] - 500 * fw[1]), look[2] = (float)(CEN[2] - 200 + 40);
		double t[2];
		FVec (&f, 1, 0, t);
		float a[3] = {(float)(CEN[0] + 380 * fw[0] + 90 * t[0]), (float)(CEN[1] + 380 * fw[1] + 90 * t[1]), (float)(CEN[2] - 200)};
		AddFigure (a, ORANGE);
		snprintf (path, sizeof (path), "%s/v4.ppm", dir);
		Pose (eye, look, 64, W, H, path);
	}
	// plan and section
	{
		NPROPS = 0;
		AddDrill (drill);
		AddIcicles ();
		const float centre[3] = {(float)CEN[0], (float)CEN[1], (float)(CEN[2] - 200 + 140)};
		camera_t	c;
		PlanCam (&c, centre, centre[2], 0.45f, 1100, 1100);
		// the plan: figures on the shelf at true size
		{
			float a[3] = {shelf[0], shelf[1], shelf[2]};
			AddFigure (a, ORANGE);
		}
		snprintf (path, sizeof (path), "%s/plan.ppm", dir);
		Render (&c, path, (float *)CUTC, 1);
		// the section: through u = 0 (the way in, shelf, drill, exit), seen from +u side
		NPROPS = 0;
		AddDrill (drill);
		{
			float a[3] = {shelf[0], shelf[1], shelf[2]};
			AddFigure (a, ORANGE);
			a[0] = drill[0], a[1] = drill[1] + 0, a[2] = drill[2];
			double t[2];
			FVec (&f, 0, 1, t);
			a[0] = (float)(drill[0] + 90 * t[0]), a[1] = (float)(drill[1] + 90 * t[1]);
			AddFigure (a, CYAN);
		}
		double t[2], s[2];
		FVec (&f, 1, 0, t); // looking along +u: the section plane is u = 0
		FVec (&f, 0, 1, s);
		const float sc[3] = {(float)CEN[0], (float)CEN[1], (float)(CEN[2] - 200 + 150)};
		SectionCam (&c, sc, (float[2]){(float)(-t[0]), (float)(-t[1])}, 0.8f, 1700, 560);
		snprintf (path, sizeof (path), "%s/section.ppm", dir);
		Render (&c, path, (float *)CUTC, 1);
		WriteMeta (dir, "foundry", variant, 0.45, 1100, 1100, 0.8, 1700, 560, sc[2], (double[2]){-t[0], -t[1]});
	}
}

static void RenderViaduct (unsigned variant, const char *dir)
{
	const frame_t f = Frame (variant, -200);
	char		  path[512];
	float		  P[ROOM_PT_COUNT][3];
	for (int i = 0; i < ROOM_PT_COUNT; ++i)
		if (ROOM.have_point[i])
			ToWorld (ROOM.point[i], P[i]);
	float land[3];
	FPt (&f, 570, 0, 0, land);
	AddLights (NULL);
	NLIGHT = 1;
	LIGHT_POS[0][0] = land[0], LIGHT_POS[0][1] = land[1], LIGHT_POS[0][2] = land[2] + 150;
	LIGHT_COL[0][0] = 1.0f, LIGHT_COL[0][1] = 0.62f, LIGHT_COL[0][2] = 0.25f;
	const int W = 1280, H = 720;
	float	  eye[3], look[3], a[3];
	// view 1 approach: from the way in, looking east, a figure ahead
	{
		NPROPS = 0;
		FPt (&f, -700, 0, EYE, eye);
		FPt (&f, 300, 0, 30, look);
		FPt (&f, -540, 20, 0, a);
		AddFigure (a, ORANGE);
		snprintf (path, sizeof (path), "%s/v1.ppm", dir);
		Pose (eye, look, 64, W, H, path);
	}
	// view 2 from the high rail: across the void to the trench, a figure on the lower route
	{
		NPROPS = 0;
		FPt (&f, -330, 322, 128 + EYE, eye);
		FPt (&f, 150, -300, 70, look);
		FPt (&f, 90, -330, 0, a);
		AddFigure (a, ORANGE);
		FPt (&f, -90, 322, 128, a);
		AddFigure (a, CYAN);
		snprintf (path, sizeof (path), "%s/v2.ppm", dir);
		Pose (eye, look, 64, W, H, path);
	}
	// view 3 from the lower route at a crossover's foot: up the crossover to the rail, a figure on it
	{
		NPROPS = 0;
		FPt (&f, -130, -232, EYE, eye);
		FPt (&f, -130, 322, 128 + 40, look);
		FPt (&f, -130, 180, 0, a);
		a[2] = (float)(CEN[2] - 200 + 128 * (180 + 200) / 450.0);
		AddFigure (a, ORANGE);
		snprintf (path, sizeof (path), "%s/v3.ppm", dir);
		Pose (eye, look, 64, W, H, path);
	}
	// view 4 looking back: from the common landing west across both routes
	{
		NPROPS = 0;
		FPt (&f, 640, 0, EYE, eye);
		FPt (&f, -300, 40, 60, look);
		FPt (&f, 400, -40, 0, a);
		AddFigure (a, ORANGE);
		FPt (&f, 0, 322, 128, a);
		AddFigure (a, CYAN);
		snprintf (path, sizeof (path), "%s/v4.ppm", dir);
		Pose (eye, look, 64, W, H, path);
	}
	// plan (cut under the roof) and section through u = 0
	{
		NPROPS = 0;
		FPt (&f, -540, 0, 0, a);
		AddFigure (a, ORANGE);
		const float centre[3] = {(float)CEN[0], (float)CEN[1], (float)(CEN[2] - 200 + 140)};
		camera_t	c;
		PlanCam (&c, centre, centre[2], 0.52f, 1300, 640);
		// orient the plan so the local +u runs right: a rotated variant is shown as built
		snprintf (path, sizeof (path), "%s/plan.ppm", dir);
		Render (&c, path, (float *)CUTC, 1);
		double t[2], s[2];
		FVec (&f, 1, 0, t);
		FVec (&f, 0, 1, s);
		const float sc[3] = {(float)CEN[0], (float)CEN[1], (float)(CEN[2] - 200 + 100)};
		SectionCam (&c, sc, (float[2]){(float)(-t[0]), (float)(-t[1])}, 1.0f, 1700, 480);
		WriteMeta (dir, "viaduct", variant, 0.52, 1300, 640, 1.0, 1700, 480, sc[2], (double[2]){-t[0], -t[1]});
		NPROPS = 0;
		FPt (&f, 0, 322, 128, a);
		AddFigure (a, ORANGE);
		FPt (&f, 0, -330, 0, a);
		AddFigure (a, CYAN);
		snprintf (path, sizeof (path), "%s/section.ppm", dir);
		Render (&c, path, (float *)CUTC, 1);
	}
}

static void WritePlanOnly (const char *path, float cutz, float ppu, int W, int H, const float centre[2])
{
	camera_t c;
	NPROPS = 0;
	NLIGHT = 0;
	const float ctr[3] = {centre[0], centre[1], cutz};
	PlanCam (&c, ctr, cutz, ppu, W, H);
	Render (&c, path, (float *)CUTC, 1);
}

int main (int argc, char **argv)
{
	if (argc < 3)
	{
		fprintf (stderr, "usage: room_tool metrics|render|plan|baseview ...\n");
		return 2;
	}
	const char *cmd = argv[1];
	if (!strcmp (cmd, "metrics"))
	{
		const char	  *what = argv[2];
		const unsigned seed = argc > 3 ? (unsigned)atoi (argv[3]) : 1, variant = argc > 4 ? (unsigned)atoi (argv[4]) : 0;
		Generate (what, seed, variant);
		const double h0 = Now ();
		const uint64_t hash = Terrain_Hash (T);
		const double   hash_ms = Now () - h0;
		printf ("{\"what\":\"%s\",\"seed\":%u,\"variant\":%u,\"gen_ms\":%.0f,\"hash_ms\":%.0f,\"hash\":\"%016" PRIx64 "\",\"chunks\":%d,", what, seed, variant, GEN_MS, hash_ms, hash, ChunksUsed ());
		double nav_ms;
		printf ("\"m\":");
		if (!strcmp (what, "foundry"))
			MetricsFoundry (variant);
		else if (!strcmp (what, "viaduct"))
			MetricsViaduct (variant);
		else
		{
			MetricsBase (seed);
		}
		(void)nav_ms;
		printf ("}}\n");
		return 0;
	}
	if (!strcmp (cmd, "render"))
	{
		const char	  *what = argv[2], *dir = argv[3];
		const unsigned variant = argc > 4 ? (unsigned)atoi (argv[4]) : 0;
		Generate (what, 1, variant);
		if (!strcmp (what, "foundry"))
			RenderFoundry (variant, dir);
		else
			RenderViaduct (variant, dir);
		return 0;
	}
	if (!strcmp (cmd, "plan"))
	{
		// plan NAME SEED VARIANT OUT [PPU] [CUTZ-REL]
		const char *what = argv[2];
		Generate (what, (unsigned)atoi (argv[3]), (unsigned)atoi (argv[4]));
		const float ppu = argc > 6 ? (float)atof (argv[6]) : 0.15f, cut = argc > 7 ? (float)atof (argv[7]) : 240;
		const float c[2] = {0, 0};
		WritePlanOnly (argv[5], -200 + cut, ppu, argc > 8 ? atoi (argv[8]) : 600, argc > 9 ? atoi (argv[9]) : 600, c);
		return 0;
	}
	return 2;
}
