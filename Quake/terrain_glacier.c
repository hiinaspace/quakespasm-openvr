/*
 * Glacier cave generator (Karst recipe 7).
 *
 * A port of the browser procgen lab: a mission graph (entrance, a two-tier
 * moulin atrium, three combat galleries, a supply pocket and extraction) is
 * laid out by a small force solve, each room is built from an archetype as a
 * list of signed-distance primitives, meltwater tunnels (sometimes braided)
 * join the rooms, and the primitives are evaluated into a multimaterial field
 * that is written into the shared terrain lattice. The lab is a quick visual
 * check of the same structure, not a seed-compatible reference.
 *
 * Every peer must produce identical bytes for the base hash. The generator uses
 * doubles but only the correctly rounded IEEE operations (+, -, *, /, sqrt,
 * floor); the trigonometry below is polynomial, and contraction into fused
 * multiply-adds is switched off for this file.
 *
 * This file is distributed under the same terms as the rest of the engine
 * (GPL-2.0-or-later).
 */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

#include "terrain.h"
#include "terrain_rooms.h"
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif
/* wingdi.h declares a function Arc(); this file has its own gprim Arc. */
#ifdef _WIN32
#define Arc terrain_glacier_Arc
#endif

#define G_PI	 3.14159265358979323846
#define G_TAU	 6.28318530717958647692
#define TIER_DZ	 176.0
#define FAR		 96.0 // field clamp, Quake units
#define SPINE_HW 32.0
#define SPINE_H	 72.0
#define TAN26	 0.48773258856586144
#define TAN27	 0.50952544949442879
#define TAN32	 0.62486935190932746

// Lab materials, mapped to the terrain's materials when written (the ice biome
// draws rock as glacier ice, dirt as packed snow and gold as old blue ice).
enum
{
	M_ICE,
	M_GRAVEL,
	M_BLOCK,
	M_FILL,
	M_CLEARICE,
	M_POOL,
	M_BEACON,
	M_ARCHITECTURE,
	M_ROCK,
	M_BASALT,	// -> TERRAIN_MAT_BASALT: indestructible bedrock
	M_CREVASSE, // -> TERRAIN_MAT_CREVASSE
	M_AGARTHA,	// -> TERRAIN_MAT_AGARTHA
	M_SCARRED	// -> TERRAIN_MAT_SCARRED
};
static const uint8_t glacier_material[] = {
	[M_ARCHITECTURE] = TERRAIN_MAT_FILL,
	[M_ICE] = TERRAIN_MAT_ROCK,		 [M_GRAVEL] = TERRAIN_MAT_DIRT, [M_BLOCK] = TERRAIN_MAT_GOLD,  [M_FILL] = TERRAIN_MAT_DIRT,
	[M_CLEARICE] = TERRAIN_MAT_GOLD, [M_POOL] = TERRAIN_MAT_GOLD,	[M_BEACON] = TERRAIN_MAT_GOLD, [M_ROCK] = TERRAIN_MAT_GOLD,
	[M_BASALT] = TERRAIN_MAT_BASALT, [M_CREVASSE] = TERRAIN_MAT_CREVASSE, [M_AGARTHA] = TERRAIN_MAT_AGARTHA, [M_SCARRED] = TERRAIN_MAT_SCARRED,
};

/* ---------------- deterministic math ---------------- */

static double Clampd (double x, double a, double b)
{
	return x < a ? a : x > b ? b : x;
}
static double Mind (double a, double b)
{
	return a < b ? a : b;
}
static double Maxd (double a, double b)
{
	return a > b ? a : b;
}
static double Hyp2 (double x, double y)
{
	return sqrt (x * x + y * y);
}
static double Hyp3 (double x, double y, double z)
{
	return sqrt (x * x + y * y + z * z);
}
static double Sq (double x)
{
	return x * x;
}

static double GSin (double x)
{
	x -= G_TAU * floor (x / G_TAU + 0.5); // [-pi, pi]
	if (x > G_PI * 0.5)
		x = G_PI - x;
	else if (x < -G_PI * 0.5)
		x = -G_PI - x;
	const double x2 = x * x;
	double		 s = 1.0 / 6227020800.0; // 1/13!
	s = s * x2 - 1.0 / 39916800.0;
	s = s * x2 + 1.0 / 362880.0;
	s = s * x2 - 1.0 / 5040.0;
	s = s * x2 + 1.0 / 120.0;
	s = s * x2 - 1.0 / 6.0;
	s = s * x2 + 1.0;
	return s * x;
}
static double GCos (double x)
{
	return GSin (x + G_PI * 0.5);
}
static double GAtanSmall (double x) // |x| <= 0.42
{
	const double x2 = x * x;
	double		 s = 0.0, term = 1.0;
	for (int k = 0; k < 16; ++k)
	{
		s += term / (2 * k + 1);
		term *= -x2;
	}
	return s * x;
}
static double GAtan (double x)
{
	const bool neg = x < 0;
	if (neg)
		x = -x;
	bool inv = false;
	if (x > 1.0)
	{
		x = 1.0 / x;
		inv = true;
	}
	const double h = x / (1.0 + sqrt (1.0 + x * x)); // atan x = 2 atan h, h <= 0.4143
	double		 a = 2.0 * GAtanSmall (h);
	if (inv)
		a = G_PI * 0.5 - a;
	return neg ? -a : a;
}
static double GAtan2 (double y, double x)
{
	if (x > 0)
		return GAtan (y / x);
	if (x < 0)
		return y >= 0 ? GAtan (y / x) + G_PI : GAtan (y / x) - G_PI;
	return y > 0 ? G_PI * 0.5 : y < 0 ? -G_PI * 0.5 : 0.0;
}
static double GRound (double x)
{
	return floor (x + 0.5);
}

/* ---------------- random ---------------- */

static uint32_t Hash32 (uint32_t a, uint32_t b)
{
	uint32_t h = (a * 0x9E3779B1u) ^ ((b + 0x7F4A7C15u) * 0x85EBCA77u);
	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	h *= 0x297A2D39u;
	h ^= h >> 15;
	return h;
}

typedef struct
{
	uint32_t s;
} grng_t;

static grng_t Rng (uint32_t seed)
{
	grng_t r = {seed};
	return r;
}
static double Rf (grng_t *r)
{
	r->s += 0x6D2B79F5u;
	uint32_t t = r->s;
	t = (t ^ (t >> 15)) * (t | 1u);
	t ^= t + (t ^ (t >> 7)) * (t | 61u);
	return (double)(t ^ (t >> 14)) / 4294967296.0;
}
static double Rr (grng_t *r, double a, double b)
{
	return a + (b - a) * Rf (r);
}
static int Ri (grng_t *r, int a, int b)
{
	return a + (int)floor (Rf (r) * (b - a + 1));
}
static double Rsign (grng_t *r)
{
	return Rf (r) < 0.5 ? -1.0 : 1.0;
}

/* ---------------- noise ---------------- */

typedef struct
{
	uint32_t nseed;
} gnoise_t;

static double VHash (const gnoise_t *g, int ix, int iy, int iz)
{
	uint32_t h = (uint32_t)ix * 374761393u + (uint32_t)iy * 668265263u + (uint32_t)iz * 1274126177u + g->nseed * 1442695041u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= h >> 16;
	return (double)(h & 0xffff) / 32767.5 - 1.0;
}
static double Fade (double f)
{
	return f * f * f * (f * (f * 6 - 15) + 10);
}
static double VNoise (const gnoise_t *g, double x, double y, double z)
{
	const double fx0 = floor (x), fy0 = floor (y), fz0 = floor (z);
	const int	 ix = (int)fx0, iy = (int)fy0, iz = (int)fz0;
	const double ux = Fade (x - fx0), uy = Fade (y - fy0), uz = Fade (z - fz0);
	const double a = VHash (g, ix, iy, iz), b = VHash (g, ix + 1, iy, iz), c = VHash (g, ix, iy + 1, iz), d = VHash (g, ix + 1, iy + 1, iz);
	const double e = VHash (g, ix, iy, iz + 1), f = VHash (g, ix + 1, iy, iz + 1), h1 = VHash (g, ix, iy + 1, iz + 1), h2 = VHash (g, ix + 1, iy + 1, iz + 1);
	const double x1 = a + (b - a) * ux, x2 = c + (d - c) * ux, x3 = e + (f - e) * ux, x4 = h1 + (h2 - h1) * ux;
	const double y1 = x1 + (x2 - x1) * uy, y2 = x3 + (x4 - x3) * uy;
	return y1 + (y2 - y1) * uz;
}
static double Fbm (const gnoise_t *g, double x, double y, double z)
{
	const double s = 1.0 / 170.0;
	return VNoise (g, x * s, y * s, z * s) * 0.62 + VNoise (g, x * s * 2.03 + 17.1, y * s * 2.03, z * s * 2.03) * 0.28 +
		   VNoise (g, x * s * 4.1, y * s * 4.1 + 31.7, z * s * 4.1) * 0.14;
}

static uint32_t H3 (const gnoise_t *g, int ix, int iy, int iz, uint32_t salt)
{
	uint32_t h = ((uint32_t)ix * 0x8da6b343u) ^ ((uint32_t)iy * 0xd8163841u) ^ ((uint32_t)iz * 0xcb1ab31fu) ^ ((salt + g->nseed) * 0x165667b1u);
	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	h *= 0x297A2D39u;
	h ^= h >> 15;
	return h;
}

typedef struct
{
	double	 f1, sx, sy, sz;
	uint32_t id;
} gvor_t;

// Anisotropic cellular noise: F1 in scaled units, the nearest site in world units and its id.
static void Voronoi (const gnoise_t *g, double x, double y, double z, double sx, double sy, double sz, uint32_t salt, gvor_t *out)
{
	const double X = x / sx, Y = y / sy, Z = z / sz;
	const int	 ix = (int)floor (X), iy = (int)floor (Y), iz = (int)floor (Z);
	double		 f1 = 1e9, bx = 0, by = 0, bz = 0;
	uint32_t	 bid = 0;
	for (int k = -1; k <= 1; ++k)
		for (int j = -1; j <= 1; ++j)
			for (int i = -1; i <= 1; ++i)
			{
				const int	   cx = ix + i, cy = iy + j, cz = iz + k;
				const uint32_t h = H3 (g, cx, cy, cz, salt);
				const double   px = cx + 0.1 + 0.8 * ((h & 1023) / 1023.0), py = cy + 0.1 + 0.8 * (((h >> 10) & 1023) / 1023.0),
							 pz = cz + 0.1 + 0.8 * (((h >> 20) & 1023) / 1023.0);
				const double d = Sq (px - X) + Sq (py - Y) + Sq (pz - Z);
				if (d < f1)
				{
					f1 = d;
					bx = px;
					by = py;
					bz = pz;
					bid = h;
				}
			}
	out->f1 = sqrt (f1);
	out->sx = bx * sx;
	out->sy = by * sy;
	out->sz = bz * sz;
	out->id = bid;
}

static double SMax (double a, double b, double k)
{
	if (k <= 0)
		return a > b ? a : b;
	const double h = Clampd (0.5 + 0.5 * (b - a) / k, 0, 1);
	return a + (b - a) * h + k * h * (1 - h);
}
static double SMin (double a, double b, double k)
{
	if (k <= 0)
		return a < b ? a : b;
	const double h = Clampd (0.5 + 0.5 * (b - a) / k, 0, 1);
	return b + (a - b) * h - k * h * (1 - h);
}
static double SegDist2D (double px, double py, double ax, double ay, double bx, double by)
{
	const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
	double		 t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0;
	t = Clampd (t, 0, 1);
	return Hyp2 (ax + dx * t - px, ay + dy * t - py);
}
static double Cross2 (double ox, double oy, double px, double py, double qx, double qy)
{
	return (px - ox) * (qy - oy) - (py - oy) * (qx - ox);
}
static double SegSegDist2D (const double *a, const double *b, const double *c, const double *d)
{
	const double d1 = Cross2 (a[0], a[1], b[0], b[1], c[0], c[1]), d2 = Cross2 (a[0], a[1], b[0], b[1], d[0], d[1]);
	const double d3 = Cross2 (c[0], c[1], d[0], d[1], a[0], a[1]), d4 = Cross2 (c[0], c[1], d[0], d[1], b[0], b[1]);
	if (((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0)))
		return 0;
	return Mind (
		Mind (SegDist2D (a[0], a[1], c[0], c[1], d[0], d[1]), SegDist2D (b[0], b[1], c[0], c[1], d[0], d[1])),
		Mind (SegDist2D (c[0], c[1], a[0], a[1], b[0], b[1]), SegDist2D (d[0], d[1], a[0], a[1], b[0], b[1])));
}

/* ---------------- primitives ---------------- */

enum
{
	GP_ELL,
	GP_CONE,
	GP_BOX,
	GP_CYL,
	GP_TUBE,
	GP_SPINE,
	GP_WEDGE,
	GP_OTUBE,
	GP_ARC
};

// stage 0 air (smooth union, may be noisy), 1 decor ice (smooth), 2 exact fill, 3 late air, 4 walkway
typedef struct
{
	uint8_t type, stage, mat;
	bool	noisy, shaft, structural, decor, mound, has_floor, has_ceil, has_fab, chunk;
	bool	conn;  // round 5: part of a connector tunnel; the macro warp fades out near it, so a doorway's floor is never eaten
	bool	mwarp; // round 5: macro domain warp applies (macro halls only: classic rooms' doorways reach just 40 u inside)
	double	k, amp, famp, scal, facet;
	double	floor, ceil, fa, fb;
	double	bb[6];
	double	cx, cy, cz, rx, ry, rz, c, s;			   // ellipsoid; box and cylinder centres
	double	ax, ay, az, bx, by, bz, r1, r2;			   // cone, tubes, walkway
	double	hx, hy, hz, m[9], r;					   // box (r rounds), tube radius, cylinder rounding
	double	rad, hh;								   // cylinder
	double	ox, oy, oz, ux, uy, uz, L, h, w, over, cs; // wedge; oval tube axis
	double	rw, rh, sx, sy;							   // oval tube
	double	rin, rout, a0, span, zt0, zt1, zb0, zb1;   // arc
	int		ncuts;
	double	cuts[6][4], wa; // broken ice block
} gprim_t;

typedef struct
{
	gprim_t *v;
	int		 n, cap;
} gprims_t;

static gprim_t *PrimNew (gprims_t *list, int type, int stage)
{
	if (list->n == list->cap)
	{
		list->cap = list->cap ? list->cap * 2 : 256;
		list->v = (gprim_t *)realloc (list->v, (size_t)list->cap * sizeof (gprim_t));
	}
	gprim_t *q = &list->v[list->n++];
	memset (q, 0, sizeof (*q));
	q->type = (uint8_t)type;
	q->stage = (uint8_t)stage;
	q->mat = M_ICE;
	q->scal = q->facet = 1.0;
	return q;
}

static gprim_t *Ell (gprims_t *l, int stage, double cx, double cy, double cz, double rx, double ry, double rz, double theta)
{
	gprim_t		*q = PrimNew (l, GP_ELL, stage);
	const double m = Maxd (rx, ry);
	q->cx = cx, q->cy = cy, q->cz = cz, q->rx = rx, q->ry = ry, q->rz = rz;
	q->c = GCos (theta), q->s = GSin (theta);
	const double bb[6] = {cx - m, cy - m, cz - rz, cx + m, cy + m, cz + rz};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
static void SegBox (gprim_t *q, const double *a, const double *b, double m)
{
	for (int i = 0; i < 3; ++i)
	{
		q->bb[i] = Mind (a[i], b[i]) - m;
		q->bb[i + 3] = Maxd (a[i], b[i]) + m;
	}
}
static gprim_t *Cone (gprims_t *l, int stage, const double *a, const double *b, double r1, double r2)
{
	gprim_t *q = PrimNew (l, GP_CONE, stage);
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2], q->r1 = r1, q->r2 = r2;
	SegBox (q, a, b, Maxd (r1, r2));
	return q;
}
static void RotMat (double yaw, double pitch, double roll, double out[9])
{
	const double cy = GCos (yaw), sy = GSin (yaw), cp = GCos (pitch), sp = GSin (pitch), cr = GCos (roll), sr = GSin (roll);
	const double R[9] = {cy * cp, cy * sp * sr - sy * cr, cy * sp * cr + sy * sr, sy * cp, sy * sp * sr + cy * cr, sy * sp * cr - cy * sr, -sp, cp * sr,
						 cp * cr};
	const double T[9] = {R[0], R[3], R[6], R[1], R[4], R[7], R[2], R[5], R[8]};
	memcpy (out, T, sizeof (T));
}
static void BoxBounds (gprim_t *q)
{
	const double e = Hyp3 (q->hx, q->hy, q->hz);
	const double bb[6] = {q->cx - e, q->cy - e, q->cz - e, q->cx + e, q->cy + e, q->cz + e};
	memcpy (q->bb, bb, sizeof (bb));
}
static gprim_t *Box (gprims_t *l, int stage, double cx, double cy, double cz, double hx, double hy, double hz, double yaw, double pitch, double roll)
{
	gprim_t *q = PrimNew (l, GP_BOX, stage);
	q->cx = cx, q->cy = cy, q->cz = cz, q->hx = hx, q->hy = hy, q->hz = hz;
	RotMat (yaw, pitch, roll, q->m);
	BoxBounds (q);
	return q;
}
static gprim_t *Cyl (gprims_t *l, int stage, double cx, double cy, double cz, double rad, double hh)
{
	gprim_t *q = PrimNew (l, GP_CYL, stage);
	q->cx = cx, q->cy = cy, q->cz = cz, q->rad = rad, q->hh = hh, q->r = 8;
	q->mat = M_FILL;
	const double bb[6] = {cx - rad, cy - rad, cz - hh, cx + rad, cy + rad, cz + hh};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
static gprim_t *Tube (gprims_t *l, const double *a, const double *b, double fa, double fb, double r)
{
	gprim_t *q = PrimNew (l, GP_TUBE, 0);
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2], q->fa = fa, q->fb = fb, q->has_fab = true, q->r = r;
	q->k = 24;
	SegBox (q, a, b, r);
	return q;
}
static gprim_t *Spine (gprims_t *l, const double *a, const double *b)
{
	gprim_t *q = PrimNew (l, GP_SPINE, 4);
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2];
	const double m = SPINE_HW + 2;
	const double bb[6] = {Mind (a[0], b[0]) - m, Mind (a[1], b[1]) - m, Mind (a[2], b[2]) - 2,
						  Maxd (a[0], b[0]) + m, Maxd (a[1], b[1]) + m, Maxd (a[2], b[2]) + SPINE_H + 6};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
// A ramp rising h over run L along (ux, uy) from (ox, oy, oz), solid below. Built as a value so a room can try candidates.
static gprim_t WedgeMake (double ox, double oy, double oz, double ux, double uy, double L, double h, double w, double over)
{
	gprim_t q;
	memset (&q, 0, sizeof (q));
	q.type = GP_WEDGE, q.stage = 2, q.mat = M_FILL, q.scal = q.facet = 1.0;
	q.ox = ox, q.oy = oy, q.oz = oz, q.ux = ux, q.uy = uy, q.L = L, q.h = h, q.w = w, q.over = over;
	q.cs = L / Hyp2 (L, h);
	const double ex = ox + ux * (L + over), ey = oy + uy * (L + over);
	const double bb[6] = {Mind (ox, ex) - w, Mind (oy, ey) - w, oz - 44, Maxd (ox, ex) + w, Maxd (oy, ey) + w, oz + h + 4};
	memcpy (q.bb, bb, sizeof (bb));
	return q;
}
static gprim_t *PrimPush (gprims_t *list, const gprim_t *q)
{
	gprim_t *d = PrimNew (list, q->type, q->stage);
	*d = *q;
	return d;
}
static gprim_t *OTube (gprims_t *l, const double *a, const double *b, double rw, double rh)
{
	gprim_t		*q = PrimNew (l, GP_OTUBE, 0);
	const double dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
	double		 L = Hyp3 (dx, dy, dz), Lh = Hyp2 (dx, dy);
	if (L == 0)
		L = 1;
	if (Lh == 0)
		Lh = 1;
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2], q->rw = rw, q->rh = rh;
	q->sx = -dy / Lh, q->sy = dx / Lh, q->ux = dx / L, q->uy = dy / L, q->uz = dz / L;
	q->k = 24;
	SegBox (q, a, b, Maxd (rw, rh));
	return q;
}
static gprim_t *OTubeF (gprims_t *l, const double *a, const double *b, double fa, double fb, double rw, double rh)
{
	gprim_t *q = OTube (l, a, b, rw, rh);
	q->fa = fa, q->fb = fb, q->has_fab = true;
	return q;
}
static gprim_t *
Arc (gprims_t *l, int stage, double cx, double cy, double rin, double rout, double a0, double span, double zt0, double zt1, double zb0, double zb1)
{
	gprim_t		*q = PrimNew (l, GP_ARC, stage);
	const double len = span * (rin + rout) / 2;
	q->cx = cx, q->cy = cy, q->rin = rin, q->rout = rout, q->a0 = a0, q->span = span, q->zt0 = zt0, q->zt1 = zt1, q->zb0 = zb0, q->zb1 = zb1;
	q->cs = len / Hyp2 (len, zt1 - zt0);
	q->mat = M_FILL;
	const double bb[6] = {cx - rout, cy - rout, Mind (zb0, zb1), cx + rout, cy + rout, Maxd (zt0, zt1)};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
static void Noisy (gprim_t *q, double amp, double famp, double k, double scal, double facet)
{
	q->noisy = true;
	q->amp = amp, q->famp = famp, q->k = k, q->scal = scal, q->facet = facet;
}

/* ---------------- signed distances ---------------- */

static double SdEll (const double *p, const gprim_t *q)
{
	const double dx = p[0] - q->cx, dy = p[1] - q->cy, dz = p[2] - q->cz;
	const double u = dx * q->c + dy * q->s, v = -dx * q->s + dy * q->c;
	const double k0 = Hyp3 (u / q->rx, v / q->ry, dz / q->rz);
	const double k1 = Hyp3 (u / (q->rx * q->rx), v / (q->ry * q->ry), dz / (q->rz * q->rz));
	return k1 > 1e-9 ? k0 * (k0 - 1) / k1 : -Mind (q->rx, Mind (q->ry, q->rz));
}
static double Signd (double x)
{
	return x > 0 ? 1 : x < 0 ? -1 : 0;
}
static double SdRoundCone (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay, baz = q->bz - q->az;
	const double l2 = bax * bax + bay * bay + baz * baz, rr = q->r1 - q->r2, a2 = l2 - rr * rr, il2 = 1 / l2;
	const double pax = p[0] - q->ax, pay = p[1] - q->ay, paz = p[2] - q->az;
	const double y = pax * bax + pay * bay + paz * baz, z = y - l2;
	const double xx = pax * l2 - bax * y, xy = pay * l2 - bay * y, xz = paz * l2 - baz * y;
	const double x2 = xx * xx + xy * xy + xz * xz, y2 = y * y * l2, z2 = z * z * l2;
	const double k = Signd (rr) * rr * rr * x2;
	if (Signd (z) * a2 * z2 > k)
		return sqrt (x2 + z2) * il2 - q->r2;
	if (Signd (y) * a2 * y2 < k)
		return sqrt (x2 + y2) * il2 - q->r1;
	return (sqrt (x2 * a2 * il2) + y * rr) * il2 - q->r1;
}
static double SdBox (const gnoise_t *g, const double *p, const gprim_t *q)
{
	double x = p[0], y = p[1], z = p[2];
	if (q->chunk && q->wa > 0)
	{
		const double s = 1.0 / 46.0;
		x += q->wa * VNoise (g, x * s + 3.1, y * s, z * s);
		y += q->wa * VNoise (g, x * s, y * s + 7.7, z * s);
		z += q->wa * 0.6 * VNoise (g, x * s, y * s, z * s + 13.3);
	}
	const double  dx = x - q->cx, dy = y - q->cy, dz = z - q->cz;
	const double *m = q->m;
	const double  ux = m[0] * dx + m[1] * dy + m[2] * dz, uy = m[3] * dx + m[4] * dy + m[5] * dz, uz = m[6] * dx + m[7] * dy + m[8] * dz;
	const double  lx = fabs (ux) - q->hx, ly = fabs (uy) - q->hy, lz = fabs (uz) - q->hz;
	const double  ox = Maxd (lx, 0), oy = Maxd (ly, 0), oz = Maxd (lz, 0);
	double		  d = Hyp3 (ox, oy, oz) + Mind (Maxd (lx, Maxd (ly, lz)), 0) - q->r;
	for (int i = 0; i < q->ncuts; ++i)
		d = Maxd (d, ux * q->cuts[i][0] + uy * q->cuts[i][1] + uz * q->cuts[i][2] - q->cuts[i][3]);
	return d;
}
static double SdCyl (const double *p, const gprim_t *q)
{
	const double a = Hyp2 (p[0] - q->cx, p[1] - q->cy) - (q->rad - q->r), b = fabs (p[2] - q->cz) - (q->hh - q->r);
	return Mind (Maxd (a, b), 0) + Hyp2 (Maxd (a, 0), Maxd (b, 0)) - q->r;
}
static double SdTube (const double *p, const gprim_t *q)
{
	const double pax = p[0] - q->ax, pay = p[1] - q->ay, paz = p[2] - q->az;
	const double bax = q->bx - q->ax, bay = q->by - q->ay, baz = q->bz - q->az;
	const double t = Clampd ((pax * bax + pay * bay + paz * baz) / (bax * bax + bay * bay + baz * baz), 0, 1);
	return Hyp3 (pax - bax * t, pay - bay * t, paz - baz * t) - q->r;
}
static double TubeFloor (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay;
	const double t = Clampd (((p[0] - q->ax) * bax + (p[1] - q->ay) * bay) / (bax * bax + bay * bay + 1e-9), 0, 1);
	return q->fa + (q->fb - q->fa) * t;
}
static double SdSpine (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay, l2 = bax * bax + bay * bay;
	const double t = l2 > 0 ? Clampd (((p[0] - q->ax) * bax + (p[1] - q->ay) * bay) / l2, 0, 1) : 0;
	const double dh = Hyp2 (q->ax + bax * t - p[0], q->ay + bay * t - p[1]) - SPINE_HW;
	const double zf = q->az + (q->bz - q->az) * t;
	const double dv = fabs (p[2] - (zf + 2 + SPINE_H / 2)) - SPINE_H / 2;
	return Mind (Maxd (dh, dv), 0) + Hyp2 (Maxd (dh, 0), Maxd (dv, 0));
}
static double SdWedge (const double *p, const gprim_t *q)
{
	const double dx = p[0] - q->ox, dy = p[1] - q->oy, z = p[2] - q->oz;
	const double t = dx * q->ux + dy * q->uy, s = -dx * q->uy + dy * q->ux;
	const double d1 = -t, d2 = t - (q->L + q->over), d3 = fabs (s) - q->w;
	const double d4 = Maxd ((z - q->h * t / q->L) * q->cs, z - q->h), d5 = -40 - z;
	return Maxd (Maxd (Maxd (d1, d2), Maxd (d3, d4)), d5);
}
static double SdOTube (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay, baz = q->bz - q->az, l2 = bax * bax + bay * bay + baz * baz;
	const double pax = p[0] - q->ax, pay = p[1] - q->ay, paz = p[2] - q->az;
	const double t0 = (pax * bax + pay * bay + paz * baz) / l2, t = Clampd (t0, 0, 1);
	const double ox = pax - bax * t, oy = pay - bay * t, oz = paz - baz * t;
	const double along = (t0 - t) * sqrt (l2);
	const double side = ox * q->sx + oy * q->sy, vert = oz - (ox * q->ux + oy * q->uy) * q->uz;
	const double rm = Mind (q->rw, q->rh);
	const double k = Hyp3 (side / q->rw, vert / q->rh, along / rm);
	return (k - 1) * rm;
}
static double SdArc (const double *p, const gprim_t *q)
{
	const double dx = p[0] - q->cx, dy = p[1] - q->cy, r = Hyp2 (dx, dy);
	double		 da = GAtan2 (dy, dx) - q->a0;
	da -= floor (da / G_TAU) * G_TAU;
	double dang, t;
	if (da <= q->span)
	{
		dang = -Mind (da, q->span - da) * r;
		t = da / q->span;
	}
	else
	{
		dang = Mind (da - q->span, G_TAU - da) * r;
		t = (da - q->span < G_TAU - da) ? 1 : 0;
	}
	const double zt = q->zt0 + (q->zt1 - q->zt0) * t, zb = q->zb0 + (q->zb1 - q->zb0) * t;
	const double dr = Maxd (q->rin - r, r - q->rout);
	const double dz = Maxd ((p[2] - zt) * q->cs, zb - p[2]);
	return Mind (Maxd (dr, Maxd (dang, dz)), 0) + Hyp3 (Maxd (dr, 0), Maxd (dang, 0), Maxd (dz, 0));
}
static double PrimSd (const gnoise_t *g, const double *p, const gprim_t *q)
{
	switch (q->type)
	{
	case GP_ELL:
		return SdEll (p, q);
	case GP_CONE:
		return SdRoundCone (p, q);
	case GP_BOX:
		return SdBox (g, p, q);
	case GP_CYL:
		return SdCyl (p, q);
	case GP_TUBE:
		return SdTube (p, q);
	case GP_SPINE:
		return SdSpine (p, q);
	case GP_WEDGE:
		return SdWedge (p, q);
	case GP_OTUBE:
		return SdOTube (p, q);
	case GP_ARC:
		return SdArc (p, q);
	}
	return 1e9;
}

// Give every fallen ice block fracture cuts and a warp, and sometimes a split-off slab leaning on it.
static void ShatterBlocks (gprims_t *prims, uint32_t seed)
{
	grng_t	  R = Rng (seed);
	const int count = prims->n;
	for (int qi = 0; qi < count; ++qi)
	{
		gprim_t *q = &prims->v[qi];
		if (q->type != GP_BOX || q->mat != M_BLOCK || q->chunk || q->structural)
			continue;
		const double hmin = Mind (q->hx, Mind (q->hy, q->hz));
		q->ncuts = Ri (&R, 4, 6);
		for (int i = 0; i < q->ncuts; ++i)
		{
			const double sx = Rsign (&R), sy = Rsign (&R), sz = Rf (&R) < 0.75 ? 1 : -1;
			// One draw per statement: C leaves the order inside an expression open, and MSVC and gcc differ.
			const double nx = sx * Rr (&R, 0.35, 1), ny = sy * Rr (&R, 0.35, 1), nz = sz * Rr (&R, 0.35, 1);
			double		 n[3] = {nx, ny, nz};
			if (i == 0)
			{
				const int	 ax = Ri (&R, 0, 2);
				const double sg = Rsign (&R);
				for (int k = 0; k < 3; ++k)
					n[k] = k == ax ? sg : Rr (&R, -0.6, 0.6);
			}
			const double L = Hyp3 (n[0], n[1], n[2]);
			for (int k = 0; k < 3; ++k)
				n[k] /= L;
			const double cp = fabs (n[0]) * q->hx + fabs (n[1]) * q->hy + fabs (n[2]) * q->hz;
			q->cuts[i][0] = n[0], q->cuts[i][1] = n[1], q->cuts[i][2] = n[2];
			q->cuts[i][3] = cp * (i == 0 ? Rr (&R, 0.62, 0.8) : Rr (&R, 0.6, 0.82));
		}
		q->chunk = true;
		q->wa = 4 + hmin * 0.2;
		for (int k = 0; k < 3; ++k)
		{
			q->bb[k] -= q->wa;
			q->bb[k + 3] += q->wa;
		}
		q->r = Maxd (q->r, 2);
		if (q->hx > 26 && Rf (&R) < 0.55)
		{
			const double side = Rsign (&R);
			const double ax[3] = {q->m[0], q->m[1], q->m[2]};
			const double f = Rr (&R, 0.35, 0.5), hx = q->hx * f, hy = q->hy * Rr (&R, 0.6, 0.9), hz = q->hz * Rr (&R, 0.5, 0.8);
			const double cx = q->cx + ax[0] * side * (q->hx + hx * 0.55), cy = q->cy + ax[1] * side * (q->hx + hx * 0.55);
			const double yaw = GAtan2 (ax[1], ax[0]) + Rr (&R, -0.5, 0.5);
			const double pitch = side * Rr (&R, 0.25, 0.55), roll = Rr (&R, -0.3, 0.3);
			const double stage = q->stage, k = q->k, z = q->cz - q->hz + hz * 0.8;
			double		 c[2][4] = {{0, 0, 1, hz * Rr (&R, 0.55, 0.8)}, {side * 0.7, Rr (&R, -0.5, 0.5), 0.6, (hx * 0.7 + hz * 0.6) * Rr (&R, 0.6, 0.8)}};
			gprim_t		*sh = Box (prims, (int)stage, cx, cy, z, hx, hy, hz, yaw, pitch, roll);
			q = &prims->v[qi]; // the list may have moved
			sh->mat = M_BLOCK, sh->k = k, sh->r = 2, sh->decor = true, sh->chunk = true, sh->ncuts = 2;
			for (int i = 0; i < 2; ++i)
			{
				const double L = Hyp3 (c[i][0], c[i][1], c[i][2]);
				sh->cuts[i][0] = c[i][0] / L, sh->cuts[i][1] = c[i][1] / L, sh->cuts[i][2] = c[i][2] / L, sh->cuts[i][3] = c[i][3];
			}
			sh->wa = 3 + Mind (hx, Mind (hy, hz)) * 0.14;
			for (int k2 = 0; k2 < 3; ++k2)
			{
				sh->bb[k2] -= sh->wa;
				sh->bb[k2 + 3] += sh->wa;
			}
		}
	}
}

/* ---------------- point lists ---------------- */

typedef struct
{
	double (*p)[3];
	int n, cap;
} gpts_t;

static void PtsPush (gpts_t *l, double x, double y, double z)
{
	if (l->n == l->cap)
	{
		l->cap = l->cap ? l->cap * 2 : 32;
		l->p = (double (*)[3])realloc (l->p, (size_t)l->cap * sizeof (*l->p));
	}
	l->p[l->n][0] = x, l->p[l->n][1] = y, l->p[l->n][2] = z;
	l->n++;
}
static void PtsFree (gpts_t *l)
{
	free (l->p);
	memset (l, 0, sizeof (*l));
}

// spine (walkway) segments; pairs of points
typedef struct
{
	double (*s)[6];
	int n, cap;
} gsegs_t;

static void SegPush (gsegs_t *l, const double *a, const double *b)
{
	if (l->n == l->cap)
	{
		l->cap = l->cap ? l->cap * 2 : 32;
		l->s = (double (*)[6])realloc (l->s, (size_t)l->cap * sizeof (*l->s));
	}
	memcpy (l->s[l->n], a, 3 * sizeof (double));
	memcpy (l->s[l->n] + 3, b, 3 * sizeof (double));
	l->n++;
}
static void SegChain (gsegs_t *l, const double (*pts)[3], int n)
{
	for (int i = 0; i + 1 < n; ++i)
		SegPush (l, pts[i], pts[i + 1]);
}
static void SegsToSpines (const gsegs_t *l, gprims_t *prims, int from)
{
	for (int i = from; i < l->n; ++i)
		Spine (prims, l->s[i], l->s[i] + 3);
}

/* ---------------- mission ---------------- */

enum
{
	A_ARENA,
	A_SPLIT,
	A_STRONGHOLD,
	A_RING,
	A_RIFT,
	A_BREAKDOWN,
	A_ATRIUM,
	A_ENTRANCE,
	A_EXTRACTION,
	A_POCKET,
	A_COUNT
};
static const struct
{
	double ax, ay, r0, r1, H;
} glacier_arch[A_COUNT] = {
	[A_ARENA] = {1.0, 0.82, 360, 430, 280}, [A_SPLIT] = {1.12, 0.72, 380, 440, 300},  [A_STRONGHOLD] = {1.0, 0.86, 360, 420, 290},
	[A_RING] = {1.0, 0.94, 380, 440, 240},	[A_RIFT] = {1.4, 0.4, 400, 470, 440},	  [A_BREAKDOWN] = {1.1, 0.9, 380, 440, 320},
	[A_ATRIUM] = {1.0, 1.0, 470, 530, 330}, [A_ENTRANCE] = {1.0, 0.9, 220, 250, 220}, [A_EXTRACTION] = {1.0, 1.0, 250, 280, 260},
	[A_POCKET] = {1.0, 0.8, 150, 185, 150},
};
static bool FightArch (int a)
{
	return a <= A_BREAKDOWN;
}

enum
{
	LM_ICEFALL,
	LM_CHANDELIER,
	LM_COLUMN,
	LM_POOL,
	LM_SERAC,
	LM_COUNT
};
enum
{
	R_ENTRANCE,
	R_HUB,
	R_GALLERY,
	R_EXTRACTION,
	R_POCKET
};
enum
{
	E_MAIN,
	E_LOOP,
	E_DROP,
	E_POCKET
};
// Room sub-biomes (macro galleries only): which material and dressing a room carries.
enum
{
	SB_WORKSHOP, // excavated Workshop strata + scarred ice + basalt footings + snowdrifts
	SB_CREVASSE, // deep translucent cyan ice walls + dense icicle curtains + crisp ice pillars
	SB_BASALT,	 // indestructible Nordic basalt ribs, outcrops and buttresses piercing ice
	SB_AGARTHA,	 // ancient weathered basalt-ice walls + basalt monoliths + faint crevice glints
	SB_COUNT
};
// Macro cavern families (lab_macro): they replace a gallery's ellipsoid when the lab asks.
enum
{
	MK_CLASSIC,
	MK_TERRACE,
	MK_CATHEDRAL,
	MK_WELL,
	MK_CHASM,
	MK_SHAFT,
	MK_COUNT
};
static const struct
{
	double ax, ay, H, low; // footprint axes, height, how far the floor may reach below z0 (reserved in the vertical layout)
} macro_arch[MK_COUNT] = {
	[MK_CLASSIC] = {0, 0, 0, 64},		   [MK_TERRACE] = {1.28, 0.82, 480, 144}, [MK_CATHEDRAL] = {1.48, 0.54, 620, 64},
	[MK_WELL] = {1.04, 0.96, 560, 192},	   [MK_CHASM] = {1.32, 0.78, 560, 204},	  [MK_SHAFT] = {0.92, 0.92, 660, 112},
};

#define GMAX_NODES	 12
#define GMAX_EDGES	 24
#define GMAX_PORTALS 16
#define GMAX_ROUTE	 16

typedef struct
{
	int	   edge, other, kind;
	bool   arrival;
	double phi, lvl, pos[3], dir[2], inner[3];
} gportal_t;

typedef struct
{
	int		  id, role, arche, tier, top_tier, lm_type, macro_kind, subbiome;
	bool	  objective, placed;
	double	  R, ax, ay, H, reff, z0, balc, x, y, theta;
	gportal_t portals[GMAX_PORTALS];
	int		  nportals, view_portal;
} gnode_t;

typedef struct
{
	int	 a, b, kind, hub_level; // hub_level: 0 unset, 1 balcony, 2 floor
	bool merged;				// macro caves: this main connector is a wide double-chamber breach, not a tunnel
	bool fused;					// ... and the two rooms overlap in plan (same floor height): no tunnel at all, just a lens of shared vault
} gedge_t;

typedef struct
{
	gnode_t nodes[GMAX_NODES];
	gedge_t edges[GMAX_EDGES];
	int		route[GMAX_ROUTE];
	int		nnodes, nedges, nroute, braids;
} gmission_t;

typedef struct
{
	uint32_t seed, attempt;
	double	 warp, rough, facet, scallop;
	int		 galleries, loops, drops, pockets, tiers;
	bool	 shape, braids, decor, windows, rift_galleries, terraces, nooks, formations;
	double	 half[3]; // region half extents in the layout frame
	int		 turn;
	bool     wide_atrium, doglegs;
	int      macro_mode; // lab_macro: 0 classic, 1 mixed families, 2..6 one family
	double   tunnel_scale, gallery_scale, entry_scale;
	int      hub_override, arrival;
	bool	 big; // a region wider than drgbox's (the drgbig shell): one more gallery, larger and taller rooms
	int		 layout_rank;	// tall caves: use the Nth best of the layout trials (a fallback when the best one's tunnels do not connect)
	bool	 roomy;			// a tall macro cave in a region 14 chunks or wider (drgtall, 15 x 15 x 11): arena-size rooms, wider tunnels, standing cover
	bool	 tall_vertical; // lab_vertical: a macro cave in a region about as tall as it is wide (11 chunks): stacked rooms and steep spiral connectors
} gparams_t;

static int AddNode (gmission_t *m, int role, int arche, int tier)
{
	gnode_t *n = &m->nodes[m->nnodes];
	memset (n, 0, sizeof (*n));
	n->id = m->nnodes++;
	n->role = role, n->arche = arche, n->tier = tier;
	return n->id;
}
static void AddEdge (gmission_t *m, int a, int b, int kind, int hub_level)
{
	gedge_t *e = &m->edges[m->nedges++];
	e->a = a, e->b = b, e->kind = kind, e->hub_level = hub_level, e->merged = e->fused = false;
}
static bool HasEdge (const gmission_t *m, int a, int b)
{
	for (int i = 0; i < m->nedges; ++i)
		if ((m->edges[i].a == a && m->edges[i].b == b) || (m->edges[i].a == b && m->edges[i].b == a))
			return true;
	return false;
}

static void RampTiers (gmission_t *m, grng_t *R, const int *list, int n, int t0, int t1)
{
	int t = t0;
	for (int i = 0; i < n; ++i)
	{
		const int left = n - 1 - i;
		if (i == n - 1)
			t = t1;
		else if (t1 - t > left)
			t++;
		else if (t < t1 && Rf (R) < (double)(t1 - t0) / (n > 1 ? n : 1))
			t++;
		m->nodes[list[i]].tier = t < t1 ? t : t1;
	}
}

// True when rooms i and j are the fused pair of a macro cave (they overlap in plan on purpose).
static bool Fused (const gmission_t *m, int i, int j)
{
	for (int k = 0; k < m->nedges; ++k)
		if (m->edges[k].fused && ((m->edges[k].a == i && m->edges[k].b == j) || (m->edges[k].a == j && m->edges[k].b == i)))
			return true;
	return false;
}

// Round 5/8: main connectors of a macro cave become merged double chambers. Ranking: two galleries on the same tier (any macro
// archetype) fuse outright and overlap in plan; then gallery pairs on adjacent tiers keep their tunnel, widened into a vaulted
// breach with a gentle ramp or spine; then hub pairs; a smaller gap wins and an earlier edge wins ties. A cave with four or more
// galleries merges up to two vertex-disjoint pairs. No random draws.
#define FUSE_K 0.72 // fused halls sit at this fraction of the sum of their radii (about 28 % overlap)
static int PickMerged (gmission_t *m, int taken_a, int taken_b, bool allow_fuse, unsigned long long skip)
{
	int	 best = -1, best_rank = 1000;
	bool best_fused = false;
	for (int k = 0; k < m->nedges; ++k)
	{
		const gedge_t *e = &m->edges[k];
		if (e->kind != E_MAIN || e->merged || (skip >> k & 1))
			continue;
		if (e->a == taken_a || e->a == taken_b || e->b == taken_a || e->b == taken_b)
			continue;
		const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
		const bool	   gal = a->role == R_GALLERY && b->role == R_GALLERY;
		if (!gal && (!allow_fuse || (a->role != R_GALLERY && b->role != R_GALLERY))) // the second pair must join two galleries
			continue;
		const int  gap = a->tier > b->tier ? a->tier - b->tier : b->tier - a->tier;
		if (!allow_fuse && gap > 0) // a second pair must be level, so its breach sits on one floor
			continue;
		// terraces and shafts stagger their doorways by up to 160 u: they merge through a widened tunnel but never overlap outright
		const bool level0 = a->macro_kind != MK_TERRACE && a->macro_kind != MK_SHAFT && b->macro_kind != MK_TERRACE && b->macro_kind != MK_SHAFT;
		const bool fuse = allow_fuse && gal && gap == 0 && level0 && a->macro_kind && b->macro_kind;
		const int  rank = fuse ? 0 : gal && gap <= 1 ? 50 + gap : gal ? 100 + gap : 200 + gap;
		if (rank < best_rank)
			best = k, best_rank = rank, best_fused = fuse;
	}
	if (best >= 0)
		m->edges[best].merged = true, m->edges[best].fused = best_fused;
	return best;
}
static void MarkMerged (gmission_t *m)
{
	PickMerged (m, -1, -1, true, 0);
}

// Main route visits the hub twice: entrance -> hub balcony -> G1..Gm -> hub floor -> G(m+1).. -> extraction.
static void BuildMission (gmission_t *m, const gparams_t *P, grng_t *R)
{
	memset (m, 0, sizeof (*m));
	const int ent = AddNode (m, R_ENTRANCE, A_ENTRANCE, 0);
	const int hub = AddNode (m, R_HUB, A_ATRIUM, 0);
	int		  bag[6], nbag = 0, gal[8], ngal = 0;
	for (int i = 0; i < P->galleries; ++i)
	{
		if (!nbag)
		{
			for (int k = 0; k < 6; ++k)
				bag[k] = k;
			nbag = 6;
			for (int j = nbag - 1; j > 0; --j)
			{
				const int k = Ri (R, 0, j), tmp = bag[j];
				bag[j] = bag[k], bag[k] = tmp;
			}
		}
		int a = bag[--nbag];
		if (nbag && ngal && a == m->nodes[gal[ngal - 1]].arche)
		{
			const int b = bag[--nbag];
			bag[nbag++] = a;
			a = b;
		}
		gal[ngal++] = AddNode (m, R_GALLERY, a, 0);
	}
	if (P->macro_mode > 0)
	{
		// A private stream, so the mission graph below draws exactly what it would without macro rooms.
		grng_t MR = Rng (Hash32 (P->seed, 0x4d4143u));
		int	   macro_bag[5], nmacro = 0, last = 0;
		for (int i = 0; i < ngal; ++i)
		{
			int k = P->macro_mode - 1;
			if (P->macro_mode == 1)
			{
				if (!nmacro)
				{
					for (int j = 0; j < 5; ++j)
						macro_bag[j] = j + 1;
					nmacro = 5;
					for (int j = nmacro - 1; j > 0; --j)
					{
						const int r = Ri (&MR, 0, j), tmp = macro_bag[j];
						macro_bag[j] = macro_bag[r], macro_bag[r] = tmp;
					}
				}
				k = macro_bag[--nmacro];
				if (k == last)
				{
					if (nmacro)
					{
						const int other = macro_bag[--nmacro];
						macro_bag[nmacro++] = k;
						k = other;
					}
					else
						k = k % 5 + 1;
				}
			}
			m->nodes[gal[i]].macro_kind = k;
			last = k;
		}
		// Sub-biomes from a shuffled bag of the four, never the same twice in a row.
		int sb_bag[SB_COUNT], nsb = 0, sb_last = -1;
		for (int i = 0; i < ngal; ++i)
		{
			if (!nsb)
			{
				for (int j = 0; j < SB_COUNT; ++j)
					sb_bag[j] = j;
				nsb = SB_COUNT;
				for (int j = nsb - 1; j > 0; --j)
				{
					const int r = Ri (&MR, 0, j), tmp = sb_bag[j];
					sb_bag[j] = sb_bag[r], sb_bag[r] = tmp;
				}
			}
			int k = sb_bag[--nsb];
			if (k == sb_last)
			{
				if (nsb)
				{
					const int other = sb_bag[--nsb];
					sb_bag[nsb++] = k;
					k = other;
				}
				else
					k = (k + 1) % SB_COUNT;
			}
			m->nodes[gal[i]].subbiome = k;
			sb_last = k;
		}
	}
	const int ext = AddNode (m, R_EXTRACTION, A_EXTRACTION, 0);
	const int G = ngal, split = G <= 1 ? G : G == 2 ? 2 : Ri (R, 2, G - 1);
	int		 *route = m->route, nr = 0;
	route[nr++] = ent, route[nr++] = hub;
	for (int i = 0; i < split; ++i)
		route[nr++] = gal[i];
	route[nr++] = hub;
	for (int i = split; i < G; ++i)
		route[nr++] = gal[i];
	route[nr++] = ext;
	m->nroute = nr;
	for (int i = 0; i + 1 < nr; ++i)
	{
		int lvl = 0;
		if (route[i] == hub)
			lvl = i == 1 ? 1 : 2;
		if (route[i + 1] == hub)
			lvl = i + 1 == 1 ? 1 : 2;
		AddEdge (m, route[i], route[i + 1], E_MAIN, lvl);
	}
	const int T = P->tiers > 1 ? P->tiers : 1, hub_top = 0, hub_bot = T - 1 < 1 ? T - 1 : 1;
	m->nodes[hub].tier = hub_bot, m->nodes[hub].top_tier = hub_top;
	RampTiers (m, R, gal, split, hub_top, hub_bot);
	int rest[9], nrest = 0;
	for (int i = split; i < G; ++i)
		rest[nrest++] = gal[i];
	rest[nrest++] = ext;
	RampTiers (m, R, rest, nrest, hub_bot, T - 1);
	// objectives: two galleries
	int order[8];
	memcpy (order, gal, sizeof (int) * G);
	for (int j = G - 1; j > 0; --j)
	{
		const int k = Ri (R, 0, j), tmp = order[j];
		order[j] = order[k], order[k] = tmp;
	}
	for (int i = 0; i < G && i < 2; ++i)
		m->nodes[order[i]].objective = true;
	// loops: parallel routes skipping one or two rooms of the route
	for (int l = 0; l < P->loops; ++l)
		for (int tries = 0; tries < 20; ++tries)
		{
			const int i = Ri (R, 0, nr - 3), j0 = i + Ri (R, 2, 3), j = j0 < nr - 1 ? j0 : nr - 1;
			const int a = route[i], b = route[j];
			if (a == b || HasEdge (m, a, b) || (i == 0 && j == nr - 1))
				continue;
			AddEdge (m, a, b, E_LOOP, 0);
			break;
		}
	// one-way drop shortcuts from a higher room to a later, lower one
	for (int l = 0; l < P->drops; ++l)
	{
		int cands[64][2], nc = 0;
		for (int i = 0; i < nr; ++i)
			for (int j = i + 2; j < nr; ++j)
				if (nc < 64 && m->nodes[route[j]].tier > m->nodes[route[i]].tier && route[i] != route[j] && !HasEdge (m, route[i], route[j]) && route[i] != hub)
					cands[nc][0] = route[i], cands[nc][1] = route[j], nc++;
		if (!nc)
			break;
		const int c = (int)floor (Rf (R) * nc);
		AddEdge (m, cands[c][0], cands[c][1], E_DROP, 0);
	}
	// supply pockets: dead ends off galleries
	for (int l = 0; l < P->pockets && G; ++l)
	{
		const int g = gal[(int)floor (Rf (R) * G)];
		const int p = AddNode (m, R_POCKET, A_POCKET, m->nodes[g].tier);
		AddEdge (m, g, p, E_POCKET, 0);
	}
	if (P->macro_mode > 0)
		MarkMerged (m);
}

// floor height where edge e meets room n (hub edges land on the balcony or the floor)
static double EdgeLevel (const gmission_t *m, const gnode_t *n, const gedge_t *e)
{
	if (n->role != R_HUB || n->balc == 0)
		return 0;
	const gnode_t *o = &m->nodes[e->a == n->id ? e->b : e->a];
	const int	   lvl = e->hub_level ? e->hub_level : o->tier <= n->top_tier ? 1 : 2;
	return lvl == 1 ? n->balc : 0;
}

static double RadiusAt (const gnode_t *n, double phi)
{
	const double a = phi - n->theta, rx = n->R * n->ax, ry = n->R * n->ay;
	return 1 / sqrt (Sq (GCos (a) / rx) + Sq (GSin (a) / ry));
}
static void ToWorld (const gnode_t *n, double u, double v, double *out)
{
	const double c = GCos (n->theta), s = GSin (n->theta);
	out[0] = n->x + u * c - v * s;
	out[1] = n->y + u * s + v * c;
}
static void ToLocal (const gnode_t *n, double x, double y, double *u, double *v)
{
	const double c = GCos (n->theta), s = GSin (n->theta), dx = x - n->x, dy = y - n->y;
	*u = dx * c + dy * s;
	*v = -dx * s + dy * c;
}

// Floor-to-floor step between tiers. Classic caves keep TIER_DZ; macro caves spread over the region's height.
static double TierDz (const gparams_t *P)
{
	if (P->macro_mode == 0)
		return TIER_DZ;
	if (P->tall_vertical)
		return 580.0;
	return P->half[2] >= 1500.0 ? 264.0 : 208.0;
}

static double RestLen (const gmission_t *m, const gedge_t *e, const gparams_t *P)
{
	const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
	if (e->fused)
		return (a->reff + b->reff) * FUSE_K; // the two halls overlap
	double dz = fabs (a->z0 + EdgeLevel (m, a, e) - b->z0 - EdgeLevel (m, b, e));
	if (a->macro_kind || b->macro_kind)
	{
		// Terraces and shafts stagger their portals up and down by as much as this; the other halls keep level 0.
		const bool stagger = a->macro_kind == MK_TERRACE || a->macro_kind == MK_SHAFT || b->macro_kind == MK_TERRACE || b->macro_kind == MK_SHAFT;
		dz += stagger ? 160 : 40;
	}
	const double   min_run = e->kind == E_DROP ? 160 : dz * 2.1 + 120; // ~25 degree tunnels
	const double rest = a->reff + b->reff + Maxd (e->kind == E_LOOP ? 380 : 200, min_run);
	// Steep stacked rooms stay close in plan: the connector coils down between them (HelixPlan/SpiralPlan) instead of stretching out
	return P->tall_vertical ? Mind (rest, a->reff + b->reff + 750 + 0.3 * dz) : rest;
}

// Force layout. The rooms also keep inside the region: half[] is the region's half size in this frame.
static void NodeZ (const gnode_t *n, double *lo, double *hi)
{
	*lo = n->z0 - macro_arch[n->macro_kind].low;
	*hi = n->z0 + n->H + (n->role == R_ENTRANCE ? 420 : 0);
}
// trial > 0 (tall caves) draws its starting arrangement from a private stream: same room sizes, a different shuffle.
static void LayoutOnce (gmission_t *m, grng_t *R, const gparams_t *P, int trial)
{
	const double tdz = TierDz (P);
	int hub = -1;
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		n->R = Rr (R, glacier_arch[n->arche].r0, glacier_arch[n->arche].r1);
		n->ax = glacier_arch[n->arche].ax, n->ay = glacier_arch[n->arche].ay, n->H = glacier_arch[n->arche].H;
		if (P->big && n->role == R_GALLERY)
		{
			n->R *= P->tall_vertical ? (n->macro_kind == MK_SHAFT ? 1.4 : 1.0) : 1.35 * P->gallery_scale, n->H *= 1.25 * P->gallery_scale; // tall caves: smaller footprints, so floors can stack
			if (P->roomy) // three sizes, so the rooms of one cave differ
				n->R *= 1.6 + 0.25 * (Hash32 (P->seed, 6100 + n->id) % 3);
		}
		if (n->role == R_ENTRANCE)
		{
			n->R *= P->entry_scale, n->H *= P->entry_scale;
			if (P->arrival)
				n->R = 720 + 160 * (P->entry_scale - 1), n->H = 540 + 92 * (P->entry_scale - 1);
		}
		// Expand the layout footprint before routing the portals and balcony.
		if (P->wide_atrium && n->role == R_HUB)
			n->R *= P->roomy ? 1.7 : P->tall_vertical ? 1.5 : 1.9;
		if (n->macro_kind)
		{
			// Footprint and height of the true silhouette, before the force layout sees it.
			const int k = n->macro_kind;
			n->ax = macro_arch[k].ax, n->ay = macro_arch[k].ay;
			n->H = Mind (macro_arch[k].H * (P->big ? 1.25 * P->gallery_scale : 1) * (P->roomy ? 1.2 : 1), 2 * P->half[2] - 480);
		}
		n->reff = n->R * Maxd (n->ax, n->ay);
		n->z0 = -n->tier * tdz;
		if (n->role == R_HUB)
		{
			hub = i;
			n->balc = (n->tier - n->top_tier) * tdz;
			if (P->tall_vertical)
				n->balc = Mind (n->balc, 420.0); // keep the atrium's helix gentle
			n->H = (P->wide_atrium ? 600 : glacier_arch[n->arche].H) + n->balc + (n->balc > 0 && P->terraces ? 170 : 0);
		}
	}
	grng_t	 TR = Rng (Hash32 (P->seed, 0x4c415900u + (uint32_t)trial)), *PR = trial ? &TR : R;
	double	 ang = Rf (PR) * G_TAU, x = 0, y = 0;
	gnode_t *prev = NULL;
	for (int i = 0; i < m->nroute; ++i)
	{
		gnode_t *n = &m->nodes[m->route[i]];
		if (n->placed)
		{
			prev = n;
			continue;
		}
		if (prev)
		{
			ang = prev->id == hub && i > 2 ? ang + G_PI * Rr (PR, 0.5, 0.9) : ang + Rr (PR, -0.9, 0.9);
			const double L = prev->reff + n->reff + 300;
			x = prev->x + GCos (ang) * L, y = prev->y + GSin (ang) * L;
		}
		n->x = x, n->y = y, n->placed = true;
		prev = n;
	}
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		if (n->placed)
			continue;
		const gnode_t *p = NULL;
		for (int k = 0; k < m->nedges && !p; ++k)
			if (m->edges[k].a == i || m->edges[k].b == i)
				p = &m->nodes[m->edges[k].a == i ? m->edges[k].b : m->edges[k].a];
		const double a = Rf (PR) * G_TAU;
		n->x = p->x + GCos (a) * (p->reff + n->reff + 250), n->y = p->y + GSin (a) * (p->reff + n->reff + 250), n->placed = true;
	}
	const int N = m->nnodes;
	// tall caves are laid out in 3D: rooms whose vertical extents (plus a rock cushion) are disjoint may stack in plan
	double vlo[GMAX_NODES], vhi[GMAX_NODES];
	for (int i = 0; i < N; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		vlo[i] = n->z0 - macro_arch[n->macro_kind].low;
		vhi[i] = n->z0 + n->H + (n->role == R_ENTRANCE ? 420 : 0);
	}
	// Tall caves are tight: run the solver again, with firmer tunnel clearance, until no tunnel crosses a room that shares its height.
	const int passes = P->tall_vertical ? 6 : 1;
	for (int pass = 0; pass < passes; ++pass)
	{
	for (int it = 0; it < 500; ++it)
	{
		const double cool = pass ? 0.4 * (1 - it / 500.0) : 1 - it / 600.0;
		double		 fx[GMAX_NODES] = {0}, fy[GMAX_NODES] = {0};
		for (int k = 0; k < m->nedges; ++k)
		{
			const gedge_t *e = &m->edges[k];
			if (e->kind == E_DROP)
				continue;
			const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
			const double   dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, r = RestLen (m, e, P);
			double		   f = 0;
			if (d < r)
				f = (d - r) * 0.5;
			else if (d > r * 1.25)
				f = (d - r * 1.25) * 0.12;
			fx[e->a] += f * dx / d, fy[e->a] += f * dy / d, fx[e->b] -= f * dx / d, fy[e->b] -= f * dy / d;
		}
		for (int i = 0; i < N; ++i)
			for (int j = i + 1; j < N; ++j)
			{
				const gnode_t *a = &m->nodes[i], *b = &m->nodes[j];
				if (P->tall_vertical && (vlo[i] > vhi[j] + 240 || vlo[j] > vhi[i] + 240))
					continue;
				const double   dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, md = (a->reff + b->reff) * (P->macro_mode > 0 && Fused (m, i, j) ? FUSE_K : 1.0) + (P->macro_mode > 0 && Fused (m, i, j) ? 0 : 180);
				if (d < md)
				{
					const double f = (md - d) * 0.5;
					fx[i] -= f * dx / d, fy[i] -= f * dy / d, fx[j] += f * dx / d, fy[j] += f * dy / d;
				}
			}
		// keep tunnels from passing through other rooms
		for (int k = 0; k < m->nedges; ++k)
		{
			const gedge_t *e = &m->edges[k];
			const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
			for (int i = 0; i < N; ++i)
			{
				if (i == e->a || i == e->b || e->fused)
					continue;
				if (P->tall_vertical)
				{
					const double za = a->z0 + EdgeLevel (m, a, e), zb = b->z0 + EdgeLevel (m, b, e);
					if (vlo[i] > Maxd (za, zb) + 380 || vhi[i] < Mind (za, zb) - 200) // a tunnel's own height, portal levels of up to +-176 and rock overhead
						continue;
				}
				const gnode_t *n = &m->nodes[i];
				const double   dx = b->x - a->x, dy = b->y - a->y, l2 = dx * dx + dy * dy;
				const double   t = Clampd (((n->x - a->x) * dx + (n->y - a->y) * dy) / l2, 0, 1);
				const double   qx = n->x - (a->x + dx * t), qy = n->y - (a->y + dy * t), d = Hyp2 (qx, qy) + 1e-6, md = n->reff * (n->macro_kind ? 1.15 : 1.0) + 150 + (P->macro_mode > 0 ? 0.45 * P->tunnel_scale * 84 : 0) + pass * 60.0; // macro caves: room for the tunnel's own width
				if (d < md)
				{
					const double f = (md - d) * 0.35 * (1 + 0.8 * pass);
					fx[i] += f * qx / d, fy[i] += f * qy / d;
					fx[e->a] -= f * qx / d * 0.5, fy[e->a] -= f * qy / d * 0.5, fx[e->b] -= f * qx / d * 0.5, fy[e->b] -= f * qy / d * 0.5;
				}
			}
		}
		if (hub >= 0) // gentle pull toward the hub so the rooms ring it
			for (int i = 0; i < N; ++i)
			{
				const gnode_t *n = &m->nodes[i], *h = &m->nodes[hub];
				if (i == hub || n->role == R_POCKET)
					continue;
				const double dx = h->x - n->x, dy = h->y - n->y, d = Hyp2 (dx, dy) + 1e-6, r = P->tall_vertical ? 400.0 : h->reff + n->reff + 420;
				if (d > r)
				{
					const double f = (d - r) * (P->tall_vertical ? 0.12 : 0.06);
					fx[i] += f * dx / d, fy[i] += f * dy / d;
				}
			}
		// the region: centre the rooms' footprint, then push back anything that crosses its edge
		double lo[2] = {1e18, 1e18}, hi[2] = {-1e18, -1e18};
		for (int i = 0; i < N; ++i)
		{
			const gnode_t *n = &m->nodes[i];
			lo[0] = Mind (lo[0], n->x - n->reff), hi[0] = Maxd (hi[0], n->x + n->reff);
			lo[1] = Mind (lo[1], n->y - n->reff), hi[1] = Maxd (hi[1], n->y + n->reff);
		}
		const double cx = (lo[0] + hi[0]) / 2, cy = (lo[1] + hi[1]) / 2;
		for (int i = 0; i < N; ++i)
		{
			gnode_t		*n = &m->nodes[i];
			double ex = P->half[0] - 200 - n->reff, ey = P->half[1] - 200 - n->reff;
			if (P->tall_vertical) // a compact column: the footprint stays near 3200-4200 across while the floors drop 2500+
				ex = Maxd (0.0, Mind (P->half[0] - 200, 1850.0) - n->reff), ey = Maxd (0.0, Mind (P->half[1] - 200, 1850.0) - n->reff);
			n->x -= cx, n->y -= cy;
			if (n->x > ex)
				fx[i] -= (n->x - ex) * 0.6;
			if (n->x < -ex)
				fx[i] += (-ex - n->x) * 0.6;
			if (n->y > ey)
				fy[i] -= (n->y - ey) * 0.6;
			if (n->y < -ey)
				fy[i] += (-ey - n->y) * 0.6;
		}
		for (int i = 0; i < N; ++i)
		{
			gnode_t		*n = &m->nodes[i];
			const double fl = Hyp2 (fx[i], fy[i]), mv = Mind (80, fl) * cool, l = fl + 1e-9;
			n->x += fx[i] / l * mv, n->y += fy[i] / l * mv;
		}
		if (P->tall_vertical && it >= 120)
			// Hard limits, projected after each step: a steep connector needs plan distance to coil in, and rooms that share height must not overlap.
			for (int sweep = 0; sweep < 2; ++sweep)
			{
				for (int k = 0; k < m->nedges; ++k)
				{
					const gedge_t *e = &m->edges[k];
					gnode_t		  *a = &m->nodes[e->a], *b = &m->nodes[e->b];
					const double   dz = fabs (a->z0 + EdgeLevel (m, a, e) - b->z0 - EdgeLevel (m, b, e));
					if (e->kind == E_DROP || dz <= 130 || e->fused)
						continue;
					const double dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, dmin = a->reff + b->reff + 450 + 0.4 * dz;
					if (d < dmin)
					{
						const double f = (dmin - d) * 0.5;
						a->x -= f * dx / d, a->y -= f * dy / d, b->x += f * dx / d, b->y += f * dy / d;
					}
				}
				for (int i = 0; i < N; ++i)
					for (int j = i + 1; j < N; ++j)
					{
						if (vlo[i] > vhi[j] + 240 || vlo[j] > vhi[i] + 240)
							continue;
						gnode_t		*a = &m->nodes[i], *b = &m->nodes[j];
						const double dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, dmin = Fused (m, i, j) ? FUSE_K * (a->reff + b->reff) : a->reff + b->reff + 180;
						if (d < dmin)
						{
							const double f = (dmin - d) * 0.5;
							a->x -= f * dx / d, a->y -= f * dy / d, b->x += f * dx / d, b->y += f * dy / d;
						}
					}
			}
	}
	if (pass + 1 < passes)
	{
		bool crossing = false;
		for (int k = 0; k < m->nedges && !crossing; ++k)
		{
			const gedge_t *e = &m->edges[k];
			const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
			const double   za = a->z0 + EdgeLevel (m, a, e), zb = b->z0 + EdgeLevel (m, b, e);
			for (int i = 0; i < N && !crossing; ++i)
			{
				const gnode_t *n = &m->nodes[i];
				if (i == e->a || i == e->b || e->fused || vlo[i] > Maxd (za, zb) + 380 || vhi[i] < Mind (za, zb) - 200)
					continue;
				crossing = SegDist2D (n->x, n->y, a->x, a->y, b->x, b->y) < n->reff * (n->macro_kind ? 1.1 : 1.0) + 100;
			}
		}
		if (!crossing)
			break;
	}
	}
	if (P->macro_mode > 0)
		// the springs can win against the soft region force: a hall must never end up outside the grid
		for (int i = 0; i < N; ++i)
		{
			gnode_t		*n = &m->nodes[i];
			const double ex = Maxd (0.0, P->half[0] - 140 - n->reff), ey = Maxd (0.0, P->half[1] - 140 - n->reff);
			n->x = Clampd (n->x, -ex, ex), n->y = Clampd (n->y, -ey, ey);
		}
	// orientation: long axis along the through-direction (predecessor -> successor)
	for (int i = 0; i < N; ++i)
	{
		gnode_t *n = &m->nodes[i];
		int		 nb[GMAX_EDGES], nnb = 0;
		for (int k = 0; k < m->nedges; ++k)
			if (m->edges[k].a == i || m->edges[k].b == i)
				nb[nnb++] = m->edges[k].a == i ? m->edges[k].b : m->edges[k].a;
		if (n->role == R_HUB)
			n->theta = 0;
		else if (nnb >= 2)
			n->theta = GAtan2 (m->nodes[nb[1]].y - m->nodes[nb[0]].y, m->nodes[nb[1]].x - m->nodes[nb[0]].x);
		else if (nnb == 1)
			n->theta = GAtan2 (m->nodes[nb[0]].y - n->y, m->nodes[nb[0]].x - n->x);
		else
			n->theta = 0;
	}
	// the fused pair: with the final orientations known, slide the two halls together until their real walls interpenetrate by ~20 %
	if (P->macro_mode > 0)
		for (int k = 0; k < m->nedges; ++k)
		{
			const gedge_t *e = &m->edges[k];
			if (!e->fused)
				continue;
			gnode_t		*a = &m->nodes[e->a], *b = &m->nodes[e->b];
			const double dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, phi = GAtan2 (dy, dx);
			const double ra = RadiusAt (a, phi), rb = RadiusAt (b, phi + G_PI), want = FUSE_K * (ra + rb);
			const double move = (d - want) * 0.5; // positive: pull together, negative: push apart
			a->x += dx / d * move, a->y += dy / d * move, b->x -= dx / d * move, b->y -= dy / d * move;
		}
	// vertical: centre the rooms' span in the region
	double zlo = 1e18, zhi = -1e18;
	for (int i = 0; i < N; ++i)
	{
		zlo = Mind (zlo, m->nodes[i].z0 - macro_arch[m->nodes[i].macro_kind].low);
		// a macro cave's entrance drops a shaft above its ceiling (GridFrom reserves H + 420)
		zhi = Maxd (zhi, m->nodes[i].z0 + m->nodes[i].H + (P->macro_mode > 0 && m->nodes[i].role == R_ENTRANCE ? 420 : 40));
	}
	if (P->macro_mode > 0 && zhi - zlo > 2 * P->half[2] - 128)
	{
		// too tall for the region: squeeze the floors toward the middle so every room and the shaft still fit
		double zmin = 1e18, zmax = -1e18;
		for (int i = 0; i < N; ++i)
			zmin = Mind (zmin, m->nodes[i].z0), zmax = Maxd (zmax, m->nodes[i].z0);
		const double excess = zhi - zlo - (2 * P->half[2] - 128), sq = Clampd (1.0 - excess / Maxd (1.0, zmax - zmin), 0.5, 1.0);
		for (int i = 0; i < N; ++i)
			m->nodes[i].z0 *= sq, m->nodes[i].balc *= sq;
		zlo = 1e18, zhi = -1e18;
		for (int i = 0; i < N; ++i)
		{
			zlo = Mind (zlo, m->nodes[i].z0 - macro_arch[m->nodes[i].macro_kind].low);
			zhi = Maxd (zhi, m->nodes[i].z0 + m->nodes[i].H + (m->nodes[i].role == R_ENTRANCE ? 420 : 40));
		}
	}
	double shift = -floor ((zlo + zhi) / 32) * 16;
	if (zhi + shift > P->half[2] - 48)
		shift = P->half[2] - 48 - zhi;
	if (zlo + shift < -P->half[2] + 48)
		shift = -P->half[2] + 48 - zlo;
	for (int i = 0; i < N; ++i)
		m->nodes[i].z0 += shift;
}

// How badly a tall layout would hurt its tunnels: rooms overlapping in plan while sharing height, tunnels running through rooms
// that share their height, connectors with too little plan distance for their drop, and the footprint's width.
static double LayoutPenalty (const gmission_t *m, const gparams_t *P)
{
	const int N = m->nnodes;
	double	  vlo[GMAX_NODES], vhi[GMAX_NODES], pen = 0, lo[2] = {1e18, 1e18}, hi[2] = {-1e18, -1e18};
	for (int i = 0; i < N; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		NodeZ (n, &vlo[i], &vhi[i]);
		lo[0] = Mind (lo[0], n->x - n->reff), hi[0] = Maxd (hi[0], n->x + n->reff);
		lo[1] = Mind (lo[1], n->y - n->reff), hi[1] = Maxd (hi[1], n->y + n->reff);
	}
	for (int i = 0; i < N; ++i)
		for (int j = i + 1; j < N; ++j)
		{
			if (vlo[i] > vhi[j] + 240 || vlo[j] > vhi[i] + 240)
				continue;
			const double d = Hyp2 (m->nodes[i].x - m->nodes[j].x, m->nodes[i].y - m->nodes[j].y), md = Fused (m, i, j) ? FUSE_K * (m->nodes[i].reff + m->nodes[j].reff) : m->nodes[i].reff + m->nodes[j].reff + 180;
			pen += d < md ? 1000 + (md - d) : 0;
		}
	for (int k = 0; k < m->nedges; ++k)
	{
		const gedge_t *e = &m->edges[k];
		const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
		const double   za = a->z0 + EdgeLevel (m, a, e), zb = b->z0 + EdgeLevel (m, b, e), D = Hyp2 (b->x - a->x, b->y - a->y) - a->reff - b->reff;
		if (e->kind != E_DROP && fabs (zb - za) > 130 && D < 450 + 0.5 * fabs (zb - za))
			pen += (e->kind == E_MAIN ? 400 : 100) + (450 + 0.5 * fabs (zb - za) - D);
		for (int i = 0; i < N; ++i)
		{
			const gnode_t *n = &m->nodes[i];
			if (i == e->a || i == e->b || e->fused || vlo[i] > Maxd (za, zb) + 380 || vhi[i] < Mind (za, zb) - 200)
				continue;
			const double d = SegDist2D (n->x, n->y, a->x, a->y, b->x, b->y), md = n->reff * (n->macro_kind ? 1.1 : 1.0) + 200;
			pen += d < md ? (e->kind == E_MAIN ? 1500 : 300) + (md - d) : 0;
		}
	}
	return pen + 0.3 * Maxd (hi[0] - lo[0], hi[1] - lo[1]) + 0.0 * P->half[0];
}

static void Layout (gmission_t *m, grng_t *R, const gparams_t *P)
{
	if (!P->tall_vertical)
	{
		LayoutOnce (m, R, P, 0);
		return;
	}
	// Best of several arrangements: a tight 3D layout is much more likely to hold together if the starting shuffle is chosen well.
	const gmission_t base = *m;
	const grng_t	 R0 = *R;
	LayoutOnce (m, R, P, 0);
	const grng_t Rend = *R;
	double		 best = LayoutPenalty (m, P);
	gmission_t	 keep = *m;
	if (P->layout_rank > 0) // fallback: every trial is scored, and the rank-th best (ties by trial order) is kept
	{
		gmission_t *trials = (gmission_t *)malloc (32 * sizeof (gmission_t));
		double		pens[32];
		trials[0] = *m, pens[0] = best;
		for (int trial = 1; trial < 32; ++trial)
		{
			trials[trial] = base;
			grng_t RR = R0;
			LayoutOnce (&trials[trial], &RR, P, trial);
			pens[trial] = LayoutPenalty (&trials[trial], P);
		}
		bool taken[32] = {false};
		int	 pick = 0;
		for (int r = 0; r <= P->layout_rank && r < 32; ++r)
		{
			pick = -1;
			for (int i = 0; i < 32; ++i)
				if (!taken[i] && (pick < 0 || pens[i] < pens[pick]))
					pick = i;
			taken[pick] = true;
		}
		*m = trials[pick];
		free (trials);
		*R = Rend;
		return;
	}
	for (int trial = 1; trial < 32 && best > 0; ++trial)
	{
		gmission_t t = base;
		grng_t	   RR = R0;
		LayoutOnce (&t, &RR, P, trial);
		const double pen = LayoutPenalty (&t, P);
		if (pen < best)
			best = pen, keep = t;
	}
	*m = keep;
	*R = Rend;
}

static void MakePortals (gmission_t *m)
{
	for (int i = 0; i < m->nnodes; ++i)
		m->nodes[i].nportals = 0;
	for (int ei = 0; ei < m->nedges; ++ei)
	{
		const gedge_t *e = &m->edges[ei];
		for (int side = 0; side < 2; ++side)
		{
			gnode_t		  *n = &m->nodes[side ? e->b : e->a];
			const gnode_t *o = &m->nodes[side ? e->a : e->b];
			if (n->nportals == GMAX_PORTALS)
				continue;
			gportal_t *p = &n->portals[n->nportals++];
			memset (p, 0, sizeof (*p));
			p->edge = ei, p->other = o->id, p->kind = e->kind;
			p->phi = GAtan2 (o->y - n->y, o->x - n->x);
			p->arrival = e->kind == E_DROP && side == 1;
			p->lvl = EdgeLevel (m, n, e);
		}
	}
	// spread portals apart angularly (only against portals on the same level)
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		double	 levels[GMAX_PORTALS];
		int		 nl = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			const double L = n->portals[k].lvl + (n->portals[k].arrival ? 112 : 0);
			bool		 seen = false;
			for (int j = 0; j < nl; ++j)
				seen |= levels[j] == L;
			if (!seen)
				levels[nl++] = L;
		}
		for (int li = 0; li < nl; ++li)
		{
			gportal_t *ps[GMAX_PORTALS];
			int		   np = 0;
			for (int k = 0; k < n->nportals; ++k)
				if (fabs (n->portals[k].lvl + (n->portals[k].arrival ? 112 : 0) - levels[li]) < 100)
					ps[np++] = &n->portals[k];
			if (np < 2)
				continue;
			for (int it = 0; it < 40; ++it)
			{
				for (int a = 1; a < np; ++a) // stable insertion sort by angle
					for (int b = a; b > 0 && ps[b - 1]->phi > ps[b]->phi; --b)
					{
						gportal_t *t = ps[b];
						ps[b] = ps[b - 1], ps[b - 1] = t;
					}
				for (int k = 0; k < np; ++k)
				{
					gportal_t *a = ps[k], *b = ps[(k + 1) % np];
					double	   d = b->phi - a->phi;
					if (k == np - 1)
						d += G_TAU;
					const double need = 220 / RadiusAt (n, a->phi);
					if (d < need)
					{
						const double push = (need - d) * 0.5;
						a->phi -= push, b->phi += push;
					}
				}
			}
		}
	}
	// Macro rooms stagger their portals between floor levels. Terraces read the final position; a shaft sends its
	// highest neighbour to the upper landing and the rest to the foot. Wells, chasms and cathedrals keep level 0.
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		if (n->macro_kind == MK_TERRACE)
			for (int k = 0; k < n->nportals; ++k)
			{
				gportal_t	*p = &n->portals[k];
				// the chambers' own floors: the low one ends at -0.08 rx, the high one starts at 0.30 rx
				const double u = RadiusAt (n, p->phi) * GCos (p->phi - n->theta), rx = n->R * n->ax;
				p->lvl = u < -0.05 * rx ? -120 : u > 0.33 * rx ? 120 : 0;
			}
		else if (n->macro_kind == MK_SHAFT)
		{
			int	   best = -1, count = 0;
			double top = -1e18;
			for (int k = 0; k < n->nportals; ++k)
			{
				const gportal_t *p = &n->portals[k];
				if (p->arrival)
					continue;
				++count;
				const double z = m->nodes[p->other].z0;
				if (z > top)
					top = z, best = k;
			}
			for (int k = 0; k < n->nportals; ++k)
				n->portals[k].lvl = count >= 2 && k == best ? 176 : -80;
		}
	}
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		for (int k = 0; k < n->nportals; ++k)
		{
			gportal_t	*p = &n->portals[k];
			const double r = RadiusAt (n, p->phi), zf = n->z0 + p->lvl + (p->arrival ? 112 : 0);
			const double shrink = p->arrival && p->lvl == 0 && n->role != R_HUB && !n->macro_kind ? sqrt (Maxd (0.2, 1 - Sq ((112 + 0.1 * n->H) / (1.1 * n->H)))) : 1;
			const double rr = r * shrink - 20;
			p->pos[0] = n->x + GCos (p->phi) * rr, p->pos[1] = n->y + GSin (p->phi) * rr, p->pos[2] = zf;
			p->dir[0] = -GCos (p->phi), p->dir[1] = -GSin (p->phi);
			p->inner[0] = p->pos[0] + p->dir[0] * 72, p->inner[1] = p->pos[1] + p->dir[1] * 72, p->inner[2] = n->z0 + p->lvl;
		}
		int first = -1;
		for (int r = 0; r < m->nroute && first < 0; ++r)
			if (m->route[r] == i)
				first = r;
		int main_in = -1, any_in = -1;
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (main_in < 0 && p->kind == E_MAIN && !p->arrival && first > 0 && p->other == m->route[first - 1])
				main_in = k;
			if (any_in < 0 && !p->arrival)
				any_in = k;
		}
		n->view_portal = main_in >= 0 ? main_in : any_in >= 0 ? any_in : 0;
	}
}

static void PortalStand (const gnode_t *n, const gportal_t *p, double *out)
{
	if (p->arrival)
		out[0] = p->pos[0] + p->dir[0] * 80, out[1] = p->pos[1] + p->dir[1] * 80;
	else
		out[0] = p->inner[0], out[1] = p->inner[1];
	out[2] = n->z0 + p->lvl;
}

/* ---------------- rooms ---------------- */

typedef struct
{
	bool   has;
	double side, u0, top;
} gdeck_t;
typedef struct
{
	bool   has;
	double x, y, rp, top;
} gplateau_t;
typedef struct
{
	bool   has, ramp_hi;
	double side, top, v_in, v_out, lu0, lu1, hw, ramp_base[3], ramp_top[3];
} gledge_t;

// A kit mount point in the layout frame; EmitSockets turns them into world sockets once the cave is stamped.
typedef struct
{
	double x, y, z, yaw; // yaw in radians
	int	   kind, room;
} gsock_t;

typedef struct
{
	gsegs_t	   spines;
	gpts_t	   spots; // places formations keep clear of (cover, overlooks, pillars)
	double	   core[3], anchor[3];
	bool	   has_lm;
	double	   lm[3];
	gdeck_t	   deck;
	gplateau_t plateau;
	gledge_t   ledge;
	bool	   has_balcony, has_mound;
	double	   balc_rin, balc_a0, balc_span, balc_z, mound[4]; // mound: x, y, r, top
	int		   gallery_side;								   // rift: the long wall the gallery runs behind
	gsock_t	   socks[8];									   // kit mount points this room asks for (macro caves only), layout frame
	int		   nsocks;
	double	   plates[40][3];								   // x, y, radius: terraces and decks that kit pieces and decor must keep off (macro caves)
	int		   nplates;
} groom_t;

typedef struct
{
	const gmission_t *m;
	const gnode_t	 *n;
	const gparams_t	 *P;
	grng_t			 *R;
	gprims_t		 *prims;
	groom_t			 *b;
	double			  rx, ry, H, z0;
	double			  keep[4][4]; // sightlines kept clear of decor
	int				  nkeep;
	bool			  has_lm_spot;
	double			  lm_spot[2];
} groomctx_t;

static bool SpineClear (const gsegs_t *spines, double x, double y, double z, double r)
{
	for (int i = 0; i < spines->n; ++i)
	{
		const double *a = spines->s[i], *b = spines->s[i] + 3;
		if (Maxd (a[2], b[2]) < z - 100 || Mind (a[2], b[2]) > z + 100)
			continue;
		if (SegDist2D (x, y, a[0], a[1], b[0], b[1]) < r + SPINE_HW + 12)
			return false;
	}
	return true;
}
static void AddSock (groomctx_t *c, int kind, double x, double y, double z, double yaw)
{
	groom_t *b = c->b;
	if (b->nsocks >= 8)
		return;
	b->socks[b->nsocks++] = (gsock_t){x, y, z, yaw, kind, c->n->id};
}
static bool InsideRoom (const groomctx_t *c, double x, double y, double f)
{
	double u, v;
	ToLocal (c->n, x, y, &u, &v);
	return Sq (u / c->rx) + Sq (v / c->ry) < f * f;
}
static bool PortalClear (const gnode_t *n, double x, double y, double r)
{
	for (int k = 0; k < n->nportals; ++k)
		if (Hyp2 (x - n->portals[k].inner[0], y - n->portals[k].inner[1]) <= r + 70)
			return false;
	return true;
}
static bool LinesClear (const groomctx_t *c, double x, double y, double r)
{
	for (int i = 0; i < c->nkeep; ++i)
		if (SegDist2D (x, y, c->keep[i][0], c->keep[i][1], c->keep[i][2], c->keep[i][3]) <= r + 30)
			return false;
	return !c->has_lm_spot || Hyp2 (x - c->lm_spot[0], y - c->lm_spot[1]) > r + 110;
}
static bool PlateauClear (const groomctx_t *c, double x, double y, double r)
{
	const gplateau_t *p = &c->b->plateau;
	return !p->has || Hyp2 (x - p->x, y - p->y) > p->rp + r + 24;
}
static bool LedgeBandClear (const groomctx_t *c, double x, double y, double r)
{
	const gledge_t *L = &c->b->ledge;
	if (!L->has)
		return true;
	double u, v;
	ToLocal (c->n, x, y, &u, &v);
	const double Lr = 112 / TAN27;
	return !(v * L->side > L->v_in * L->side - r - 40 && u > L->lu0 - Lr - r && u < L->lu1 + Lr + r);
}
static bool LedgeRampClear (const groomctx_t *c, double x, double y, double r)
{
	const gledge_t *L = &c->b->ledge;
	return !L->has || SegDist2D (x, y, L->ramp_base[0], L->ramp_base[1], L->ramp_top[0], L->ramp_top[1]) > L->hw + r + 60;
}
static bool FreeAt (const groomctx_t *c, double x, double y, double r, double z)
{
	return InsideRoom (c, x, y, 0.86) && SpineClear (&c->b->spines, x, y, z, r) && PortalClear (c->n, x, y, r) && LinesClear (c, x, y, r) &&
		   PlateauClear (c, x, y, r) && LedgeRampClear (c, x, y, r) && LedgeBandClear (c, x, y, r);
}
static bool PickFree (groomctx_t *c, double r, int tries, double f, double z, double *out)
{
	for (int i = 0; i < tries; ++i)
	{
		const double a = Rf (c->R) * G_TAU, d = sqrt (Rf (c->R)) * f;
		ToWorld (c->n, GCos (a) * c->rx * d, GSin (a) * c->ry * d, out);
		if (FreeAt (c, out[0], out[1], r, z))
			return true;
	}
	return false;
}
static void Spot (groom_t *b, double x, double y, double z)
{
	PtsPush (&b->spots, x, y, z);
}

static void PortalSpines (groomctx_t *c, const double *target)
{
	const gnode_t *n = c->n;
	for (int k = 0; k < n->nportals; ++k)
	{
		const gportal_t *p = &n->portals[k];
		if (p->arrival)
		{
			const double land[3] = {p->pos[0] + p->dir[0] * 80, p->pos[1] + p->dir[1] * 80, c->z0};
			SegPush (&c->b->spines, land, target);
		}
		else
		{
			const double pts[3][3] = {{p->pos[0], p->pos[1], c->z0}, {p->inner[0], p->inner[1], c->z0}, {target[0], target[1], target[2]}};
			SegChain (&c->b->spines, pts, 3);
		}
	}
}

static gprim_t RampMake (const groomctx_t *c, double x0, double y0, double ux, double uy, double h, double w, double over)
{
	return WedgeMake (x0, y0, c->z0, ux, uy, h / TAN27, h, w, over);
}
static bool RampClear (const groomctx_t *c, const gprim_t *q)
{
	const double a[2] = {q->ox, q->oy}, b[2] = {q->ox + q->ux * (q->L + q->over), q->oy + q->uy * (q->L + q->over)};
	for (int i = 0; i < c->b->spines.n; ++i)
	{
		const double *s0 = c->b->spines.s[i], *s1 = c->b->spines.s[i] + 3;
		if (Mind (s0[2], s1[2]) > c->z0 + 20)
			continue;
		if (SegSegDist2D (a, b, s0, s1) < q->w + SPINE_HW - 4)
			return false;
	}
	return true;
}

static bool PickLandmark (groomctx_t *c, bool with_spines, double *out)
{
	const gnode_t	*n = c->n;
	const gportal_t *vp = &n->portals[n->view_portal];
	const double	 away = n->nportals ? GAtan2 (n->y - vp->pos[1], n->x - vp->pos[0]) : Rf (c->R) * G_TAU;
	for (int i = 0; i < 50; ++i)
	{
		const double a = away + Rr (c->R, -0.9, 0.9), d = Rr (c->R, 0.3, 0.68);
		const double x = n->x + GCos (a) * RadiusAt (n, a) * d, y = n->y + GSin (a) * RadiusAt (n, a) * d;
		if (!InsideRoom (c, x, y, 0.8) || !PortalClear (n, x, y, 50))
			continue;
		if (!with_spines)
		{
			bool blocked = false;
			for (int k = 0; k < n->nportals && !blocked; ++k)
				blocked = SegDist2D (x, y, n->portals[k].inner[0], n->portals[k].inner[1], n->x, n->y) < 110;
			if (blocked)
				continue;
		}
		if (with_spines && (!SpineClear (&c->b->spines, x, y, c->z0, 60) || !PlateauClear (c, x, y, 50)))
			continue;
		out[0] = x, out[1] = y;
		return true;
	}
	return false;
}

static void Clear (gprim_t *q, int mat, double k, bool decor)
{
	q->mat = (uint8_t)mat, q->k = k, q->decor = decor;
}

// Frozen waterfall from the roof onto a mound.
static void IcefallAt (gprims_t *prims, grng_t *R, double x, double y, double ztop, double zbase, double spread, double ceil)
{
	double a[3] = {x, y, ceil + 50}, b[3] = {x, y, ztop + 4};
	Clear (Cone (prims, 1, a, b, 42, 70), M_CLEARICE, 30, true);
	b[2] = ceil - 50;
	Clear (Cone (prims, 1, a, b, 90, 44), M_CLEARICE, 30, true);
	const int	 nl = Ri (R, 4, 6);
	const double ph = Rf (R) * G_TAU;
	for (int i = 0; i < nl; ++i)
	{
		const double an = ph + (double)i / nl * G_TAU + Rr (R, -0.35, 0.35), L = spread * Rr (R, 0.7, 1.05);
		const double p0[3] = {x + GCos (an) * 24, y + GSin (an) * 24, ztop + 24}, p1[3] = {x + GCos (an) * L, y + GSin (an) * L, zbase + 4};
		const double r1 = Rr (R, 40, 54), r2 = Rr (R, 16, 24);
		Clear (Cone (prims, 1, p0, p1, r1, r2), M_CLEARICE, 22, true);
	}
	for (int i = 0; i < 4; ++i)
	{
		const double an = Rf (R) * G_TAU;
		const double p0[3] = {x + GCos (an) * 46, y + GSin (an) * 46, ceil - 10};
		const double p1[3] = {x + GCos (an) * 58, y + GSin (an) * 58, ztop + (ceil - ztop) * Rr (R, 0.2, 0.6)};
		Clear (Cone (prims, 1, p0, p1, 12, 18), M_CLEARICE, 12, true);
	}
}

static void BuildLandmark (const gnode_t *n, int type, grng_t *R, const double *p, gprims_t *prims, double z0, double ztop, double *pos)
{
	const double H = ztop - z0;
	pos[0] = p[0], pos[1] = p[1], pos[2] = z0 + 100;
	switch (type)
	{
	case LM_ICEFALL:
	{
		const double mr = Rr (R, 90, 120), mh = Rr (R, 50, 70), ry = mr * Rr (R, 0.8, 1);
		Clear (Ell (prims, 1, p[0], p[1], z0 + mh - 110, mr, ry, 110, Rf (R) * 6), M_GRAVEL, 40, true);
		IcefallAt (prims, R, p[0], p[1], z0 + mh, z0, mr, ztop);
		break;
	}
	case LM_CHANDELIER: // a hanging cluster of icicles with stubby ice stalagmites beneath
	{
		const double top = ztop + 30;
		const double a[3] = {p[0], p[1], top + 30}, b[3] = {p[0], p[1], z0 + 150};
		Clear (Cone (prims, 1, a, b, 70, 10), M_CLEARICE, 24, true);
		const int k = Ri (R, 9, 14);
		for (int i = 0; i < k; ++i)
		{
			const double an = Rf (R) * G_TAU, d = Rr (R, 20, 95), x = p[0] + GCos (an) * d, y = p[1] + GSin (an) * d;
			const double tip = Maxd (z0 + 118, top - Rr (R, 60, 200) * (1 - d / 140));
			const double c0[3] = {x, y, top + 20}, c1[3] = {x, y, tip};
			Clear (Cone (prims, 1, c0, c1, Rr (R, 12, 22), 2), M_CLEARICE, 6, true);
			if (Rf (R) < 0.45)
			{
				const double s0[3] = {x, y, z0 - 8}, s1[3] = {x, y, z0 + Rr (R, 26, 60)};
				Clear (Cone (prims, 1, s0, s1, Rr (R, 12, 18), 3), M_CLEARICE, 6, true);
			}
		}
		break;
	}
	case LM_COLUMN: // floor-to-roof ice column, fluted, flared at both ends
	{
		const double a[3] = {p[0], p[1], z0 - 20}, b[3] = {p[0], p[1], z0 + H * 0.5}, c[3] = {p[0], p[1], ztop + 60};
		Clear (Cone (prims, 1, a, b, 92, 46), M_CLEARICE, 30, true);
		Clear (Cone (prims, 1, c, b, 110, 46), M_CLEARICE, 30, true);
		for (int i = 0; i < 6; ++i)
		{
			const double an = i / 6.0 * G_TAU + Rf (R);
			const double f0[3] = {p[0] + GCos (an) * 52, p[1] + GSin (an) * 52, ztop + 20},
						 f1[3] = {p[0] + GCos (an) * 60, p[1] + GSin (an) * 60, z0 + Rr (R, 10, 60)};
			Clear (Cone (prims, 1, f0, f1, 16, 20), M_CLEARICE, 14, true);
		}
		break;
	}
	case LM_POOL: // a scooped basin frozen flat, with a ring of ice stalagmites
	{
		const double rx2 = Rr (R, 110, 150), ry2 = Rr (R, 80, 110), yaw = Rf (R) * 6;
		Clear (Ell (prims, 0, p[0], p[1], z0 + 2, rx2 + 24, ry2 + 24, 30, yaw), M_GRAVEL, 24, false);
		gprim_t *q = Box (prims, 2, p[0], p[1], z0 - 27, rx2, ry2, 19, yaw, 0, 0);
		q->mat = M_POOL, q->r = 16, q->decor = true;
		for (int i = 0; i < 5; ++i)
		{
			const double an = Rf (R) * G_TAU, x = p[0] + GCos (an) * (rx2 + 20), y = p[1] + GSin (an) * (ry2 + 20);
			const double s0[3] = {x, y, z0 - 8}, s1[3] = {x, y, z0 + Rr (R, 30, 70)};
			Clear (Cone (prims, 1, s0, s1, Rr (R, 12, 20), 3), M_CLEARICE, 6, true);
		}
		break;
	}
	case LM_SERAC: // a toppled serac: a huge tilted ice block with icicles along its overhang
	{
		const double yaw = Rf (R) * 6;
		gprim_t		*q = Box (prims, 1, p[0], p[1], z0 + 80, 130, 56, 36, yaw, 0.5, Rr (R, -0.15, 0.15));
		q->mat = M_BLOCK, q->k = 8, q->r = 6, q->decor = true;
		for (int i = 0; i < 5; ++i)
		{
			const double t = Rr (R, -100, 100), x = p[0] + GCos (yaw) * t, y = p[1] + GSin (yaw) * t;
			const double s0[3] = {x, y, z0 + 150 - t * 0.3}, s1[3] = {x, y, z0 + 100 - t * 0.3};
			Clear (Cone (prims, 1, s0, s1, 10, 2), M_CLEARICE, 0, true);
		}
		break;
	}
	}
	(void)n;
}

static void SetNoisy (gprim_t *q, double floor, double amp, double famp, double k)
{
	q->has_floor = true, q->floor = floor;
	Noisy (q, amp, famp, k, 1, 1);
}

static void BuildAtrium (groomctx_t *c);
static bool MSurface (const groomctx_t *c, double u, double v, double *zf, double *zr);

// Each archetype builds its room from primitives in world (layout-frame) coordinates.
// Small families of chipped fins share a base. Use fixed local offsets so
// dressing never consumes the generator's route or landmark random stream.
static void LabFinsMat (gprims_t *l, double x, double y, double z, double yaw, double height, int mat)
{
	const double u = GCos (yaw), v = GSin (yaw);
	for (int i = -1; i <= 1; ++i)
	{
		const double h = height * (i == 0 ? 1 : i < 0 ? .48 : .69);
		const double a[3] = {x - i*34*v, y + i*34*u, z-28};
		const double b[3] = {a[0] + 18*u - i*24*v, a[1] + 18*v + i*24*u, z+h};
		Clear (Cone (l, 1, a, b, i ? 33 : 49, 6), mat, 5, true);
	}
}
static void LabFins (gprims_t *l, double x, double y, double z, double yaw, double height)
{
	LabFinsMat (l, x, y, z, yaw, height, M_CLEARICE);
}

// Lab-only arrival studies. Keep the player and pickups at the original anchor.
// Align the composition to the outbound tunnel, independent of the seed rotation.
static void LabArrival (groomctx_t *c)
{
	const gnode_t *n = c->n;
	const gportal_t *p = &n->portals[n->view_portal];
	const double theta = GAtan2 (p->pos[1] - n->y, p->pos[0] - n->x);
	const double u = GCos (theta), v = GSin (theta), z = c->z0, r = n->R;
	gprims_t *l = c->prims;
	if (c->P->arrival == 1)
	{
		// Cistern. A collared pier splits the approach. A high annular shelf
		// against the far wall provides a second, grapple-accessible route.
		const double x = n->x + u * r * .42, y = n->y + v * r * .42;
		const double a[3] = {x, y, z - 52}, b[3] = {x, y, z + c->H + 80};
		Clear (Cone (l, 2, a, b, .16*r, .09*r), M_CLEARICE, 8, false);
		if (c->P->macro_mode == 0) // macro caves wear the riveted .bsp collar instead of these crude cylinders
			for (int i = 0; i < 3; ++i)
				Clear (Cyl (l, 2, x, y, z + 32 + 152*i, r * (.20 - .012*i), 21), M_ARCHITECTURE, 4, false);
		else
		{
			AddSock (c, TERRAIN_KIT_PIER_COLLAR, x, y, z + 150, theta);
			// a headframe off to one side, clear of the spawn, the pier and the shelf (which spans theta + .32 .. 2.45 and its stair beyond)
			for (int i = 0; i < 6; ++i)
			{
				const double ang = theta - 0.9 - 0.35 * i, d = r * (0.38 + 0.1 * (i & 1)), hx = n->x + GCos (ang) * d, hy = n->y + GSin (ang) * d;
				if (Hyp2 (hx - x, hy - y) > 0.3 * r && Hyp2 (hx - n->x, hy - n->y) > 0.2 * r && InsideRoom (c, hx, hy, 0.8) && SpineClear (&c->b->spines, hx, hy, z, 150) &&
					PortalClear (n, hx, hy, 150))
				{
					AddSock (c, TERRAIN_KIT_HEADFRAME, hx, hy, z, ang);
					break;
				}
			}
		}
		Clear (Arc (l, 2, n->x, n->y, r*.61, r*.94, theta + .32, 2.45, z+182, z+182, z+130, z+130), M_ARCHITECTURE, 6, false);
		// Continue the shelf down to floor level. Low curb lights mark
		// only its inner edge so the outer lane stays clear.
		Clear (Arc (l, 2, n->x, n->y, r*.61, r*.90, theta+2.75, 1.1, z+182, z-12, z+130, z-64), M_ARCHITECTURE, 4, false);
		for (int i = 0; i < 6; ++i)
		{
			const double angle = theta + 2.75 + .20*i;
			Clear (Box (l, 2, n->x + .63*r*GCos (angle), n->y + .63*r*GSin (angle),
						z+192-35*i, 24, 29, 34, angle, 0, 0), M_ARCHITECTURE, 3, false);
		}
		for (int side = -1; side <= 1; side += 2)
		{
			const double bx = x - .095*r*u - side*.14*r*v, by = y - .095*r*v + side*.14*r*u;
			Clear (Box (l, 2, bx, by, z+81, 42, 36, 110, theta, 0, 0), M_ARCHITECTURE, 4, false);
			Clear (Box (l, 2, bx, by, z+24, 65, 58, 46, theta, 0, 0), M_ARCHITECTURE, 4, false);
			LabFins (l, bx - 92*u, by - 92*v, z, theta, side < 0 ? 82 : 116);
		}
	}
	else
	{
		// Split. The low road passes under a diagonal bridge. Ramps ascend
		// in opposite directions, leaving the centre clear to circle through.
		const double yaw = theta + 1.14, dx = GCos (yaw), dy = GSin (yaw);
		if (c->P->macro_mode > 0)
			AddSock (c, TERRAIN_KIT_BRIDGE_SPAN, n->x, n->y, z + 204, yaw);
		Clear (Box (l, 2, n->x, n->y, z+180, .86*r, 96, 24, yaw, 0, 0), M_ARCHITECTURE, 4, false);
		for (int side = -1; side <= 1; side += 2)
		{
			const double x = n->x + side*.52*r*dx, y = n->y + side*.52*r*dy;
			const double run = 204 / TAN27;
			gprim_t ramp = RampMake (c, x - side*dy*(run+82), y + side*dx*(run+82), side*dy, -side*dx, 204, 84, 40);
			ramp.mat = M_ARCHITECTURE;
			PrimPush (l, &ramp);
			Clear (Cyl (l, 2, x, y, z+74, 68, 98), M_CLEARICE, 6, false);
			Clear (Box (l, 2, x, y, z+134, 108, 80, 28, yaw, 0, 0), M_ARCHITECTURE, 4, false);
			Clear (Box (l, 2, x, y, z+17, 90, 88, 40, yaw, 0, 0), M_ARCHITECTURE, 4, false);
			LabFins (l, x + side*136*dx, y + side*136*dy, z, yaw, 121);
		}
	}
}

static void BuildMacroRoom (groomctx_t *c);

static void BuildRoom (groomctx_t *c)
{
	if (c->n->macro_kind)
	{
		BuildMacroRoom (c);
		return;
	}
	const gnode_t	*n = c->n;
	const gparams_t *P = c->P;
	grng_t			*R = c->R;
	gprims_t		*prims = c->prims;
	groom_t			*b = c->b;
	const double	 rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0;
	const double	 wall_amp = 14 * P->rough, floor_amp = 16 * P->rough;
	const bool		 decor = P->decor;
	b->core[0] = n->x, b->core[1] = n->y, b->core[2] = z0;
	memcpy (b->anchor, b->core, sizeof (b->core));

	SetNoisy (Ell (prims, 0, n->x, n->y, z0 - 0.1 * H, rx, ry, 1.1 * H, n->theta), z0, wall_amp, floor_amp, 40);
	if (n->arche != A_RIFT && n->arche != A_RING && n->arche != A_POCKET && n->arche != A_ENTRANCE)
	{
		const int nl = Ri (R, 1, 2);
		for (int i = 0; i < nl; ++i)
		{
			const double a = Rf (R) * G_TAU;
			double		 w[2];
			ToWorld (n, GCos (a) * rx * 0.55, GSin (a) * ry * 0.55, w);
			const double lr = n->R * Rr (R, 0.42, 0.58), ly = lr * Rr (R, 0.7, 1), lz = H * Rr (R, 0.75, 1.0), th = Rf (R) * 6;
			SetNoisy (Ell (prims, 0, w[0], w[1], z0 - 0.1 * H, lr, ly, lz, th), z0, wall_amp, floor_amp, 60);
		}
	}

	// landmark spot: across the room from the main entrance, with its sightline kept clear of decor
	const gportal_t *vp = &n->portals[n->view_portal];
	const bool		 lm_room = n->arche != A_ENTRANCE && n->arche != A_EXTRACTION && n->arche != A_POCKET && decor;
	if (lm_room && (c->has_lm_spot = PickLandmark (c, false, c->lm_spot)))
	{
		const double k[4] = {vp->inner[0], vp->inner[1], c->lm_spot[0], c->lm_spot[1]};
		memcpy (c->keep[c->nkeep++], k, sizeof (k));
	}

	switch (n->arche)
	{
	case A_SPLIT:
	{
		double pu = -1, pv;
		ToLocal (n, vp->pos[0], vp->pos[1], &pu, &pv);
		const double side = (pu > 0 ? -1 : 1) * (Rf (R) < 0.15 ? -1 : 1);
		const double u0 = side * rx * Rr (R, -0.08, 0.12), ufar = side * (rx + 60);
		double		 w[2];
		ToWorld (n, (u0 + ufar) / 2, 0, w);
		b->deck.has = true, b->deck.side = side, b->deck.u0 = u0, b->deck.top = z0 + 112;
		gprim_t *deck = Box (prims, 2, w[0], w[1], z0 + 96, fabs (ufar - u0) / 2, ry + 60, 16, n->theta, 0, 0);
		deck->mat = M_FILL, deck->structural = true;
		const double L = 112 / TAN27;
		ToWorld (n, u0 - side * Mind (L + 70, rx * 0.9 + u0 * side), 0, b->core);
		b->core[2] = z0;
		memcpy (b->anchor, b->core, sizeof (b->core));
		PortalSpines (c, b->core);
		// two ramps rising toward the deck front
		const double ux = GCos (n->theta) * side, uy = GSin (n->theta) * side;
		struct
		{
			gprim_t q;
			double	v, top[3], on[3], chk[2];
		} cands[54], ups[2];
		int nc = 0, nup = 0;
		for (int i = 0; i < 18; ++i)
		{
			const double v = (-0.85 + 0.1 * i) * ry;
			double		 bxy[2], t2[2], o2[2];
			ToWorld (n, u0 - side * L, v, bxy);
			ToWorld (n, u0, v, t2);
			ToWorld (n, u0 + side * 90, v, o2);
			cands[nc].q = RampMake (c, bxy[0], bxy[1], ux, uy, 112, 36, 40);
			cands[nc].v = v;
			cands[nc].top[0] = t2[0], cands[nc].top[1] = t2[1], cands[nc].top[2] = z0 + 112;
			cands[nc].on[0] = o2[0], cands[nc].on[1] = o2[1], cands[nc].on[2] = z0 + 112;
			cands[nc].chk[0] = bxy[0], cands[nc].chk[1] = bxy[1];
			nc++;
			for (int dir = 1; dir >= -1; dir -= 2)
			{
				double cxy[2];
				ToWorld (n, u0 - side * 36, v, cxy);
				const double vx = -GSin (n->theta) * dir, vy = GCos (n->theta) * dir, vt = v + dir * L;
				ToWorld (n, u0 - side * 36, vt, t2);
				ToWorld (n, u0 + side * 90, vt, o2);
				cands[nc].q = RampMake (c, cxy[0], cxy[1], vx, vy, 112, 36, 10);
				cands[nc].v = v + dir * L / 2;
				cands[nc].top[0] = t2[0], cands[nc].top[1] = t2[1], cands[nc].top[2] = z0 + 112;
				cands[nc].on[0] = o2[0], cands[nc].on[1] = o2[1], cands[nc].on[2] = z0 + 112;
				cands[nc].chk[0] = t2[0], cands[nc].chk[1] = t2[1];
				nc++;
			}
		}
		for (int i = nc - 1; i > 0; --i)
		{
			const int j = Ri (R, 0, i);
			if (j != i)
			{
				ups[0] = cands[i];
				cands[i] = cands[j];
				cands[j] = ups[0];
			}
		}
		for (int i = 0; i < nc && nup < 2; ++i)
		{
			if (!InsideRoom (c, cands[i].q.ox, cands[i].q.oy, 0.93) || !InsideRoom (c, cands[i].chk[0], cands[i].chk[1], 0.93))
				continue;
			if (nup && fabs (ups[0].v - cands[i].v) < 120)
				continue;
			if (!RampClear (c, &cands[i].q) || !LinesClear (c, cands[i].q.ox, cands[i].q.oy, 20))
				continue;
			cands[i].q.structural = true;
			ups[nup++] = cands[i];
		}
		for (int i = 0; i < nup; ++i)
		{
			PrimPush (prims, &ups[i].q);
			const double pts[3][3] = {
				{ups[i].q.ox, ups[i].q.oy, z0}, {ups[i].top[0], ups[i].top[1], ups[i].top[2]}, {ups[i].on[0], ups[i].on[1], ups[i].on[2]}};
			SegChain (&b->spines, pts, 3);
		}
		if (decor) // parapet blocks on the deck edge
			for (int i = 0; i < 3; ++i)
			{
				const double v = Rr (R, -0.7, 0.7) * ry;
				bool		 near_ramp = false;
				for (int k = 0; k < nup; ++k)
					near_ramp |= fabs (ups[k].v - v) < 90;
				if (near_ramp)
					continue;
				ToWorld (n, u0 + side * 14, v, w);
				gprim_t *q = Box (prims, 2, w[0], w[1], z0 + 128, 12, Rr (R, 26, 40), 16, n->theta, 0, 0);
				q->mat = M_FILL, q->decor = true;
			}
		if (decor) // ice pillars under the deck front
			for (int i = 0; i < 3; ++i)
			{
				const double v = Rr (R, -0.6, 0.6) * ry;
				ToWorld (n, u0 + side * 40, v, w);
				if (SpineClear (&b->spines, w[0], w[1], z0, 30) && PortalClear (n, w[0], w[1], 30) && LinesClear (c, w[0], w[1], 30))
				{
					const double a[3] = {w[0], w[1], z0 - 10}, e[3] = {w[0], w[1], z0 + 100};
					Clear (Cone (prims, 1, a, e, 30, 24), M_CLEARICE, 12, true);
				}
			}
		ToWorld (n, u0 + side * 60, 0, w);
		Spot (b, w[0], w[1], z0 + 112);
		break;
	}
	case A_STRONGHOLD:
	{
		PortalSpines (c, b->core);
		// plateau in the widest angular gap between portals
		double angs[GMAX_PORTALS];
		int	   na = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			int j = na++;
			for (; j > 0 && angs[j - 1] > n->portals[k].phi; --j)
				angs[j] = angs[j - 1];
			angs[j] = n->portals[k].phi;
		}
		double best = Rf (R) * G_TAU, gap = 0;
		for (int i = 0; i < na; ++i)
		{
			const double a = angs[i], e = i + 1 < na ? angs[i + 1] : angs[0] + G_TAU;
			if (e - a > gap)
				gap = e - a, best = (a + e) / 2;
		}
		best += Rr (R, -0.25, 0.25);
		static const double heights[4] = {80, 96, 96, 112};
		const double		hp = heights[(int)floor (Rf (R) * 4)];
		double				rp = n->R * Rr (R, 0.27, 0.33), dist = RadiusAt (n, best) * Rr (R, 0.4, 0.5), px = 0, py = 0;
		bool				ok = false;
		for (int i = 0; i < 14 && !ok; ++i)
		{
			px = n->x + GCos (best) * dist, py = n->y + GSin (best) * dist;
			ok = SpineClear (&b->spines, px, py, z0, rp + 10);
			if (!ok)
				rp *= 0.93, dist *= 1.03;
		}
		b->plateau.has = true, b->plateau.x = px, b->plateau.y = py, b->plateau.rp = rp, b->plateau.top = z0 + hp;
		gprim_t *cyl = Cyl (prims, 2, px, py, z0 + hp / 2 - 20, rp, hp / 2 + 20);
		cyl->r = 10, cyl->structural = true;
		// ramps tangent to the plateau edge, rising toward it
		int			 nr = 0, nused = 0;
		double		 used[24];
		const int	 want = Rf (R) < 0.5 ? 1 : 2;
		const double L = hp / TAN27, a0 = Rf (R) * G_TAU;
		for (int i = 0; i < 24 && nr < want; ++i)
		{
			const double a = a0 + i * G_TAU / 24;
			for (int tdir = 1; tdir >= -1; tdir -= 2)
			{
				bool close = false;
				for (int k = 0; k < nused; ++k)
					close |= fabs (GAtan2 (GSin (used[k] - a), GCos (used[k] - a))) < 1.2;
				if (close)
					break;
				const double ex = px + GCos (a) * (rp - 10), ey = py + GSin (a) * (rp - 10);
				const double tx = -GSin (a) * tdir, ty = GCos (a) * tdir;
				const double bx = ex - tx * L + GCos (a) * 26, by = ey - ty * L + GSin (a) * 26;
				gprim_t		 q = RampMake (c, bx, by, tx, ty, hp, 32, 30);
				if (!InsideRoom (c, bx, by, 0.9) || !InsideRoom (c, ex + GCos (a) * 40, ey + GSin (a) * 40, 0.92) || !RampClear (c, &q))
					continue;
				used[nused++] = a;
				q.structural = true;
				PrimPush (prims, &q);
				nr++;
				const double pts[3][3] = {{bx, by, z0}, {ex, ey, z0 + hp}, {px, py, z0 + hp}};
				SegChain (&b->spines, pts, 3);
				break;
			}
		}
		if (decor) // low cover on top, toward the room centre
			for (int i = 0; i < 3; ++i)
			{
				const double a = GAtan2 (n->y - py, n->x - px) + Rr (R, -1.1, 1.1), d = rp - 34;
				const double x = px + GCos (a) * d, y = py + GSin (a) * d;
				if (SpineClear (&b->spines, x, y, z0 + hp, 30))
				{
					gprim_t *q = Box (prims, 2, x, y, z0 + hp + 18, 30, 14, 20, a + G_PI / 2, 0, 0);
					q->mat = M_FILL, q->decor = true;
				}
			}
		Spot (b, px, py, z0 + hp);
		break;
	}
	case A_RING:
	{
		const double rc = n->R * Rr (R, 0.38, 0.46), rm = (rc + Mind (rx, ry)) / 2;
		gprim_t		*core = Cyl (prims, 1, n->x, n->y, z0 + H / 2, rc, H / 2 + 80);
		core->mat = M_CLEARICE, core->r = 30, core->k = 50, core->structural = true;
		double ring[15][3];
		for (int i = 0; i <= 14; ++i)
		{
			const double a = i / 14.0 * G_TAU, r = rm * RadiusAt (n, a) / n->R;
			ring[i][0] = n->x + GCos (a) * r, ring[i][1] = n->y + GSin (a) * r, ring[i][2] = z0;
		}
		SegChain (&b->spines, ring, 15);
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			const double	 a = GAtan2 (p->pos[1] - n->y, p->pos[0] - n->x), r = rm * RadiusAt (n, a) / n->R;
			const double	 tgt[3] = {n->x + GCos (a) * r, n->y + GSin (a) * r, z0};
			if (k == n->view_portal)
				memcpy (b->anchor, tgt, sizeof (tgt));
			if (p->arrival)
			{
				const double land[3] = {p->pos[0] + p->dir[0] * 80, p->pos[1] + p->dir[1] * 80, z0};
				SegPush (&b->spines, land, tgt);
			}
			else
			{
				const double pts[3][3] = {{p->pos[0], p->pos[1], z0}, {p->inner[0], p->inner[1], z0}, {tgt[0], tgt[1], tgt[2]}};
				SegChain (&b->spines, pts, 3);
			}
		}
		if (Rf (R) < 0.5) // a cut through the core
		{
			const double a = Rf (R) * G_PI, r = rm * 1.05;
			const double p0[3] = {n->x + GCos (a) * r, n->y + GSin (a) * r, z0}, p1[3] = {n->x - GCos (a) * r, n->y - GSin (a) * r, z0};
			const double t0[3] = {p0[0], p0[1], z0 + 40}, t1[3] = {p1[0], p1[1], z0 + 40};
			gprim_t		*q = Tube (prims, t0, t1, z0, z0, 64);
			q->stage = 3, q->k = 0, q->structural = true;
			SegPush (&b->spines, p0, p1);
		}
		if (decor) // cover hugging the outer wall side of the ring
			for (int i = 0; i < 4; ++i)
			{
				const double a = Rf (R) * G_TAU, r = (rm + SPINE_HW + 46) * RadiusAt (n, a) / n->R;
				const double x = n->x + GCos (a) * r, y = n->y + GSin (a) * r;
				if (SpineClear (&b->spines, x, y, z0, 26) && PortalClear (n, x, y, 30) && InsideRoom (c, x, y, 0.95) && LinesClear (c, x, y, 34))
				{
					gprim_t *q = Box (prims, 1, x, y, z0 + 20, 34, 22, 30, a + G_PI / 2 + Rr (R, -0.3, 0.3), 0, 0);
					q->mat = M_BLOCK, q->k = 6, q->decor = true;
				}
			}
		break;
	}
	case A_RIFT:
	{
		// the ledge goes on the long wall with fewer entrances; walkways run in the channel on the other side
		int pos = 0, neg = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			double u, v;
			ToLocal (n, n->portals[k].pos[0], n->portals[k].pos[1], &u, &v);
			if (v > ry * 0.3)
				pos++;
			else if (v < -ry * 0.3)
				neg++;
		}
		const double side = pos == neg ? Rsign (R) : pos < neg ? 1 : -1, vchan = -side * ry * 0.4;
		ToWorld (n, 0, vchan, b->core);
		b->core[2] = z0;
		memcpy (b->anchor, b->core, sizeof (b->core));
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			double			 pu, pv, pts[4][3], w[2];
			int				 np = 0;
			ToLocal (n, p->inner[0], p->inner[1], &pu, &pv);
			if (p->arrival)
				pts[np][0] = p->pos[0] + p->dir[0] * 80, pts[np][1] = p->pos[1] + p->dir[1] * 80, pts[np++][2] = z0;
			else
			{
				pts[np][0] = p->pos[0], pts[np][1] = p->pos[1], pts[np++][2] = z0;
				pts[np][0] = p->inner[0], pts[np][1] = p->inner[1], pts[np++][2] = z0;
			}
			if (Signd (pv) == side && fabs (pv) > ry * 0.2)
				ToWorld (n, pu, vchan, w); // ledge-side entrance: cross to the channel
			else
				ToWorld (n, pu * 0.85, vchan, w);
			pts[np][0] = w[0], pts[np][1] = w[1], pts[np++][2] = z0;
			memcpy (pts[np++], b->core, sizeof (b->core));
			SegChain (&b->spines, pts, np);
		}
		// ledge band along one long wall: the longest run clear of walkways
		const double v_in = side * ry * 0.12, v_out = side * (ry + 50), vmid = (v_in + v_out) / 2, hw = fabs (v_out - v_in) / 2;
		const double L = 112 / TAN27;
		int			 nus = 0, bs = -1, bl = 0, cs = -1;
		double		 us[256];
		bool		 ok_u[256];
		for (double u = -rx * 0.85; u <= rx * 0.85 && nus < 256; u += 16)
		{
			double w1[2], w2[2];
			ToWorld (n, u, v_in + side * 10, w1);
			ToWorld (n, u, vmid, w2);
			us[nus] = u;
			ok_u[nus++] = SpineClear (&b->spines, w1[0], w1[1], z0, 4) && SpineClear (&b->spines, w2[0], w2[1], z0, 4);
		}
		for (int i = 0; i <= nus; ++i)
		{
			if (i < nus && ok_u[i])
			{
				if (cs < 0)
					cs = i;
			}
			else if (cs >= 0)
			{
				if (i - cs > bl)
					bl = i - cs, bs = cs;
				cs = -1;
			}
		}
		if (bl * 16 >= L + 220)
		{
			const double ua = us[bs], ub = us[bs + bl - 1];
			const bool	 ramp_hi = Rf (R) < 0.5;
			const double lu0 = ramp_hi ? ua : ua + L, lu1 = ramp_hi ? ub - L : ub;
			double		 w[2];
			ToWorld (n, (lu0 + lu1) / 2, vmid, w);
			gprim_t *shelf = Box (prims, 2, w[0], w[1], z0 + 112 - 76, (lu1 - lu0) / 2, hw, 76, n->theta, 0, 0);
			shelf->mat = M_FILL, shelf->structural = true;
			const double dir = ramp_hi ? -1 : 1;
			double		 bxy[2], top[2];
			ToWorld (n, ramp_hi ? lu1 + L : lu0 - L, vmid, bxy);
			gprim_t q = RampMake (c, bxy[0], bxy[1], GCos (n->theta) * dir, GSin (n->theta) * dir, 112, hw, 30);
			q.structural = true;
			PrimPush (prims, &q);
			ToWorld (n, ramp_hi ? lu1 : lu0, vmid, top);
			const double pts[3][3] = {{bxy[0], bxy[1], z0}, {top[0], top[1], z0 + 112}, {w[0], w[1], z0 + 112}};
			SegChain (&b->spines, pts, 3);
			gledge_t *lg = &b->ledge;
			lg->has = true, lg->ramp_hi = ramp_hi, lg->side = side, lg->top = z0 + 112, lg->v_in = v_in, lg->v_out = v_out, lg->lu0 = lu0, lg->lu1 = lu1,
			lg->hw = hw;
			memcpy (lg->ramp_base, pts[0], sizeof (pts[0]));
			memcpy (lg->ramp_top, pts[1], sizeof (pts[1]));
			Spot (b, w[0], w[1], z0 + 112);
		}
		b->gallery_side = (int)side;
		if (decor)
			for (int i = 0; i < 3; ++i)
			{
				double p[2];
				if (!PickFree (c, 36, 40, 0.8, z0, p))
					continue;
				const double hx = Rr (R, 30, 50), hy = Rr (R, 22, 34), yaw = Rf (R) * 6;
				gprim_t		*q = Box (prims, 1, p[0], p[1], z0 + 24, hx, hy, 30, yaw, 0, 0);
				q->mat = M_BLOCK, q->k = 6, q->decor = true;
			}
		break;
	}
	case A_BREAKDOWN:
		PortalSpines (c, b->core);
		if (decor)
		{
			const int nb = Ri (R, 8, 15);
			for (int i = 0; i < nb; ++i)
			{
				const double hx = Rr (R, 30, 95), hy = Rr (R, 26, 70), hz = Rr (R, 22, 60);
				double		 p[2];
				if (!PickFree (c, Maxd (hx, hy) * 1.05, 40, 0.88, z0, p))
					continue;
				const double yaw = Rf (R) * 6, pitch = Rr (R, -0.35, 0.35), roll = Rr (R, -0.3, 0.3);
				gprim_t		*q = Box (prims, 1, p[0], p[1], z0 + hz * 0.45, hx, hy, hz, yaw, pitch, roll);
				q->mat = M_BLOCK, q->k = 10, q->r = 4, q->decor = true;
			}
			for (int i = 0; i < 2; ++i) // gentle rubble mounds
			{
				double p[2];
				if (!PickFree (c, 130, 30, 0.75, z0, p))
					continue;
				const double ex = Rr (R, 130, 190), ey = Rr (R, 110, 160), ez = Rr (R, 66, 86), th = Rf (R) * 6;
				gprim_t		*q = Ell (prims, 1, p[0], p[1], z0 - 24, ex, ey, ez, th);
				q->mat = M_BLOCK, q->k = 50, q->decor = true, q->mound = true;
			}
		}
		break;
	case A_ARENA:
		PortalSpines (c, b->core);
		if (decor)
		{
			const int np = Ri (R, 3, 6);
			for (int i = 0; i < np; ++i)
			{
				const double r = Rr (R, 26, 46);
				double		 p[2];
				if (!PickFree (c, r * 1.4 + 10, 50, 0.78, z0, p))
					continue;
				const double a[3] = {p[0], p[1], z0 - 30}, e[3] = {p[0], p[1], z0 + H + 60};
				Clear (Cone (prims, 1, a, e, r * 1.45, r), M_CLEARICE, 24, true);
				Spot (b, p[0], p[1], z0);
			}
		}
		break;
	case A_ENTRANCE:
	{
		PortalSpines (c, b->core);
		const double a[3] = {n->x, n->y, z0 + H * 0.55}, e[3] = {n->x + 30, n->y - 20, z0 + H + 520};
		gprim_t		*q = Cone (prims, 0, a, e, 110, 80);
		Noisy (q, wall_amp, 0, 40, 1, 1);
		q->shaft = true;
		if (P->arrival)
			LabArrival (c);
		break;
	}
	case A_EXTRACTION:
	{
		PortalSpines (c, b->core);
		const double a[3] = {n->x, n->y, z0 + H * 0.5}, e[3] = {n->x - 20, n->y + 40, z0 + H + 560};
		Noisy (Cone (prims, 0, a, e, 120, 70), wall_amp, 0, 40, 1, 1);
		break;
	}
	default:
		PortalSpines (c, b->core);
	}

	if (decor && FightArch (n->arche)) // cover near each floor-level portal, flanking the approach
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (p->arrival || p->kind == E_POCKET)
				continue;
			for (int t = 0; t < 10; ++t)
			{
				const double fwd = Rr (R, 130, 200), sg = Rsign (R), lat = sg * Rr (R, 85, 130);
				const double x = p->inner[0] + p->dir[0] * fwd - p->dir[1] * lat, y = p->inner[1] + p->dir[1] * fwd + p->dir[0] * lat;
				if (!InsideRoom (c, x, y, 0.92) || !SpineClear (&b->spines, x, y, z0, 40) || !LinesClear (c, x, y, 36))
					continue;
				if (b->plateau.has && Hyp2 (x - b->plateau.x, y - b->plateau.y) < b->plateau.rp + 60)
					continue;
				const double hx = Rr (R, 30, 38), hy = Rr (R, 20, 30), yaw = GAtan2 (p->dir[1], p->dir[0]) + G_PI / 2 + Rr (R, -0.4, 0.4);
				gprim_t		*q = Box (prims, 1, x, y, z0 + 22, hx, hy, 30, yaw, 0, 0);
				q->mat = M_BLOCK, q->k = 6, q->decor = true;
				Spot (b, x, y, z0);
				break;
			}
		}

	// Stagger cover around gallery margins, away from portals and landings.
	if (P->arrival && decor && FightArch (n->arche))
		for (int i = 0; i < 7; ++i)
		{
			const double yaw = n->theta + i*G_TAU/7, radius = n->R * (i%2 ? .57 : .73);
			const double x = n->x + radius*GCos (yaw), y = n->y + radius*GSin (yaw);
			if (InsideRoom (c, x, y, .82) && SpineClear (&b->spines, x, y, z0, 98) && PortalClear (n, x, y, 112) &&
				LinesClear (c, x, y, 98) && PlateauClear (c, x, y, 98) && LedgeRampClear (c, x, y, 98))
				LabFins (prims, x, y, z0, yaw, 76 + (i%3)*39);
		}

	// glacial topology the formations pass can read: a talus cone of ice debris (it becomes a frozen waterfall) and a
	// scoured meltwater hollow (it becomes a frozen pool)
	if (decor && FightArch (n->arche))
	{
		for (int pass = 0; pass < 2; ++pass)
		{
			if (Rf (R) >= (pass ? 0.6 : 0.65))
				continue;
			const double r = pass ? 110 : Rr (R, 100, 130), need = pass ? 110 : r * 0.9;
			double		 p[2];
			bool		 found = false;
			for (int i = 0; i < 6 && !found; ++i)
			{
				if (!PickFree (c, need, 30, 0.72, z0, p))
					continue;
				found = true;
				if (b->ledge.has)
				{
					double u, v;
					ToLocal (n, p[0], p[1], &u, &v);
					const gledge_t *lg = &b->ledge;
					const double	Lr = 112 / TAN27;
					found = !(v * lg->side > lg->v_in * lg->side - need - 20 && u > lg->lu0 - Lr - need && u < lg->lu1 + Lr + need);
				}
			}
			if (!found)
				continue;
			if (!pass)
			{
				const double ey = r * Rr (R, 0.8, 1), ez = Rr (R, 125, 145), th = Rf (R) * 6;
				gprim_t		*q = Ell (prims, 1, p[0], p[1], z0 - 70, r, ey, ez, th);
				q->mat = M_GRAVEL, q->k = 50, q->decor = true, q->mound = true;
			}
			else
			{
				const double ex = Rr (R, 100, 130), ey = Rr (R, 80, 110), th = Rf (R) * 6;
				gprim_t		*q = Ell (prims, 0, p[0], p[1], z0 + 2, ex, ey, 28, th);
				q->mat = M_GRAVEL, q->k = 24;
			}
		}
	}

	// landmark
	if (n->arche == A_ENTRANCE)
	{
		const double a[3] = {n->x + 30, n->y - 20, z0 + H + 470}, e[3] = {n->x + 30, n->y - 20, z0 + H + 560};
		Clear (Cone (prims, 1, a, e, 150, 150), M_BEACON, 0, false);
		b->has_lm = true, b->lm[0] = n->x, b->lm[1] = n->y, b->lm[2] = z0 + H;
	}
	else if (n->arche == A_EXTRACTION)
	{
		double p[2];
		if (!PickFree (c, 50, 60, 0.6, z0, p))
			p[0] = n->x + 60, p[1] = n->y;
		const double a[3] = {p[0], p[1], z0 - 20}, e[3] = {p[0], p[1], z0 + 150};
		Clear (Cone (prims, 1, a, e, 34, 16), M_BEACON, 10, false);
		b->has_lm = true, b->lm[0] = p[0], b->lm[1] = p[1], b->lm[2] = z0 + 120;
	}
	else if (n->arche != A_POCKET && decor)
	{
		double *s = c->lm_spot;
		if (c->has_lm_spot && !(SpineClear (&b->spines, s[0], s[1], z0, 60) && PlateauClear (c, s[0], s[1], 50) && LedgeRampClear (c, s[0], s[1], 90) &&
								LedgeBandClear (c, s[0], s[1], 90)))
			c->has_lm_spot = PickLandmark (c, true, s);
		if (c->has_lm_spot && !LedgeBandClear (c, s[0], s[1], 90))
			c->has_lm_spot = PickFree (c, 90, 60, 0.8, z0, s);
		if (!c->has_lm_spot)
			c->has_lm_spot = PickFree (c, 70, 60, 0.8, z0, s);
	}
	if (n->arche != A_ENTRANCE && n->arche != A_EXTRACTION && n->arche != A_POCKET && decor && c->has_lm_spot) // else no room off the walkways
	{
		const double *s = c->lm_spot;
		double		  zb = z0; // stand the landmark on the deck or ledge if it falls there
		double		  u, v;
		ToLocal (n, s[0], s[1], &u, &v);
		if (b->deck.has && u * b->deck.side > b->deck.u0 * b->deck.side + 30)
			zb = b->deck.top;
		if (b->ledge.has && v * b->ledge.side > b->ledge.v_in * b->ledge.side - 40 && u > b->ledge.lu0 - 60 && u < b->ledge.lu1 + 60)
			zb = b->ledge.top;
		b->has_lm = true;
		BuildLandmark (n, n->lm_type, R, s, prims, zb, z0 + H, b->lm);
	}
	if (n->arche == A_POCKET)
		b->has_lm = true, b->lm[0] = n->x, b->lm[1] = n->y, b->lm[2] = z0 + 24;

	SegsToSpines (&b->spines, prims, 0);
}

/* ---------------- macro caverns ---------------- */

// lab_macro replaces a gallery's single ellipsoid with one of five composite silhouettes. Each is drawn in the room's
// local frame (u along the long axis, v across, z up from z0) from boxes, cones, wedges and arcs. Every portal reaches
// the floor of the right level through a short corridor and a walkway spine, and every level joins the others by
// ramps no steeper than TAN27.

static double Wrap (double a);
static void MBase (gprim_t *q, double rough)
{
	Noisy (q, 8 * rough, 5 * rough, 30, 1.6, 0.7);
}
static void MW (const groomctx_t *c, double u, double v, double z, double *out)
{
	ToWorld (c->n, u, v, out);
	out[2] = z;
}
static void MGrow (gprim_t *q, double m)
{
	for (int i = 0; i < 3; ++i)
		q->bb[i] -= m, q->bb[i + 3] += m;
}
// Noisy air box with a floor at zf, roof zc and half sizes hu, hv (rounded by r), turned by yaw from the room frame.
static gprim_t *MAir (groomctx_t *c, double u, double v, double zf, double zc, double hu, double hv, double r, double yaw)
{
	double		 w[3];
	const double hz = (zc - zf) / 2;
	r = Mind (r, Mind (hu, Mind (hv, hz)) * 0.9);
	MW (c, u, v, 0, w);
	gprim_t *q = Box (c->prims, 0, w[0], w[1], zf + hz, hu - r, hv - r, hz - r, c->n->theta + yaw, 0, 0);
	q->r = r;
	MGrow (q, r);
	SetNoisy (q, zf, 14 * c->P->rough, 16 * c->P->rough, 40);
	return q;
}
// A ramp rising h from (u, v, zbase) along local heading a, exactly TAN27, flat for `over` past its crest.
static void MRamp (groomctx_t *c, double u, double v, double zbase, double a, double h, double w, double over, double *base, double *top)
{
	double		 o[3];
	const double ang = c->n->theta + a, dx = GCos (ang), dy = GSin (ang), L = h / TAN27;
	MW (c, u, v, zbase, o);
	gprim_t q = WedgeMake (o[0], o[1], zbase, dx, dy, L, h, w, over);
	q.structural = true;
	PrimPush (c->prims, &q);
	base[0] = o[0], base[1] = o[1], base[2] = zbase;
	top[0] = o[0] + dx * L, top[1] = o[1] + dy * L, top[2] = zbase + h;
}
// Ramp that climbs to (ut, vt) heading a: place the foot back along the heading.
static void MRampTo (groomctx_t *c, double ut, double vt, double zbase, double a, double h, double w, double over, double *base, double *top)
{
	const double L = h / TAN27;
	MRamp (c, ut - L * GCos (a), vt - L * GSin (a), zbase, a, h, w, over, base, top);
}
static void MSegW (groomctx_t *c, const double *a, const double *b)
{
	SegPush (&c->b->spines, a, b);
}
static bool MFree (const groomctx_t *c, double x, double y, double z, double r)
{
	for (int i = 0; i < c->b->nplates; ++i)
		if (Hyp2 (x - c->b->plates[i][0], y - c->b->plates[i][1]) < c->b->plates[i][2] + r)
			return false;
	return SpineClear (&c->b->spines, x, y, z, r) && PortalClear (c->n, x, y, r);
}
static void MKeep (groomctx_t *c, double x, double y, double r)
{
	groom_t *b = c->b;
	if (b->nplates < 40)
		b->plates[b->nplates][0] = x, b->plates[b->nplates][1] = y, b->plates[b->nplates][2] = r, b->nplates++;
}
// keep-out discs along an arc about (cx, cy)
static void MKeepArc (groomctx_t *c, double cx, double cy, double rm, double a0, double span, double halfw)
{
	const int n = (int)ceil (span * rm / Maxd (1.0, halfw * 1.2)) + 1;
	for (int i = 0; i <= n; ++i)
	{
		const double a = a0 + span * i / n;
		MKeep (c, cx + GCos (a) * rm, cy + GSin (a) * rm, halfw + 24);
	}
}
// A climbing strip in local coordinates: a ramp of rise h from the floor at (u, v), then a flat deck `over` long, with a walkway
// along it. Fails (and builds nothing) when it would sit on a walkway or a doorway.
static bool MStrip (groomctx_t *c, double u, double v, double zb, double a, double h, double w, double over, bool walk, double *foot, double *top, double *end)
{
	const double L = h / TAN27, len = L + over;
	for (double d = 0; d <= len + 1; d += 60)
	{
		double wp[3];
		MW (c, u + d * GCos (a), v + d * GSin (a), 0, wp);
		if (!MFree (c, wp[0], wp[1], zb, w + 30))
			return false;
	}
	MRamp (c, u, v, zb, a, h, w, over, foot, top);
	MW (c, u + len * GCos (a), v + len * GSin (a), zb + h, end);
	for (double d = 0; d <= len + 1; d += 60)
	{
		double wp[3];
		MW (c, u + d * GCos (a), v + d * GSin (a), 0, wp);
		MKeep (c, wp[0], wp[1], w + 30);
	}
	if (walk)
	{
		MSegW (c, foot, top);
		if (over > 0)
			MSegW (c, top, end);
	}
	return true;
}
// First free floor spot (radius r at height z) among local candidates (u, v as fractions of rx, ry); the socket is added there.
static bool SockAtFree (groomctx_t *c, int kind, const double (*uv)[2], int n, double z, double r, double yaw_local, double zoff)
{
	for (int i = 0; i < n; ++i)
	{
		double w[3];
		MW (c, uv[i][0] * c->rx, uv[i][1] * c->ry, 0, w);
		if (MFree (c, w[0], w[1], z, r) && MFree (c, w[0], w[1], z + 96, r))
		{
			AddSock (c, kind, w[0], w[1], z + zoff, c->n->theta + yaw_local);
			return true;
		}
	}
	return false;
}

// Round 5: every macro hall is composed from several heavily intersecting lobes, so no hall reads as one primitive. Three to five
// off-axis cavities (rotated ellipsoids, tilted chimneys) on staggered floors, smooth-unioned into the archetype. A private stream
// keyed by room id; every lobe keeps inside the region and clear of the other halls.
static bool LobeFits (const gmission_t *m, const gnode_t *n, const gparams_t *P, double x, double y, double ext, double zlo, double zhi)
{
	if (fabs (x) + ext > P->half[0] - 112 || fabs (y) + ext > P->half[1] - 112)
		return false;
	// a lobe's air has its own floor: it must never swallow the floor of a connector, so it keeps off every doorway's outward run
	for (int k = 0; k < n->nportals; ++k)
	{
		const gportal_t *p = &n->portals[k];
		const double	 far_end[2] = {p->pos[0] - p->dir[0] * 1100, p->pos[1] - p->dir[1] * 1100};
		if (SegDist2D (x, y, p->pos[0], p->pos[1], far_end[0], far_end[1]) < ext + 260)
			return false;
	}
	for (int j = 0; j < m->nnodes; ++j)
	{
		const gnode_t *o = &m->nodes[j];
		if (j == n->id || Fused (m, n->id, j))
			continue;
		double lo, hi;
		NodeZ (o, &lo, &hi);
		if (zlo > hi + 60 || zhi < lo - 60)
			continue;
		if (Hyp2 (x - o->x, y - o->y) < ext + o->reff * 0.9 + 40)
			return false;
	}
	return true;
}
static void MacroCompoundLobes (groomctx_t *c)
{
	const gnode_t *n = c->n;
	if (c->P->macro_mode <= 0)
		return;
	grng_t		 L = Rng (Hash32 (c->P->seed, 0x4c4f4200u + (uint32_t)n->id));
	const double rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0, rough = c->P->rough;
	const int	 count = Ri (&L, 4, 6); // round 8: more, bolder lobes
	const double floors[3] = {z0, z0 + 72, z0 + 136};
	for (int i = 0; i < count; ++i)
	{
		const bool	 chimney = i == count - 1;
		const double side = i & 1 ? 1.0 : -1.0, off = Rr (&L, 0.42, 0.82);
		double		 lu = i % 3 == 2 ? side * off * rx : Rr (&L, -0.4, 0.4) * rx, lv = i % 3 == 2 ? Rr (&L, -0.3, 0.3) * ry : side * off * ry;
		double		 lrx = Rr (&L, 0.48, 0.86) * rx, lry = Rr (&L, 0.48, 0.86) * ry, lh = Rr (&L, 0.48, 0.92) * H;
		const double yaw = Rr (&L, -0.9, 0.9), lean = Rr (&L, 15, 30) * G_PI / 180, dir = Rf (&L) * G_TAU, k = Rr (&L, 64, 96);
		const int	 fi = i == 0 ? 0 : Ri (&L, 0, 2);
		const double zf = floors[fi];
		double		 w[3];
		bool		 ok = false;
		for (int tries = 0; tries < 4 && !ok; ++tries)
		{
			MW (c, lu, lv, 0, w);
			ok = LobeFits (c->m, n, c->P, w[0], w[1], Maxd (lrx, lry), zf, zf + lh);
			if (!ok)
				lu *= 0.82, lv *= 0.82, lrx *= 0.85, lry *= 0.85;
		}
		if (!ok)
			continue;
		if (!chimney)
			SetNoisy (Ell (c->prims, 0, w[0], w[1], zf + 0.2 * lh, lrx, lry, 0.8 * lh, n->theta + yaw), zf, 14 * rough, 16 * rough, k);
		else
		{
			// a tilted vault: from inside the hall up into an overhang, leaning off vertical
			const double len = Rr (&L, 0.5, 0.75) * H, r1 = Rr (&L, 0.16, 0.26) * Mind (rx, ry);
			const double a[3] = {w[0], w[1], z0 + 0.3 * H};
			double		 b[3] = {a[0] + GCos (dir) * GSin (lean) * len, a[1] + GSin (dir) * GSin (lean) * len, a[2] + GCos (lean) * len};
			if (b[2] > c->P->half[2] - 96 || !LobeFits (c->m, n, c->P, b[0], b[1], r1, a[2], b[2]))
				continue;
			gprim_t *q = Cone (c->prims, 0, a, b, r1, 0.6 * r1);
			Noisy (q, 14 * rough, 0, k, 1, 1);
		}
		// a raised floor gets a ramp up from the hall, when the ground there is open
		if (!chimney && fi > 0)
		{
			const double h = zf - z0, e = Mind (lrx, lry), len = Hyp2 (lu, lv) + 1e-6;
			const double tu = -lu / len, tv = -lv / len, a_out = GAtan2 (lv, lu), Lr = h / TAN27;
			const double bu = lu + tu * (0.45 * e + Lr), bv = lv + tv * (0.45 * e + Lr);
			double		 sf, sr, sf2, sr2;
			if (MSurface (c, bu, bv, &sf, &sr) && fabs (sf - z0) < 1 && MSurface (c, lu + tu * 0.45 * e, lv + tv * 0.45 * e, &sf2, &sr2))
			{
				double foot[3], top[3], end[3];
				MStrip (c, bu, bv, z0, a_out, h, 70, 40, true, foot, top, end);
			}
		}
	}
}

// Round 6: Workshop pit-edge pieces (scaffold tower, rim walkway, stair flight). A candidate is a local (u, v) as fractions of
// (rx, ry) and a local facing; `facing < -9` means "toward the hall's centre". Every probe point of the module's footprint must
// keep off walkways, doorways and earlier pieces, and the ground at the origin must be open standing ground with headroom.
static bool SockPit (groomctx_t *c, int kind, const double (*cd)[3], int ncd, double z, double headroom, bool surface)
{
	static const struct
	{
		int	   kind, np;
		double p[3][3]; // module-local x, y, probe radius
	} probe[] = {{TERRAIN_KIT_SCAFFOLD_TOWER, 2, {{0, 0, 112}, {-130, -96, 56}, {0, 0, 0}}},
				 {TERRAIN_KIT_RIM_WALKWAY, 3, {{0, 0, 60}, {-60, 0, 26}, {140, 0, 36}}},
				 {TERRAIN_KIT_STAIR_FLIGHT, 3, {{-128, 0, 64}, {0, 0, 72}, {128, 0, 64}}}};
	int pi = 0;
	while (probe[pi].kind != kind)
		++pi;
	// tall (1:1) halls are small: a piece may squeeze closer to walkways, down to about its own footprint
	for (int pass = 0; pass < 3; ++pass)
	{
		const double sc = pass == 0 ? 1.0 : pass == 1 ? 0.78 : 0.6;
		for (int i = 0; i < ncd; ++i)
		{
			const double u = cd[i][0] * c->rx, v = cd[i][1] * c->ry, yaw = cd[i][2] < -9 ? GAtan2 (-v, -u) : cd[i][2], wyaw = c->n->theta + yaw;
			double		 w[3], zf, zr;
			MW (c, u, v, 0, w);
			bool ok = !surface || (MSurface (c, u, v, &zf, &zr) && fabs (zf - z) < 24 && zr - zf > headroom);
			for (int k = 0; k < probe[pi].np && ok; ++k)
			{
				const double *q = probe[pi].p[k], px = w[0] + q[0] * GCos (wyaw) - q[1] * GSin (wyaw), py = w[1] + q[0] * GSin (wyaw) + q[1] * GCos (wyaw);
				ok = MFree (c, px, py, z, q[2] * sc) && MFree (c, px, py, z + 96, q[2] * sc);
			}
			if (!ok)
				continue;
			AddSock (c, kind, w[0], w[1], z, wyaw);
			for (int k = 0; k < probe[pi].np; ++k)
			{
				const double *q = probe[pi].p[k];
				MKeep (c, w[0] + q[0] * GCos (wyaw) - q[1] * GSin (wyaw), w[1] + q[0] * GSin (wyaw) + q[1] * GCos (wyaw), q[2] * sc + 20);
			}
			return true;
		}
	}
	return false;
}

// Open standing ground anywhere in the hall, rim-first, facing the centre: the fallback when the preferred spots are taken (small 1:1 halls).
static bool SockGrid (groomctx_t *c, int kind, double z, double headroom)
{
	double cd[40][3];
	int	   n = 0;
	static const double f[8] = {0.72, -0.72, 0.5, -0.5, 0.3, -0.3, 0.12, -0.12};
	for (int ring = 0; ring < 2; ++ring)
		for (int i = 0; i < 8; ++i)
			for (int j = 0; j < 8; ++j)
			{
				const bool outer = fabs (f[i]) > 0.4 || fabs (f[j]) > 0.4;
				if (outer == !ring && n < 40)
					cd[n][0] = f[i], cd[n][1] = f[j], cd[n++][2] = -10;
			}
	return SockPit (c, kind, cd, n, z, headroom, true);
}

static void MacroPitKit (groomctx_t *c)
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, z0 = c->z0;
	if (n->subbiome == SB_AGARTHA)
		return;
	for (int i = 0; i < c->b->nsocks; ++i) // earlier sockets are footprints too
		MKeep (c, c->b->socks[i].x, c->b->socks[i].y, 100);
	switch (n->macro_kind)
	{
	case MK_WELL:
	{
		// the rim ring is a full circle of walkway, so nothing with a radial footprint fits between it and the wall: the tower stands
		// on the sump floor instead (its lookout deck lands level with the rim), and the walkway juts from the inner rim over the lip
		const double Rw = 0.95 * Mind (rx, ry), rs = Mind (0.75 * Rw, Maxd (0.55 * Rw, 330)), zs = z0 - Mind (160.0, Maxd (112.0, (rs - 96.0) * TAN27));
		// the walkway's nose reaches ~120 u past the lip
		double lip[8][3];
		const double ro = rs + 8;
		for (int i = 0; i < 8; ++i)
		{
			const double a = (i < 4 ? 0.5 : 0.0) + G_TAU * i / 8 + 0.3;
			lip[i][0] = ro * GCos (a) / rx, lip[i][1] = ro * GSin (a) / ry, lip[i][2] = -10;
		}
		if (!SockPit (c, TERRAIN_KIT_RIM_WALKWAY, lip, 8, z0, 130, false))
			SockGrid (c, TERRAIN_KIT_RIM_WALKWAY, z0, 130);
		double		 sump[24][3];
		for (int i = 0; i < 24; ++i)
		{
			const double a = 0.9 + G_TAU * (i % 8) / 8, rho = (0.5 + 0.17 * (i / 8)) * rs;
			sump[i][0] = rho * GCos (a) / rx, sump[i][1] = rho * GSin (a) / ry, sump[i][2] = -10;
		}
		if (!SockPit (c, TERRAIN_KIT_SCAFFOLD_TOWER, sump, 24, zs, 270, false))
			SockGrid (c, TERRAIN_KIT_SCAFFOLD_TOWER, z0, 270);
		break;
	}
	case MK_CHASM:
	{
		const double ut = 0.27 * rx;
		static const double bank[8][3] = {{0.45, 0.3, G_PI}, {0.45, -0.3, G_PI}, {0.48, 0.0, G_PI}, {0.42, 0.45, G_PI}, {0.42, -0.45, G_PI}, {0.5, 0.2, G_PI}, {0.5, -0.2, G_PI}, {0.46, 0.55, G_PI}};
		if (!SockPit (c, TERRAIN_KIT_SCAFFOLD_TOWER, bank, 8, z0, 270, false))
			SockGrid (c, TERRAIN_KIT_SCAFFOLD_TOWER, z0, 270);
		double rimc[8][3];
		const double fu = -(ut + 70) / rx, vs[8] = {0.3, -0.3, 0.0, 0.45, -0.45, 0.15, -0.15, 0.55};
		for (int i = 0; i < 8; ++i)
			rimc[i][0] = fu, rimc[i][1] = vs[i], rimc[i][2] = 0.0;
		if (!SockPit (c, TERRAIN_KIT_RIM_WALKWAY, rimc, 8, z0, 130, false))
			SockGrid (c, TERRAIN_KIT_RIM_WALKWAY, z0, 130);
		break;
	}
	case MK_SHAFT:
	{
		const double Rs = 0.9 * Mind (rx, ry), zf = z0 - 80, zt = z0 + 176, span = 240 * (G_PI / 180);
		double		 land = n->theta + G_PI / 2;
		for (int k = 0; k < n->nportals; ++k)
			if (!n->portals[k].arrival && n->portals[k].lvl > 0)
				land = n->portals[k].phi;
		const double a0 = land - 0.5 - span, rring = Maxd (0.36 * Rs, 230), rin = Maxd (0.58 * Rs, rring + 70), rm = (rin + Rs) / 2;
		// from the flat landing under the upper doorway, nose over the shaft
		for (int i = 0; i < 3; ++i)
		{
			const double a = a0 + span + 0.2 + 0.3 * i, w[3] = {n->x + GCos (a) * rm, n->y + GSin (a) * rm, zt};
			if (MFree (c, w[0], w[1], zt, 70) && MFree (c, w[0] + GCos (a + G_PI) * 140, w[1] + GSin (a + G_PI) * 140, zt, 44) && MFree (c, w[0] - GCos (a + G_PI) * 60, w[1] - GSin (a + G_PI) * 60, zt, 50))
			{
				AddSock (c, TERRAIN_KIT_RIM_WALKWAY, w[0], w[1], zt, a + G_PI);
				MKeep (c, w[0], w[1], 90);
				break;
			}
		}
		// the clear funnel floor below
		static const double low[6][3] = {{0.0, 0.34, -10}, {0.0, -0.34, -10}, {0.2, 0.3, -10}, {-0.2, -0.3, -10}, {0.0, 0.5, -10}, {0.0, -0.5, -10}};
		if (!SockPit (c, TERRAIN_KIT_SCAFFOLD_TOWER, low, 6, zf, 270, false))
			SockGrid (c, TERRAIN_KIT_SCAFFOLD_TOWER, zf, 270);
		break;
	}
	case MK_TERRACE:
	{
		// a 128 flight bridges one 120 flank step: its top landing butts against the step's face
		static const double mid[4][3] = {{0.30 - 0.0, 0.64, 0.0}, {0.30, -0.64, 0.0}, {0.30, 0.2, 0.0}, {0.30, -0.2, 0.0}};
		double			   st[4][3];
		bool			   done = false;
		for (int pass = 0; pass < 2 && !done; ++pass)
		{
			const double us = pass ? -0.08 : 0.30, zb = pass ? z0 - 120 : z0;
			for (int i = 0; i < 4; ++i)
				st[i][0] = us - 128 / rx, st[i][1] = mid[i][1], st[i][2] = 0.0;
			done = SockPit (c, TERRAIN_KIT_STAIR_FLIGHT, st, 4, zb, 200, true);
		}
		if (!done)
		{
			static const double up[4][3] = {{0.68, 0.5, G_PI}, {0.68, -0.5, G_PI}, {0.7, 0.0, G_PI}, {0.64, 0.3, G_PI}};
			if (!SockPit (c, TERRAIN_KIT_SCAFFOLD_TOWER, up, 4, z0 + 120, 270, true))
				SockGrid (c, TERRAIN_KIT_SCAFFOLD_TOWER, z0, 270);
		}
		break;
	}
	default:
		break;
	}
}

static void MacroSockets (groomctx_t *c)
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, z0 = c->z0;
	const bool	   agartha = n->subbiome == SB_AGARTHA;
	static const double rim[8][2] = {{0.0, 0.62}, {0.0, -0.62}, {0.45, 0.6}, {-0.45, -0.6}, {-0.45, 0.6}, {0.45, -0.6}, {0.62, 0.0}, {-0.62, 0.0}};
	static const double inner[6][2] = {{0.3, 0.0}, {-0.3, 0.0}, {0.0, 0.3}, {0.0, -0.3}, {0.2, 0.25}, {-0.2, -0.25}};
	switch (n->macro_kind)
	{
	case MK_CHASM:
	{
		// the steel truss rides the natural bridge's deck (the basalt belly below stays as its support)
		const double ut = 0.27 * rx, ba = GAtan2 (0.44 * ry, 2 * (ut + 56));
		AddSock (c, TERRAIN_KIT_BRIDGE_SPAN, n->x, n->y, z0 + 60, n->theta + ba);
		break;
	}
	case MK_CATHEDRAL:
		if (!SockAtFree (c, agartha ? TERRAIN_KIT_AGARTHA_PLINTH : TERRAIN_KIT_GANTRY_DECK, rim, 8, z0, 130, G_PI * 0.5, 0))
			SockAtFree (c, agartha ? TERRAIN_KIT_AGARTHA_PLINTH : TERRAIN_KIT_GANTRY_DECK, inner, 6, z0, 130, 0, 0);
		break;
	case MK_WELL:
		if (!SockAtFree (c, agartha ? TERRAIN_KIT_AGARTHA_SHRINE : TERRAIN_KIT_HEADFRAME, rim, 8, z0, 120, 0, 0))
			SockAtFree (c, agartha ? TERRAIN_KIT_AGARTHA_SHRINE : TERRAIN_KIT_HEADFRAME, inner, 6, z0, 120, 0, 0);
		break;
	case MK_TERRACE:
	{
		static const double mid[4][2] = {{0.0, 0.5}, {0.0, -0.5}, {0.04, 0.3}, {0.04, -0.3}}, upper[4][2] = {{0.56, 0.5}, {0.56, -0.5}, {0.5, 0.0}, {0.62, 0.3}};
		SockAtFree (c, TERRAIN_KIT_GANTRY_DECK, mid, 4, z0, 130, -G_PI * 0.5, 0);
		SockAtFree (c, TERRAIN_KIT_HEADFRAME, upper, 4, z0 + 120, 110, 0, 0);
		break;
	}
	case MK_SHAFT:
	{
		// a riveted collar clamped on one half of the split spire
		const double d = Maxd (0.24 * 0.9 * Mind (rx, ry), 165), zf = z0 - 80;
		double		 w[3];
		MW (c, d, 0, 0, w);
		AddSock (c, TERRAIN_KIT_PIER_COLLAR, w[0], w[1], zf + 48, n->theta);
		break;
	}
	default:
		break;
	}
	if (agartha) // every Agartha hall gets some cyclopean brushwork, whatever its archetype
	{
		static const double any[10][2] = {{0.0, 0.6}, {0.0, -0.6}, {0.5, 0.45}, {-0.5, -0.45}, {-0.5, 0.45}, {0.5, -0.45}, {0.3, 0.0}, {-0.3, 0.0}, {0.0, 0.25}, {0.0, -0.25}};
		bool		   have = false;
		for (int i = 0; i < c->b->nsocks; ++i)
			have |= c->b->socks[i].kind == TERRAIN_KIT_AGARTHA_PLINTH || c->b->socks[i].kind == TERRAIN_KIT_AGARTHA_SHRINE;
		if (!have)
			SockAtFree (c, n->macro_kind == MK_WELL ? TERRAIN_KIT_AGARTHA_SHRINE : TERRAIN_KIT_AGARTHA_PLINTH, any, 10, z0, 120, 0, 0);
	}	MacroPitKit (c);
}

static void MCore (groomctx_t *c, double u, double v, double z)
{
	MW (c, u, v, z, c->b->core);
	memcpy (c->b->anchor, c->b->core, sizeof (c->b->core));
}
// Nearest point on the segment (u0,v0)-(u1,v1), local coordinates.
static void MNearest (double u, double v, double u0, double v0, double u1, double v1, double *out)
{
	const double du = u1 - u0, dv = v1 - v0, l2 = du * du + dv * dv;
	const double t = l2 > 0 ? Clampd (((u - u0) * du + (v - v0) * dv) / l2, 0, 1) : 0;
	out[0] = u0 + du * t, out[1] = v0 + dv * t;
}

// Wall material of a macro room's air, by sub-biome. SB_BASALT keeps diggable ice walls: its bedrock is the ribs.
static int SubMat (const gnode_t *n)
{
	switch (n->subbiome)
	{
	case SB_WORKSHOP:
		return M_SCARRED;
	case SB_CREVASSE:
		return M_CREVASSE;
	case SB_AGARTHA:
		return M_AGARTHA;
	default:
		return M_ICE;
	}
}
// Material of upper ribs and blades that follow the sub-biome.
static int SubRib (const gnode_t *n)
{
	return n->subbiome == SB_CREVASSE ? M_CREVASSE : n->subbiome == SB_WORKSHOP ? M_CLEARICE : M_BASALT;
}
// A hanging curtain of three icicles from a ceiling at zc: it drops `drop` but its tips stay above ztip.
static void MCurtain (groomctx_t *c, double x, double y, double zc, double drop, double ztip, double yaw, double r, int mat)
{
	const double zb = Maxd (zc - drop, ztip);
	if (zc - zb < 50)
		return;
	const double u = GCos (yaw), v = GSin (yaw);
	for (int i = -1; i <= 1; ++i)
	{
		const double h = (zc - zb) * (i == 0 ? 1 : i < 0 ? 0.62 : 0.8);
		const double a[3] = {x - i * 0.9 * r * v, y + i * 0.9 * r * u, zc + 40}, b[3] = {a[0] + 10 * u, a[1] + 10 * v, zc - h};
		Clear (Cone (c->prims, 1, a, b, i ? 0.7 * r : r, 4), mat, 8, true);
	}
}
// A canted slab of indestructible basalt standing on a floor at zf, `height` tall.
static gprim_t *MOutcrop (groomctx_t *c, double x, double y, double zf, double hx, double hy, double height, double yaw, double lean)
{
	const double hz = (height + 30) / 2;
	gprim_t		*q = Box (c->prims, 1, x, y, zf - 30 + hz, hx, hy, hz, yaw, 0, lean);
	q->mat = M_BASALT, q->k = 10, q->r = 4, q->decor = true;
	return q;
}

// Doorway at every portal, then a corridor to its floor point on the room's walkway graph (to[k], at the portal's own
// level). Arrival portals open 112 above their landing: the corridor starts at the foot of the drop.
static void MPortals (groomctx_t *c, const double (*to)[3])
{
	const gnode_t *n = c->n;
	const double   rough = c->P->rough, cw = Maxd (100, c->P->tunnel_scale * 68 * 0.9);
	for (int k = 0; k < n->nportals; ++k)
	{
		const gportal_t *p = &n->portals[k];
		const double	 zl = n->z0 + p->lvl, zf = p->pos[2];
		double			 land[3] = {p->inner[0], p->inner[1], zl};
		if (p->arrival)
		{
			const double a[3] = {p->pos[0] - p->dir[0] * 24, p->pos[1] - p->dir[1] * 24, zf + 62};
			const double b[3] = {p->pos[0] + p->dir[0] * 60, p->pos[1] + p->dir[1] * 60, zf + 62};
			MBase (OTubeF (c->prims, a, b, zf, zf, cw, cw * 0.96), rough);
			land[0] = p->pos[0] + p->dir[0] * 80, land[1] = p->pos[1] + p->dir[1] * 80;
			gprim_t *pad = Box (c->prims, 0, land[0], land[1], (zl + zf + 170) / 2, 110, 110, (zf + 170 - zl) / 2, 0, 0, 0);
			SetNoisy (pad, zl, 8 * rough, 8 * rough, 30);
			const double ca[3] = {land[0], land[1], zl + 62}, cb[3] = {to[k][0], to[k][1], zl + 62};
			MBase (OTubeF (c->prims, ca, cb, zl, zl, cw, cw * 0.96), rough);
			SegPush (&c->b->spines, land, to[k]);
		}
		else
		{
			const double a[3] = {p->pos[0] - p->dir[0] * 24, p->pos[1] - p->dir[1] * 24, zl + 62}, b[3] = {to[k][0], to[k][1], zl + 62};
			MBase (OTubeF (c->prims, a, b, zl, zl, cw, cw * 0.96), rough);
			if (n->macro_kind == MK_SHAFT && p->lvl <= 0)
			{
				// Keep low shaft entrances open underneath the start of the spiral ramp.
				gprim_t *cut = OTubeF (c->prims, a, b, zl, zl, 68, 72);
				cut->stage = 3, cut->k = 0, cut->structural = true;
			}
			const double pts[3][3] = {{p->pos[0], p->pos[1], zl}, {p->inner[0], p->inner[1], zl}, {to[k][0], to[k][1], zl}};
			SegChain (&c->b->spines, pts, 3);
		}
	}
}

static void MacroTerrace (groomctx_t *c, double (*to)[3])
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0, zA = z0 - 120, zC = z0 + 120;
	const double   rough = c->P->rough;
	// three chambers, each floor and roof a step higher, overlapping so the lower floor always wins the overlap
	MAir (c, -0.52 * rx, 0, zA, z0 + 0.50 * H, 0.44 * rx, 0.80 * ry, 70, 0.04);
	MAir (c, 0, 0, z0, z0 + 0.66 * H, 0.30 * rx, 0.88 * ry, 70, 0);
	MAir (c, 0.52 * rx, 0, zC, z0 + 0.88 * H, 0.44 * rx, 0.78 * ry, 70, -0.05);
	{
		double w[3];
		MW (c, 0.04 * rx, 0, 0, w);
		SetNoisy (Ell (c->prims, 0, w[0], w[1], z0 - 0.06 * H, 0.34 * rx, 0.62 * ry, 0.78 * H, n->theta), z0, 14 * rough, 16 * rough, 60);
	}
	// two wide ramps on opposite sides, so the climb switches across the room
	const double cut1 = -0.06 * rx, cut2 = 0.30 * rx, v1 = 0.42 * ry, v2 = -0.42 * ry, rw = Mind (110, 0.2 * ry);
	double		 b1[3], t1[3], b2[3], t2[3];
	MRampTo (c, cut1, v1, zA, 0.22, 120, rw, 60, b1, t1);
	MRampTo (c, cut2, v2, z0, -0.22, 120, rw, 60, b2, t2);
	double A0[3], B0[3], C0[3], e1[3], e2[3];
	MW (c, -0.62 * rx, 0, zA, A0);
	MW (c, 0, 0, z0, B0);
	MW (c, 0.62 * rx, 0, zC, C0);
	{
		const double ang1 = n->theta + 0.22, ang2 = n->theta - 0.22;
		e1[0] = t1[0] + GCos (ang1) * 40, e1[1] = t1[1] + GSin (ang1) * 40, e1[2] = z0;
		e2[0] = t2[0] + GCos (ang2) * 40, e2[1] = t2[1] + GSin (ang2) * 40, e2[2] = zC;
	}
	MSegW (c, A0, b1);
	MSegW (c, b1, t1);
	MSegW (c, t1, e1);
	MSegW (c, e1, B0);
	MSegW (c, B0, b2);
	MSegW (c, b2, t2);
	MSegW (c, t2, e2);
	MSegW (c, e2, C0);
	// round 5: a fourth, high balcony off the high chamber's flank, climbed by a ramp from its floor, and rock benches that jut
	// into the step drops at half height
	{
		double foot[3], top[3], end[3];
		const double w = Mind (74, 0.2 * ry);
		for (int i = 0; i < 2; ++i)
		{
			const int sd = i ? -1 : 1;
			if (MStrip (c, 0.70 * rx, -sd * 0.15 * ry, zC, sd * G_PI / 2, 84, w, Maxd (60.0, 0.78 * ry - 165), true, foot, top, end))
			{
				MSegW (c, C0, foot);
				break;
			}
		}
		const double bw2 = Mind (70, 0.14 * ry);
		MStrip (c, cut1 - 150, 0.68 * ry, zA, 0, 60, bw2, 40, false, foot, top, end);
		MStrip (c, cut2 - 150, -0.68 * ry, z0, 0, 60, bw2, 40, false, foot, top, end);
	}
	MCore (c, 0, 0, z0);
	Spot (c->b, B0[0], B0[1], z0);
	for (int k = 0; k < n->nportals; ++k)
		memcpy (to[k], n->portals[k].lvl < 0 ? A0 : n->portals[k].lvl > 0 ? C0 : B0, sizeof (double) * 3);
	MPortals (c, (const double (*)[3])to);
	if (c->P->decor) // fin clusters along the step lips
	{
		const double lips[6][2] = {{cut1 + 90, -0.6}, {cut1 + 90, 0.8}, {cut1 + 90, -0.8}, {cut2 - 90, 0.6}, {cut2 - 90, -0.8}, {cut2 - 90, 0.8}};
		int					placed = 0;
		for (int i = 0; i < 6 && placed < 4; ++i)
		{
			double w[3];
			MW (c, lips[i][0], lips[i][1] * ry, z0, w);
			if (MFree (c, w[0], w[1], z0, 110))
				LabFins (c->prims, w[0], w[1], z0, n->theta + 1.4 + 0.5 * i, 90 + 22 * (i % 3)), ++placed;
		}
		// basalt buttresses on the step lips and staggered eaves over the two transitions, so the drop is framed
		const double lipu[4] = {-0.13 * rx, -0.13 * rx, 0.33 * rx, 0.33 * rx}, lipv[4] = {0.68 * ry, -0.18 * ry, 0.62 * ry, -0.68 * ry};
		const double lipz[4] = {zA, zA, z0, z0};
		for (int i = 0; i < 4; ++i)
		{
			double w[3];
			MW (c, lipu[i], lipv[i], 0, w);
			if (MFree (c, w[0], w[1], lipz[i], 96) && MFree (c, w[0], w[1], lipz[i] + 120, 96))
				MOutcrop (c, w[0], w[1], lipz[i], 52 + 6 * i, 70, 130 + 24 * (i & 1), n->theta + 0.3 * (i - 1.5), 0.16 * (i & 1 ? 1 : -1));
		}
		const double eu[4] = {-0.20 * rx, -0.20 * rx, 0.19 * rx, 0.19 * rx}, ev[4] = {0.56 * ry, -0.5 * ry, 0.5 * ry, -0.58 * ry};
		for (int i = 0; i < 4; ++i)
		{
			double w[3];
			MW (c, eu[i], ev[i], 0, w);
			if (MFree (c, w[0], w[1], z0, 60))
				MCurtain (c, w[0], w[1], z0 + 0.66 * H, 160 + 30 * (i & 1), z0 + 160, n->theta + 0.4 * i, 34, i & 1 ? SubRib (n) : M_CREVASSE);
		}
	}
}

static void MacroCathedral (groomctx_t *c, double (*to)[3])
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0, rough = c->P->rough;
	const double   zs = z0 + 0.46 * H, hvw = 0.84 * ry, a = hvw / 1.4142135623730951, peak = zs + hvw;
	// tall skewed vault: straight shoulders under a pitched roof ridge (a box rolled to a diamond)
	MAir (c, 0, 0, z0, zs, 0.95 * rx, hvw, 60, 0.05);
	{
		double w[3];
		MW (c, 0, 0, 0, w);
		gprim_t *q = Box (c->prims, 0, w[0], w[1], zs, 0.93 * rx, a - 30, a - 30, n->theta + 0.05, 0.05, G_PI / 4);
		q->r = 30;
		MGrow (q, 30);
		SetNoisy (q, z0, 14 * rough, 16 * rough, 50);
	}
	// recessed bays along the far wall
	for (int i = -1; i <= 1; ++i)
	{
		double		 w[3];
		const double h = 0.34 * H;
		MW (c, 0.36 * i * rx, -hvw * 0.98, 0, w);
		SetNoisy (Ell (c->prims, 0, w[0], w[1], z0 - 0.1 * h, Mind (0.11 * rx, 260), 0.2 * ry, 1.1 * h, n->theta), z0, 14 * rough, 16 * rough, 50);
	}
	// Broad nave terraces (round 5): a mid bench and an upper gallery on staggered sides, and an apse dais at one end. Each is a ramp
	// then a long flat deck, placed where no doorway or walkway runs. Core first, so the walkways know where they join.
	double core[3];
	MW (c, 0, 0, z0, core);
	{
		const double w = Mind (110, 0.2 * ry), wd = Mind (150, 0.28 * ry);
		double		 foot[3], top[3], end[3];
		const int	 sd[4] = {1, -1, 1, -1}, dr[4] = {1, -1, -1, 1};
		int			 mid_side = 0;
		for (int i = 0; i < 4; ++i) // mid bench z0 + 68
			if (MStrip (c, -dr[i] * 0.72 * rx, sd[i] * 0.58 * ry, z0, dr[i] > 0 ? 0 : G_PI, 68, w, 0.42 * rx, true, foot, top, end))
			{
				MSegW (c, core, foot);
				mid_side = sd[i];
				break;
			}
		for (int i = 0; i < 4; ++i) // upper gallery z0 + 136, opposite side first
		{
			const int j = (i + 1) % 4, side = mid_side ? -mid_side : sd[j]; // the other flank
			const int dd = dr[j] * (i & 1 ? 1 : -1);
			if (MStrip (c, -dd * 0.66 * rx, side * 0.58 * ry, z0, dd > 0 ? 0 : G_PI, 136, w, 0.34 * rx, true, foot, top, end))
			{
				MSegW (c, core, foot);
				break;
			}
		}
		for (int i = 0; i < 2; ++i) // apse dais z0 + 56
		{
			const int e = i ? -1 : 1;
			if (MStrip (c, e * 0.5 * rx, 0, z0, e > 0 ? 0 : G_PI, 56, wd, Maxd (120.0, 0.36 * rx - 110), true, foot, top, end))
			{
				MSegW (c, core, foot);
				break;
			}
		}
	}
	MCore (c, 0, 0, z0);
	Spot (c->b, core[0], core[1], z0);
	for (int k = 0; k < n->nportals; ++k)
		memcpy (to[k], core, sizeof (double) * 3);
	MPortals (c, (const double (*)[3])to);
	if (c->P->decor) // rib arches: piers up the walls, meeting overhead
	{
		const double rr = Mind (60, 0.095 * ry);
		for (int i = 0; i < 4; ++i)
		{
			const double u = (i < 2 ? -1 : 1) * (i & 1 ? 0.18 : 0.52) * rx;
			for (int s = -1; s <= 1; s += 2)
			{
				double p0[3], p1[3], p2[3];
				MW (c, u, s * 0.78 * ry, z0 - 20, p0);
				if (!PortalClear (n, p0[0], p0[1], rr + 60))
					continue;
				MW (c, u, s * 0.76 * ry, zs, p1);
				MW (c, u, 0, peak - 60, p2);
				Clear (Cone (c->prims, 1, p0, p1, rr * 1.25, rr * 0.95), M_BASALT, 6, false);
				Clear (Cone (c->prims, 1, p1, p2, rr * 0.95, rr * 0.75), SubRib (n), 6, false);
			}
		}
		// asymmetric basalt spurs break the long central sightline; curtains hang from the ridge
		const double spu[3] = {-0.34 * rx, 0.12 * rx, 0.5 * rx}, spv[3] = {0.3 * ry, -0.34 * ry, 0.24 * ry};
		for (int i = 0; i < 3; ++i)
		{
			double w[3];
			MW (c, spu[i], spv[i], 0, w);
			if (MFree (c, w[0], w[1], z0, 110) && MFree (c, w[0], w[1], z0 + 128, 110))
				MOutcrop (c, w[0], w[1], z0, 58 + 8 * i, 44 + 6 * i, 150 + 40 * i, n->theta + 0.5 + 0.7 * i, 0.2 * (i & 1 ? 1 : -1));
		}
		const double cu[4] = {-0.6 * rx, -0.25 * rx, 0.15 * rx, 0.5 * rx}, cv[4] = {0.1 * ry, -0.16 * ry, 0.06 * ry, -0.1 * ry};
		for (int i = 0; i < 4; ++i)
		{
			double w[3];
			MW (c, cu[i], cv[i], 0, w);
			if (MFree (c, w[0], w[1], z0, 70))
				MCurtain (c, w[0], w[1], peak - 56 - fabs (cv[i]), 140 + 25 * i, z0 + 150, n->theta + 0.3 * i, 36, i & 1 ? SubRib (n) == M_BASALT ? M_CLEARICE : SubRib (n) : M_CREVASSE);
		}
	}
}

static void MacroWell (groomctx_t *c, double (*to)[3])
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0, rough = c->P->rough;
	const double   Rw = 0.95 * Mind (rx, ry), rs = Mind (0.75 * Rw, Maxd (0.55 * Rw, 330)), rim = 0.93 * Rw, rring = (rs + rim) / 2;
	const double   sump_drop = Mind (160.0, Maxd (112.0, (rs - 96.0) * TAN27)), zs = z0 - sump_drop;
	// rim hall: a vertical-walled drum under a dome and a moulin throat
	SetNoisy (Cyl (c->prims, 0, n->x, n->y, z0 + 0.275 * H, Rw, 0.275 * H), z0, 14 * rough, 16 * rough, 40);
	Noisy (Ell (c->prims, 0, n->x, n->y, z0 + 0.5 * H, 0.82 * Rw, 0.82 * Rw, 0.45 * H, n->theta), 14 * rough, 0, 40, 1, 1);
	{
		const double a[3] = {n->x, n->y, z0 + 0.7 * H}, b[3] = {n->x + 20, n->y - 14, z0 + 0.96 * H};
		Noisy (Cone (c->prims, 0, a, b, 0.14 * Rw, 0.09 * Rw), 14 * rough, 0, 40, 1, 1);
	}
	// the sump
	SetNoisy (Cyl (c->prims, 0, n->x, n->y, zs + sump_drop / 2 + 12, rs, sump_drop / 2 + 12), zs, 14 * rough, 8 * rough, 40);
	// two opposing ramps climb the sump wall to the rim
	const double a_r = Rr (c->R, 0, G_PI), Lr = (sump_drop + 8.0) / TAN27, rw = 120;
	double		 tops[2][3], bases[2][3];
	for (int i = 0; i < 2; ++i)
	{
		const double ang = n->theta + a_r + i * G_PI, dx = GCos (ang), dy = GSin (ang);
		const double o[3] = {n->x + dx * (rs - Lr), n->y + dy * (rs - Lr), zs - 8};
		gprim_t		 q = WedgeMake (o[0], o[1], zs - 8, dx, dy, Lr, sump_drop + 8.0, rw, 96);
		q.structural = true;
		PrimPush (c->prims, &q);
		bases[i][0] = o[0], bases[i][1] = o[1], bases[i][2] = zs;
		tops[i][0] = n->x + dx * (rs + 16), tops[i][1] = n->y + dy * (rs + 16), tops[i][2] = z0; // overlap onto the rim
	}
	// rim walkway: a ring of spines
	enum { RING = 16 };
	// round 5: a raised overlook deck (z0 + 104) in the widest stretch of the rim free of doorways and sump ramps, climbed by an
	// arc ramp at each end. The ring walks over it instead of under it.
	const double ztop = z0 + 104, rin_o = rs + 36, rout_o = Rw + 30, rm_o = (rin_o + rout_o) / 2;
	const double ramp_a = (ztop - z0) / (TAN27 * rin_o);
	bool		 win = false;
	double		 aw = 0, span_o = 0;
	{
		double ob[GMAX_PORTALS + 2][2];
		int	   no = 0;
		for (int k = 0; k < n->nportals; ++k)
			ob[no][0] = Wrap (n->portals[k].phi), ob[no++][1] = 0.45;
		for (int i = 0; i < 2; ++i)
			ob[no][0] = Wrap (n->theta + a_r + i * G_PI), ob[no++][1] = 0.5;
		for (int i = 1; i < no; ++i)
			for (int j = i; j > 0 && ob[j - 1][0] > ob[j][0]; --j)
			{
				const double t0 = ob[j][0], t1 = ob[j][1];
				ob[j][0] = ob[j - 1][0], ob[j][1] = ob[j - 1][1], ob[j - 1][0] = t0, ob[j - 1][1] = t1;
			}
		double best = 0, mid_a = 0;
		for (int i = 0; i < no; ++i)
		{
			const int	 j = (i + 1) % no;
			const double lo = ob[i][0] + ob[i][1], hi = ob[j][0] - ob[j][1] + (j == 0 ? G_TAU : 0.0);
			if (hi - lo > best)
				best = hi - lo, mid_a = (lo + hi) / 2;
		}
		const double need = 2 * ramp_a + 0.6;
		if (best >= need)
		{
			span_o = Mind (1.75, best - 2 * ramp_a);
			aw = mid_a - (2 * ramp_a + span_o) / 2;
			win = true;
		}
	}
	double ringp[RING + 8][3];
	int	   nring = 0;
	if (!win)
	{
		for (int i = 0; i <= RING; ++i)
		{
			const double a = i * G_TAU / RING;
			ringp[nring][0] = n->x + GCos (a) * rring, ringp[nring][1] = n->y + GSin (a) * rring, ringp[nring++][2] = z0;
		}
	}
	else
	{
		const double tot = 2 * ramp_a + span_o, ae = aw + tot;
		const int	 steps = (int)ceil ((G_TAU - tot) / (G_TAU / RING));
		for (int i = 0; i <= steps; ++i)
		{
			const double a = ae + (G_TAU - tot) * i / steps;
			ringp[nring][0] = n->x + GCos (a) * rring, ringp[nring][1] = n->y + GSin (a) * rring, ringp[nring++][2] = z0;
		}
		const double wa[3] = {aw + ramp_a, aw + ramp_a + span_o, ae};
		const double wz[3] = {ztop, ztop, z0};
		for (int i = 0; i < 3; ++i)
			ringp[nring][0] = n->x + GCos (wa[i]) * rring, ringp[nring][1] = n->y + GSin (wa[i]) * rring, ringp[nring++][2] = wz[i];
		gprim_t *q;
		q = Arc (c->prims, 2, n->x, n->y, rin_o, rout_o, aw, ramp_a, z0, ztop, z0 - 40, z0 - 40);
		q->structural = true;
		q = Arc (c->prims, 2, n->x, n->y, rin_o, rout_o, aw + ramp_a, span_o, ztop, ztop, z0 - 40, z0 - 40);
		q->structural = true;
		q = Arc (c->prims, 2, n->x, n->y, rin_o, rout_o, aw + ramp_a + span_o, ramp_a, ztop, z0, z0 - 40, z0 - 40);
		q->structural = true;
		MKeepArc (c, n->x, n->y, rm_o, aw, tot, (rout_o - rin_o) / 2 + 10);
	}
	SegChain (&c->b->spines, (const double (*)[3])ringp, nring);
	double core[3] = {n->x, n->y, zs};
	if (c->P->macro_mode > 0)
	{
		// a mid-sump crescent terrace (round 5): flat at half the drop, ~170 degrees across one side of the bowl, stepping down to the
		// sump floor at both ends. Where it overlaps a sump ramp the higher ramp wins.
		const double zm = z0 - sump_drop * 0.48, rin_c = Maxd (rs - 150, 0.45 * rs), rm_c = (rin_c + rs) / 2, span_c = 2.97, arc_end = 0.7;
		const double a_s = n->theta + a_r + G_PI / 2 - span_c / 2;
		gprim_t		*q;
		q = Arc (c->prims, 2, n->x, n->y, rin_c, rs + 14, a_s, arc_end, zs, zm, zs - 40, zs - 40);
		q->structural = true;
		q = Arc (c->prims, 2, n->x, n->y, rin_c, rs + 14, a_s + arc_end, span_c - 2 * arc_end, zm, zm, zs - 40, zs - 40);
		q->structural = true;
		q = Arc (c->prims, 2, n->x, n->y, rin_c, rs + 14, a_s + span_c - arc_end, arc_end, zm, zs, zs - 40, zs - 40);
		q->structural = true;
		const double pa[5] = {0, arc_end, span_c / 2, span_c - arc_end, span_c};
		const double pz[5] = {zs, zm, zm, zm, zs};
		double		 prev[3] = {n->x + GCos (a_s) * rm_c, n->y + GSin (a_s) * rm_c, zs};
		SegPush (&c->b->spines, core, prev);
		for (int i = 1; i < 5; ++i)
		{
			const double pt[3] = {n->x + GCos (a_s + pa[i]) * rm_c, n->y + GSin (a_s + pa[i]) * rm_c, pz[i]};
			SegPush (&c->b->spines, prev, pt);
			memcpy (prev, pt, sizeof (pt));
		}
		SegPush (&c->b->spines, prev, core);
		MKeepArc (c, n->x, n->y, rm_c, a_s, span_c, (rs - rin_c) / 2 + 10);
	}
	for (int i = 0; i < 2; ++i)
	{
		const double ang = n->theta + a_r + i * G_PI;
		const double rp[3] = {n->x + GCos (ang) * rring, n->y + GSin (ang) * rring, z0};
		SegPush (&c->b->spines, rp, tops[i]);
		SegPush (&c->b->spines, tops[i], bases[i]); // exactly the wedge's line, so the walkway never cuts into it
		SegPush (&c->b->spines, bases[i], core);
	}
	memcpy (c->b->core, core, sizeof (core));
	memcpy (c->b->anchor, core, sizeof (core));
	Spot (c->b, core[0], core[1], zs);
	for (int k = 0; k < n->nportals; ++k)
		to[k][0] = n->x + GCos (n->portals[k].phi) * rring, to[k][1] = n->y + GSin (n->portals[k].phi) * rring, to[k][2] = z0;
	MPortals (c, (const double (*)[3])to);
	if (c->P->decor) // fractured megaliths canted round the lip
		for (int i = 0; i < 4; ++i)
		{
			const double ang = n->theta + a_r + G_PI / 2 + i * G_PI / 2 + Rr (c->R, -0.25, 0.25);
			const double x = n->x + GCos (ang) * (rs + 70), y = n->y + GSin (ang) * (rs + 70);
			const double hx = Rr (c->R, 62, 90), hy = Rr (c->R, 32, 44), hz = Rr (c->R, 110, 155);
			if (!MFree (c, x, y, z0, 120))
				continue;
			gprim_t *q = Box (c->prims, 1, x, y, z0 + hz * 0.55, hx, hy, hz, ang + G_PI / 2, 0, 0.35 * (i & 1 ? 1 : -1));
			q->mat = M_BASALT, q->k = 8, q->r = 4, q->decor = true;
			Spot (c->b, x, y, z0);
		}
	if (c->P->decor) // a ring of icicle curtains under the dome and its moulin throat
		for (int i = 0; i < 6; ++i)
		{
			const double a = n->theta + 0.4 + i * G_TAU / 6, rho = (i & 1 ? 0.36 : 0.5) * Rw;
			const double x = n->x + GCos (a) * rho, y = n->y + GSin (a) * rho;
			const double dome = z0 + 0.5 * H + 0.45 * H * sqrt (Maxd (0.0, 1 - Sq (rho / (0.82 * Rw))));
			MCurtain (c, x, y, dome - 24, 150 + 16 * (i % 3) * 5, z0 + 150, a + 1.2, 34, i & 1 ? SubRib (n) == M_BASALT ? M_CLEARICE : SubRib (n) : M_CREVASSE);
		}
}

static void MacroChasm (groomctx_t *c, double (*to)[3])
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0, rough = c->P->rough, ut = 0.27 * rx;
	const double   drop = Mind (168.0, Maxd (96.0, (2 * ut - 110) * TAN27)), zt = z0 - drop;
	// chamfered hall under a vault lobe, a trench down its middle that stops short of the side walls (the shoulders
	// keep the whole rim walkable, so no doorway ever opens over the drop)
	MAir (c, 0, 0, z0, z0 + 0.62 * H, 0.94 * rx, 0.85 * ry, 48, 0);
	{
		double		 w[3];
		const double h = 0.9 * H;
		MW (c, 0, 0, 0, w);
		SetNoisy (Ell (c->prims, 0, w[0], w[1], z0 - 0.1 * h, 0.78 * rx, 0.70 * ry, 1.1 * h, n->theta), z0, 14 * rough, 16 * rough, 60);
	}
	MAir (c, 0, 0, zt, z0 + 30, ut, 0.62 * ry, 30, 0);
	// natural bridge, diagonal across the trench, with a lens-shaped belly
	const double W0[2] = {-ut - 56, -0.22 * ry}, E0[2] = {ut + 56, 0.22 * ry};
	const double bl = Hyp2 (E0[0] - W0[0], E0[1] - W0[1]), ba = GAtan2 (E0[1] - W0[1], E0[0] - W0[0]);
	{
		double w[3];
		MW (c, 0, 0, 0, w);
		gprim_t *deck = Box (c->prims, 2, w[0], w[1], z0 + 24, bl / 2, 68, 24, n->theta + ba, 0, 0);
		deck->mat = M_FILL, deck->structural = true;
		// a dark basalt dike under the deck, bedrock that cannot be dug out from under the bridge
		gprim_t *belly = Ell (c->prims, 2, w[0], w[1], z0 + 2, bl / 2, 86, 56, n->theta + ba);
		belly->mat = M_BASALT, belly->structural = true;
	}
	double wb[3], wt[3], eb[3], et[3];
	MRampTo (c, W0[0], W0[1], z0, ba, 48, 68, 0, wb, wt);
	MRampTo (c, E0[0], E0[1], z0, ba + G_PI, 48, 68, 0, eb, et);
	// switchback ramps down into the trench from opposite banks
	const double vr = 0.34 * ry, rw = Mind (100, 0.1 * ry);
	double		 tb1[3], tt1[3], tb2[3], tt2[3];
	MRampTo (c, -ut, vr, zt, G_PI, drop, rw, 30, tb1, tt1);
	MRampTo (c, ut, -vr, zt, 0, drop, rw, 30, tb2, tt2);
	// walkways: a loop round the trench on the banks and shoulders, the bridge across it, the trench floor under it
	const double ub = 0.62 * rx, vs = 0.74 * ry;
	double		 P0[3], P1[3], P2[3], P3[3], bw[3], be[3], mid[3];
	MW (c, -ub, -vs, z0, P0);
	MW (c, ub, -vs, z0, P1);
	MW (c, ub, vs, z0, P2);
	MW (c, -ub, vs, z0, P3);
	MW (c, -ub, 0, z0, bw);
	MW (c, ub, 0, z0, be);
	MW (c, 0, 0, zt, mid);
	MSegW (c, P0, P1);
	MSegW (c, P1, be);
	MSegW (c, be, P2);
	MSegW (c, P2, P3);
	MSegW (c, P3, bw);
	MSegW (c, bw, P0);
	MSegW (c, bw, wb);
	MSegW (c, wb, wt);
	MSegW (c, wt, et);
	MSegW (c, et, eb);
	MSegW (c, eb, be);
	MSegW (c, bw, tt1);
	MSegW (c, tt1, tb1);
	MSegW (c, tb1, mid);
	MSegW (c, mid, tb2);
	MSegW (c, tb2, tt2);
	MSegW (c, tt2, be);
	// round 5: the trench walls step down. A stair of two ramps and a half-height bench climbs each wall, in opposite directions, and
	// one bank carries a raised overlook ledge
	{
		const double zb = z0 - 0.48 * drop, h1 = zb - zt, h2 = z0 - zb, wwid = 50;
		for (int sg = -1; sg <= 1; sg += 2)
		{
			const double uc = sg * (ut - 40), v0 = -sg * (0.62 * ry - 34), a = sg * G_PI / 2, L1 = h1 / TAN27 + 70;
			double		 f1[3], t1[3], f2[3], t2[3];
			MRamp (c, uc, v0, zt, a, h1, wwid, 70, f1, t1);
			MRamp (c, uc, v0 + sg * L1, zb, a, h2, wwid, 0, f2, t2);
			double bench[3], join[3];
			MW (c, uc, v0 + sg * L1, zb, bench);
			MW (c, ub * sg, v0 + sg * (L1 + h2 / TAN27), z0, join);
			MSegW (c, mid, f1);
			MSegW (c, f1, t1);
			MSegW (c, t1, bench);
			MSegW (c, bench, t2);
			MSegW (c, t2, join);
			double ju[3];
			MW (c, ub * sg, 0, z0, ju);
			MSegW (c, join, ju);
			double wp[3];
			for (int i = 0; i <= 6; ++i)
			{
				MW (c, uc, v0 + sg * (L1 + h2 / TAN27) * i / 6.0, 0, wp);
				MKeep (c, wp[0], wp[1], wwid + 30);
			}
		}
		double foot[3], top[3], end[3];
		const double lw = 62;
		for (int i = 0; i < 4; ++i)
		{
			const int sg = i & 1 ? -1 : 1, tv = i < 2 ? 1 : -1;
			if (MStrip (c, sg * 0.70 * rx, -tv * 0.5 * ry, z0, tv * G_PI / 2, 84, lw, Maxd (80.0, 1.2 * ry - 165 - 40), true, foot, top, end))
			{
				double jp[3];
				MW (c, ub * sg, -tv * 0.5 * ry, z0, jp);
				MSegW (c, jp, foot);
				MSegW (c, jp, sg > 0 ? be : bw);
				break;
			}
		}
	}
	MCore (c, -ub, 0, z0);
	Spot (c->b, bw[0], bw[1], z0);
	// portals meet the nearest point of the rim loop
	for (int k = 0; k < n->nportals; ++k)
	{
		double u, v, best = 1e18, q[2] = {0, 0};
		ToLocal (n, n->portals[k].inner[0], n->portals[k].inner[1], &u, &v);
		const double sg[4][4] = {{-ub, -vs, ub, -vs}, {ub, -vs, ub, vs}, {ub, vs, -ub, vs}, {-ub, vs, -ub, -vs}};
		for (int s = 0; s < 4; ++s)
		{
			double r[2];
			MNearest (u, v, sg[s][0], sg[s][1], sg[s][2], sg[s][3], r);
			const double d = Hyp2 (r[0] - u, r[1] - v);
			if (d < best)
				best = d, q[0] = r[0], q[1] = r[1];
		}
		MW (c, q[0], q[1], z0, to[k]);
	}
	MPortals (c, (const double (*)[3])to);
	if (c->P->decor)
	{
		// rock abutment piers where the bridge meets each rim, cliff buttresses jutting from the side walls,
		// icicle curtains from the vault
		for (int s = -1; s <= 1; s += 2)
		{
			double w[3];
			MW (c, s * (ut - 36), s * 0.22 * ry * (ut - 36) / (ut + 56), 0, w);
			if (MFree (c, w[0], w[1], zt, 64))
			{
				const double hz = (z0 + 34 - zt) / 2;
				gprim_t		*q = Box (c->prims, 1, w[0], w[1], zt + hz - 10, 54, 82, hz + 10, n->theta + ba, 0, 0);
				q->mat = M_BASALT, q->k = 8, q->r = 6, q->decor = true;
			}
		}
		const double bu[4] = {-0.45 * rx, 0.4 * rx, 0.1 * rx, -0.2 * rx}, bv[4] = {0.8 * ry, -0.8 * ry, 0.81 * ry, -0.81 * ry};
		for (int i = 0; i < 4; ++i)
		{
			double w[3];
			MW (c, bu[i], bv[i], 0, w);
			if (MFree (c, w[0], w[1], z0, 40))
				MOutcrop (c, w[0], w[1], z0, 40 + 8 * (i & 1), 56, 140 + 30 * i, n->theta + (bv[i] > 0 ? G_PI / 2 : -G_PI / 2) + 0.2 * (i - 1.5), 0.18 * (bv[i] > 0 ? 1 : -1));
		}
		const double vu[4] = {-0.5 * rx, -0.1 * rx, 0.25 * rx, 0.6 * rx}, vv[4] = {0.4 * ry, -0.4 * ry, 0.3 * ry, -0.35 * ry};
		for (int i = 0; i < 4; ++i)
		{
			double w[3];
			MW (c, vu[i], vv[i], 0, w);
			const double uu = vu[i], vq = vv[i];
			const double ell = z0 - 0.1 * 0.9 * H + 1.1 * 0.9 * H * sqrt (Maxd (0.0, 1 - Sq (uu / (0.78 * rx)) - Sq (vq / (0.70 * ry))));
			const double roof = Maxd (z0 + 0.62 * H, ell);
			MCurtain (c, w[0], w[1], roof - 24, 150 + 25 * i, z0 + 150, n->theta + 0.5 * i, 34, i & 1 ? M_CREVASSE : SubRib (n) == M_BASALT ? M_CLEARICE : SubRib (n));
		}
	}
}

static void MacroShaft (groomctx_t *c, double (*to)[3])
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0, rough = c->P->rough, zf = z0 - 80;
	const double   Rs = 0.9 * Mind (rx, ry), zc = z0 + 0.5 * H;
	// vertical funnel under a flaring chimney
	{
		const double a[3] = {n->x, n->y, zf}, b[3] = {n->x, n->y, zc};
		SetNoisy (Cone (c->prims, 0, a, b, Rs, 0.92 * Rs), zf, 14 * rough, 6 * rough, 40);
		const double a2[3] = {n->x, n->y, zc}, b2[3] = {n->x + 25, n->y - 20, z0 + 0.96 * H};
		gprim_t *flare = Cone (c->prims, 0, a2, b2, 0.92 * Rs, 0.40 * Rs);
		if (c->P->roomy) // a wide shaft: the cone's round end would bulge out through the floor
			SetNoisy (flare, zf, 14 * rough, 6 * rough, 40);
		else
			Noisy (flare, 14 * rough, 0, 40, 1, 1);
	}
	// the upper portal's heading fixes where the spiral lands
	double land = n->theta + G_PI / 2;
	for (int k = 0; k < n->nportals; ++k)
		if (!n->portals[k].arrival && n->portals[k].lvl > 0)
			land = n->portals[k].phi;
	const double span = 240 * (G_PI / 180), a0 = land - 0.5 - span;
	const double rring = Maxd (0.36 * Rs, 230), rin = Maxd (0.58 * Rs, rring + 70), rout = Rs, rm = (rin + rout) / 2;
	const double zt = z0 + 176;
	// spiral ledge round the wall, then a flat landing under the upper doorway
	Arc (c->prims, 2, n->x, n->y, rin, rout, a0, span, zf, zt, zf - 36, zt - 36)->structural = true;
	Arc (c->prims, 2, n->x, n->y, rin, rout, a0 + span, 1.0, zt, zt, zt - 36, zt - 36)->structural = true;
	// split spire: two leaning halves with a wide passable cleft between them
	{
		const double d = Maxd (0.24 * Rs, 165), r = Mind (0.055 * Rs, 42);
		for (int s = -1; s <= 1; s += 2)
		{
			double a[3], b[3];
			MW (c, s * d, 0, zf - 20, a);
			MW (c, s * (d + 55), 0, z0 + 0.55 * H, b);
			// chunky basalt roots, then sharp blades above them
			double m[3] = {a[0] + (b[0] - a[0]) * 0.22, a[1] + (b[1] - a[1]) * 0.22, a[2] + (b[2] - a[2]) * 0.22};
			Clear (Cone (c->prims, 1, a, m, r * 1.35, r * 1.2), M_BASALT, 12, false);
			m[2] -= 40;
			Clear (Cone (c->prims, 1, m, b, r * 1.25, r * 0.5), M_CREVASSE, 12, false);
		}
	}
	// walkways: a ring round the spire with a spoke through its cleft, the spiral, the landing
	enum { RING = 12, STEP = 12 };
	double ring[RING][3];
	for (int i = 0; i < RING; ++i)
	{
		const double a = i * G_TAU / RING;
		ring[i][0] = n->x + GCos (a) * rring, ring[i][1] = n->y + GSin (a) * rring, ring[i][2] = zf;
	}
	for (int i = 0; i < RING; ++i)
		SegPush (&c->b->spines, ring[i], ring[(i + 1) % RING]);
	{
		double p0[3], p1[3], core[3];
		MW (c, 0, -rring, zf, p0);
		MW (c, 0, rring, zf, p1);
		MW (c, 0, 0, zf, core);
		SegPush (&c->b->spines, p0, core);
		SegPush (&c->b->spines, core, p1);
	}
	MCore (c, 0, 0, zf);
	double prev[3] = {n->x + GCos (a0) * rring, n->y + GSin (a0) * rring, zf}, tip[3];
	for (int i = 0; i <= STEP; ++i)
	{
		const double t = (double)i / STEP, a = a0 + span * t, z = zf + (zt - zf) * t;
		const double pt[3] = {n->x + GCos (a) * rm, n->y + GSin (a) * rm, z};
		SegPush (&c->b->spines, prev, pt);
		memcpy (prev, pt, sizeof (pt));
	}
	{
		const double a = land, pt[3] = {n->x + GCos (a) * rm, n->y + GSin (a) * rm, zt};
		SegPush (&c->b->spines, prev, pt);
		memcpy (tip, pt, sizeof (pt));
	}
	// round 5: two cantilevered terrace landings stick inward from the spiral's inner edge, level with the spiral where they leave it
	{
		const double bl = Maxd (0.24 * Rs, 165) + 27, hits = 29 + 40;
		for (int li = 0; li < 2; ++li)
		{
			const double zl = zf + (li ? 168 : 84), t = (zl - zf) / (zt - zf), at = a0 + span * t, half_a = 0.34;
			const double rin_l = Maxd (Rs * (1 - (li ? 0.40 : 0.52)), 0.38 * Rs), r_in_sp = rin + 25;
			bool		 ok = rin_l < rin - 50;
			for (int sx = -1; sx <= 1 && ok; sx += 2) // clear of the split spire's blades (on the room's long axis)
				for (int ai = 0; ai <= 4 && ok; ++ai)
					for (int ri = 0; ri <= 2 && ok; ++ri)
					{
						const double aa = at - half_a + 2 * half_a * ai / 4, rr2 = rin_l + (r_in_sp - rin_l) * ri / 2;
						double		 uu, vv;
						ToLocal (n, n->x + GCos (aa) * rr2, n->y + GSin (aa) * rr2, &uu, &vv);
						ok = Hyp2 (uu - sx * bl, vv) > hits;
					}
			if (!ok)
				continue;
			gprim_t *q = Arc (c->prims, 2, n->x, n->y, rin_l, r_in_sp, at - half_a, 2 * half_a, zl, zl, zl - 28, zl - 28);
			q->structural = true;
			const double sp[3] = {n->x + GCos (at) * rm, n->y + GSin (at) * rm, zl}, lp[3] = {n->x + GCos (at) * (rin_l + r_in_sp) / 2, n->y + GSin (at) * (rin_l + r_in_sp) / 2, zl};
			SegPush (&c->b->spines, sp, lp);
			MKeepArc (c, n->x, n->y, (rin_l + r_in_sp) / 2, at - half_a, 2 * half_a, (r_in_sp - rin_l) / 2 + 10);
		}
	}
	Spot (c->b, tip[0], tip[1], zt);
	Spot (c->b, c->b->core[0], c->b->core[1], zf);
	for (int k = 0; k < n->nportals; ++k)
	{
		if (!n->portals[k].arrival && n->portals[k].lvl > 0)
			memcpy (to[k], tip, sizeof (tip));
		else
			to[k][0] = n->x + GCos (n->portals[k].phi) * rring, to[k][1] = n->y + GSin (n->portals[k].phi) * rring, to[k][2] = zf;
	}
	MPortals (c, (const double (*)[3])to);
	if (c->P->decor)
	{
		// buttresses in the stretch of wall the spiral leaves free, icicles under the flare
		for (int i = 0; i < 3; ++i)
		{
			const double a = a0 + span + 1.0 + 0.2 + 0.25 * i, x = n->x + GCos (a) * Rs * 0.98, y = n->y + GSin (a) * Rs * 0.98;
			const double top[3] = {n->x + GCos (a) * Rs * 0.86, n->y + GSin (a) * Rs * 0.86, z0 + 0.32 * H}, base[3] = {x, y, zf - 40};
			if (a < a0 + G_TAU - 0.15 && MFree (c, top[0], top[1], zf, 60))
				Clear (Cone (c->prims, 1, base, top, 62, 22), M_CLEARICE, 18, true);
		}
		for (int i = 0; i < 10; ++i)
		{
			const double rho = (i & 1 ? 0.5 : 0.66) * Rs, a = i * G_TAU / 10 + 0.3, ra = 0.92 * Rs, rb = 0.40 * Rs;
			const double zr = zc + (ra - rho) / (ra - rb) * (z0 + 0.96 * H - zc);
			const double top[3] = {n->x + GCos (a) * rho, n->y + GSin (a) * rho, zr - 30};
			// tips stay 140 above the spiral's highest landing
			const double bot[3] = {top[0], top[1], Maxd (zr - 220 - 30 * (i % 3), zt + 140)};
			if (top[2] - bot[2] > 50)
				Clear (Cone (c->prims, 1, top, bot, 26, 4), i & 1 ? M_CREVASSE : M_CLEARICE, 10, true);
		}
	}
}

// Floor and ceiling heights at a local point of a macro room, when the point is open standing ground clear of the room's
// own structure (steps, trench, sump, spiral). The roof is a hair low, so a curtain started from it is rooted in rock.
static bool MSurface (const groomctx_t *c, double u, double v, double *zf, double *zr)
{
	const gnode_t *n = c->n;
	const double   rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0;
	switch (n->macro_kind)
	{
	case MK_TERRACE:
	{
		if (fabs (v) > 0.72 * ry || fabs (u) > 0.9 * rx)
			return false;
		const double ctr[3] = {-0.52, 0, 0.52}, hw[3] = {0.44, 0.30, 0.44}, hr[3] = {0.5, 0.66, 0.88};
		double		 roof = 0;
		for (int i = 0; i < 3; ++i)
			if (fabs (u / rx - ctr[i]) < hw[i] - 0.06)
				roof = Maxd (roof, hr[i]);
		*zf = u < -0.08 * rx ? z0 - 120 : u < 0.30 * rx ? z0 : z0 + 120;
		*zr = z0 + roof * H;
		return roof > 0;
	}
	case MK_CATHEDRAL:
	{
		if (fabs (v) > 0.74 * ry || fabs (u) > 0.88 * rx)
			return false;
		const double zs = z0 + 0.46 * H, peak = zs + 0.84 * ry;
		*zf = z0, *zr = peak - 56 - fabs (v);
		return true;
	}
	case MK_WELL:
	{
		const double Rw = 0.95 * Mind (rx, ry), rs = Mind (0.75 * Rw, Maxd (0.55 * Rw, 330)), rho = Hyp2 (u, v);
		if (rho < rs + 140 || rho > 0.9 * Rw)
			return false;
		*zf = z0, *zr = z0 + 0.55 * H;
		return true;
	}
	case MK_CHASM:
	{
		const double ut = 0.27 * rx;
		if (fabs (u) > 0.88 * rx || fabs (v) > 0.8 * ry || (fabs (u) < ut + 90 && fabs (v) < 0.62 * ry + 90))
			return false;
		const double ell = z0 - 0.09 * H + 0.99 * H * sqrt (Maxd (0.0, 1 - Sq (u / (0.78 * rx)) - Sq (v / (0.70 * ry))));
		*zf = z0, *zr = Maxd (z0 + 0.62 * H, ell) - 24;
		return true;
	}
	default:
		return false;
	}
}

// Sub-biome dressing shared by every macro gallery: hanging curtains and wall outcrops for all, then what the
// room's sub-biome adds. A private stream keyed by room id, so no other draw moves.
static void MacroSubBiomeDress (groomctx_t *c)
{
	const gnode_t *n = c->n;
	if (!c->P->decor || n->macro_kind == MK_SHAFT)
		return;
	grng_t	  D = Rng (Hash32 (c->P->seed, 0x53420000u + (uint32_t)n->id));
	const int sb = n->subbiome;
	const int ncurt = Ri (&D, 2, 4) + (sb == SB_CREVASSE ? 3 : 0);
	const int nrock0 = Ri (&D, 2, 4); // drawn first on every compiler
	const int nrock = nrock0 + (sb == SB_BASALT ? Ri (&D, 4, 6) : sb == SB_AGARTHA ? Ri (&D, 3, 5) : sb == SB_WORKSHOP ? Ri (&D, 3, 4) : 0);
	const int cmat = sb == SB_CREVASSE ? M_CREVASSE : M_CLEARICE;
	int		 placed = 0;
	for (int t = 0; t < 40 && placed < ncurt; ++t)
	{
		const double a = Rr (&D, 0, G_TAU), d = Rr (&D, 0.15, 0.8);
		const double u = GCos (a) * c->rx * d, v = GSin (a) * c->ry * d, drop = Rr (&D, 130, 220), yaw = Rr (&D, 0, G_TAU);
		double		 zf, zr, w[3];
		if (!MSurface (c, u, v, &zf, &zr))
			continue;
		ToWorld (n, u, v, w);
		if (!MFree (c, w[0], w[1], zf, 60) || !MFree (c, w[0], w[1], zf + 128, 60))
			continue;
		MCurtain (c, w[0], w[1], zr, drop, zf + 135, yaw, 34 + 6 * (placed & 1), t & 1 ? cmat : M_CLEARICE);
		++placed;
	}
	placed = 0;
	for (int t = 0; t < 80 && placed < nrock; ++t)
	{
		const double a = Rr (&D, 0, G_TAU), d = Rr (&D, 0.55, 0.92);
		const double u = GCos (a) * c->rx * d, v = GSin (a) * c->ry * d, yaw = a + n->theta + Rr (&D, -0.4, 0.4);
		double		 zf, zr, w[3];
		if (!MSurface (c, u, v, &zf, &zr))
			continue;
		ToWorld (n, u, v, w);
		const double hx = Rr (&D, 44, 70), hy = Rr (&D, 36, 58), ht = Rr (&D, 100, 220);
		if (!MFree (c, w[0], w[1], zf, 100) || !MFree (c, w[0], w[1], zf + 128, 100) || ht > zr - zf - 100)
			continue;
		switch (sb)
		{
		case SB_AGARTHA: // tall, thin, leaning stelae
		{
			const double lean = Rr (&D, 0.26, 0.38), side = Rsign (&D);
			gprim_t		*q = Box (c->prims, 1, w[0], w[1], zf - 20 + (ht * 0.9 + 20) / 2 + 10, 20 + 0.1 * hx, hy, (ht * 0.9 + 20) / 2, yaw + G_PI / 2, 0, lean * side);
			q->mat = M_BASALT, q->k = 4, q->r = 4, q->decor = true;
			break;
		}
		case SB_WORKSHOP: // chipped footing blocks with a scarred serac shelf against them
		{
			MOutcrop (c, w[0], w[1], zf, hx, hy, Mind (ht, 90), yaw, 0.1);
			gprim_t *q = Box (c->prims, 1, w[0] + GCos (yaw) * hx * 1.4, w[1] + GSin (yaw) * hx * 1.4, zf + 18, hx * 1.2, hy * 0.8, 36, yaw + 0.3, 0, 0.12);
			q->mat = M_SCARRED, q->k = 8, q->r = 6, q->decor = true;
			break;
		}
		default:
			MOutcrop (c, w[0], w[1], zf, hx, hy, ht, yaw, Rr (&D, -0.2, 0.2));
		}
		++placed;
	}
	if (sb == SB_CREVASSE) // leaning ice fins along the walls
	{
		int fins = 0;
		for (int t = 0; t < 40 && fins < 3; ++t)
		{
			const double a = Rr (&D, 0, G_TAU), d = Rr (&D, 0.6, 0.9), u = GCos (a) * c->rx * d, v = GSin (a) * c->ry * d;
			double		 zf, zr, w[3];
			if (!MSurface (c, u, v, &zf, &zr))
				continue;
			ToWorld (n, u, v, w);
			if (MFree (c, w[0], w[1], zf, 90) && MFree (c, w[0], w[1], zf + 128, 90))
				LabFinsMat (c->prims, w[0], w[1], zf, n->theta + a + 1.4, 100 + 25 * fins, M_CREVASSE), ++fins;
		}
	}
}

static void BuildMacroRoom (groomctx_t *c)
{
	const gnode_t *n = c->n;
	double		   to[GMAX_PORTALS][3];
	groom_t		  *b = c->b;
	const int	   first = c->prims->n;
	b->core[0] = n->x, b->core[1] = n->y, b->core[2] = c->z0;
	memcpy (b->anchor, b->core, sizeof (b->core));
	switch (n->macro_kind)
	{
	case MK_TERRACE:
		MacroTerrace (c, to);
		break;
	case MK_CATHEDRAL:
		MacroCathedral (c, to);
		break;
	case MK_WELL:
		MacroWell (c, to);
		break;
	case MK_CHASM:
		MacroChasm (c, to);
		break;
	default:
		MacroShaft (c, to);
	}
	MacroCompoundLobes (c);
	if (c->P->macro_mode > 0)
		MacroSockets (c);
	MacroSubBiomeDress (c);
	// sub-biome walls: the room's own stage-0 air carries the sub-biome material (portal tubes stay glacier ice)
	for (int i = first; i < c->prims->n; ++i)
	{
		gprim_t *q = &c->prims->v[i];
		if (q->stage == 0 && (q->mat == M_ICE || q->mat == M_FILL) && q->type != GP_TUBE && q->type != GP_OTUBE)
			q->mat = (uint8_t)SubMat (n);
	}
	SegsToSpines (&b->spines, c->prims, 0);
}

/* ---------------- hub: moulin atrium ---------------- */

// Vertical-walled ice hall two tiers tall. A balcony shelf at the upper tier carries the route's first visit; the route
// comes back in at the floor. A frozen waterfall falls from a moulin shaft onto a debris mound in the middle, and a
// helix hallway wound round the outside of the hall joins floor, balcony and a mezzanine above it.

static double Wrap (double a)
{
	return a - floor (a / G_TAU) * G_TAU;
}
static bool AngIn (double a, double a0, double span, double pad)
{
	return Wrap (a - a0 + pad) <= span + 2 * pad;
}
static double AngDist (double x, double y)
{
	return fabs (GAtan2 (GSin (x - y), GCos (x - y)));
}
static void P2 (const gnode_t *n, double a, double r, double z, double *out)
{
	out[0] = n->x + GCos (a) * r, out[1] = n->y + GSin (a) * r, out[2] = z;
}

typedef struct
{
	double a0, span, zB, rb, ringR;
	bool   ok;
	double th0, sweep;
} ghelix_t;

#define HELIX_MAXPTS 24

static void HelixBase (gprim_t *q, double rough)
{
	Noisy (q, 6 * rough, 4 * rough, 30, 1.5, 0.8);
}

static void AtriumHelix (groomctx_t *c, ghelix_t *h)
{
	const gnode_t *n = c->n;
	grng_t		  *R = c->R;
	const double   RR = n->R, z0 = n->z0, zB = h->zB, zU = zB + 168, rw = 70, rh = 64, rough = c->P->rough;
	const double   room = G_TAU - h->span;
	struct
	{
		int	   cost;
		double e1, s1, e2, s2, sw1, sw2, msp, cc, A, ph;
		int	   kk;
	} best = {-1};
	for (int t = 0; t < 16; ++t)
	{
		const bool	 low_hi = (t & 1) == 0;
		const double e1 = low_hi ? h->a0 + h->span : h->a0, s1 = low_hi ? 1 : -1, e2 = low_hi ? h->a0 : h->a0 + h->span, s2 = -s1;
		const double sw1 = Rr (R, 1.25, 2.0), sw2 = Rr (R, 1.2, 1.7), msp = Rr (R, 0.7, 1.0);
		if (sw1 + sw2 + msp > room + 1.2)
			continue; // the high end may pass over the low start, but not too far
		const double cc = Rr (R, 100, 128), A = Rr (R, 55, 85), ph = Rf (R) * G_TAU;
		const int	 kk = Ri (R, 2, 3);
		int			 cost = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (p->lvl > 0 && !p->arrival)
				continue;
			for (int i = 0; i <= 22; ++i)
			{
				const double u = 0.12 + 0.04 * i;
				if (AngDist (e1 + s1 * sw1 * (1 - u), p->phi) < 0.27)
				{
					cost++;
					break;
				}
			}
			if (AngDist (e2 + s2 * sw2 * 0.02, p->phi) < 0.25)
				cost++; // nothing right under the upper leg's start
		}
		if (best.cost < 0 || cost < best.cost)
		{
			best.cost = cost, best.e1 = e1, best.s1 = s1, best.e2 = e2, best.s2 = s2, best.sw1 = sw1, best.sw2 = sw2, best.msp = msp;
			best.cc = cc, best.A = A, best.ph = ph, best.kk = kk;
		}
		if (!cost)
			break;
	}
	h->ok = false;
	if (best.cost != 0)
		return;
	h->ok = true;

	double legs[2][HELIX_MAXPTS][5];
	int	   nleg[2];
	for (int l = 0; l < 2; ++l)
	{
		const double a_start = l ? best.e2 : best.e1 + best.s1 * best.sw1, dir = l ? best.s2 : -best.s1, sw = l ? best.sw2 : best.sw1;
		const double zA = l ? zB : z0, zC = l ? zU : zB;
		const int	 N = (int)ceil (sw / 0.11);
		for (int i = 0; i <= N; ++i)
		{
			const double u = (double)i / N, a = a_start + dir * sw * u, r = RR + best.cc + best.A * GSin (best.kk * a + best.ph);
			const double f = u - 0.6 * GSin (4 * G_PI * u) / (4 * G_PI);
			double		*q = legs[l][i];
			q[0] = n->x + GCos (a) * r, q[1] = n->y + GSin (a) * r, q[2] = zA + (zC - zA) * f, q[3] = r, q[4] = a;
		}
		for (int i = 0; i < N; ++i)
		{
			const double *A = legs[l][i], *B = legs[l][i + 1];
			const double  ta[3] = {A[0], A[1], A[2] + 46}, tb[3] = {B[0], B[1], B[2] + 46};
			HelixBase (OTubeF (c->prims, ta, tb, A[2], B[2], rw, rh), rough);
			SegPush (&c->b->spines, A, B);
		}
		nleg[l] = N + 1;
	}
	const struct
	{
		const double *p;
		double		  rin, z;
	} doors[4] = {
		{legs[0][0], h->ringR, z0},
		{legs[0][nleg[0] - 1], h->rb, zB},
		{legs[1][0], h->rb, zB},
		{legs[1][nleg[1] - 1], RR - 60, zU},
	};
	for (int i = 0; i < 4; ++i)
	{
		double q[3];
		P2 (n, doors[i].p[4], doors[i].rin, doors[i].z, q);
		const double ta[3] = {q[0], q[1], doors[i].z + 46}, tb[3] = {doors[i].p[0], doors[i].p[1], doors[i].z + 46};
		HelixBase (OTubeF (c->prims, ta, tb, doors[i].z, doors[i].z, rw - 4, rh), rough);
		SegPush (&c->b->spines, q, doors[i].p);
	}
	// mezzanine shelf carrying on past the upper leg's arrival
	const double *pu = legs[1][nleg[1] - 1];
	const double  ma0 = best.s2 > 0 ? pu[4] - 0.12 : pu[4] - best.msp, mspan = best.msp + 0.12;
	gprim_t		 *shelf = Arc (c->prims, 2, n->x, n->y, RR - 118, RR + 70, ma0, mspan, zU, zU, zU - 56, zU - 56);
	shelf->mat = M_ICE, shelf->structural = true;
	const int NS = (int)Maxd (3, ceil (mspan / 0.18));
	double	  prev[3], q[3];
	for (int i = 0; i <= NS; ++i)
	{
		P2 (n, ma0 + mspan * i / NS, RR - 58, zU, q);
		if (i)
			SegPush (&c->b->spines, prev, q);
		memcpy (prev, q, sizeof (q));
	}
	// windows where a leg runs just behind the wall
	int nw = 0;
	for (int l = 0; l < 2; ++l)
	{
		int last = -9;
		for (int i = 3; i < nleg[l] - 3 && nw < 4; ++i)
		{
			const double *p = legs[l][i], gap = p[3] - rw - RR;
			if (gap < 10 || gap > 95 || i - last < 6)
				continue;
			double w[3];
			P2 (n, p[4], RR - 40, p[2] + 58, w);
			const double e[3] = {p[0], p[1], p[2] + 58};
			gprim_t		*o = OTube (c->prims, w, e, 42, 26);
			o->k = 16, o->scal = 1.2, o->facet = 0.6;
			nw++, last = i;
		}
	}
	P2 (n, ma0 + mspan / 2, RR - 58, zU, q);
	Spot (c->b, q[0], q[1], q[2]);
	h->th0 = legs[0][0][4], h->sweep = best.sw1;
}

static void BuildAtrium (groomctx_t *c)
{
	const gnode_t	*n = c->n;
	const gparams_t *P = c->P;
	grng_t			*R = c->R;
	gprims_t		*prims = c->prims;
	groom_t			*b = c->b;
	const double	 z0 = n->z0, RR = n->R, H = n->H, balc = n->balc, zB = z0 + balc, rough = P->rough;
	const bool		 decor = P->decor;
	double			 q[3], q2[3];
	b->core[0] = n->x, b->core[1] = n->y, b->core[2] = z0;

	gprim_t *cav = Cyl (prims, 0, n->x, n->y, z0 + H / 2 - 30, RR, H / 2 + 30);
	cav->r = 120, cav->mat = M_ICE, cav->has_floor = true, cav->floor = z0;
	Noisy (cav, 10 * rough, 16 * rough, 40, 1.3, 1.1);

	// balcony span: the complement of the largest gap between upper portals
	double a0 = Rf (R) * G_TAU, span = 1.2;
	double angs[GMAX_PORTALS];
	int	   na = 0;
	for (int k = 0; k < n->nportals; ++k)
		if (n->portals[k].lvl > 0 && !n->portals[k].arrival)
		{
			const double a = Wrap (n->portals[k].phi);
			int			 j = na++;
			for (; j > 0 && angs[j - 1] > a; --j)
				angs[j] = angs[j - 1];
			angs[j] = a;
		}
	if (balc > 0 && na)
	{
		int	   gi = 0;
		double gap = -1;
		for (int i = 0; i < na; ++i)
		{
			const double g = i + 1 < na ? angs[i + 1] - angs[i] : angs[0] + G_TAU - angs[i];
			if (g > gap)
				gap = g, gi = i;
		}
		const double first = angs[(gi + 1) % na], pad = 0.32;
		span = na > 1 ? G_TAU - gap : 0;
		a0 = first - pad, span += 2 * pad;
		if (span < 1.25)
			a0 -= (1.25 - span) / 2, span = 1.25;
	}
	const double bw = Rr (R, 132, 160), rin = RR - bw, rb = RR - bw / 2 - 6, ringR = RR * 0.56;
	bool		 has_ramp = false;
	double		 ramp_s0 = 0, ramp_sweep = 0;
	if (balc > 0)
	{
		gprim_t *shelf = Arc (prims, 2, n->x, n->y, rin, RR + 90, a0, span, zB, zB, zB - 56, zB - 56);
		shelf->mat = M_ICE, shelf->structural = true;
		// walkway along the balcony and in from each upper portal
		const int NS = (int)Maxd (3, ceil (span / 0.18));
		for (int i = 0; i < NS; ++i)
		{
			P2 (n, a0 + span * i / NS, rb, zB, q);
			P2 (n, a0 + span * (i + 1) / NS, rb, zB, q2);
			SegPush (&b->spines, q, q2);
		}
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (p->lvl > 0 && !p->arrival)
			{
				double pts[3][3] = {{p->pos[0], p->pos[1], zB}, {p->inner[0], p->inner[1], zB}};
				P2 (n, p->phi, rb, zB, pts[2]);
				SegChain (&b->spines, (const double (*)[3])pts, 3);
			}
		}
		const double run = balc / TAN27 + 30, rr = RR - 58, sweep = run / rr;
		// terraces: a mezzanine above the balcony, reached by a helix hallway wound round the outside of the hall
		if (P->terraces)
		{
			ghelix_t h = {a0, span, zB, rb, ringR};
			AtriumHelix (c, &h);
			if (h.ok)
				has_ramp = true, ramp_s0 = h.th0, ramp_sweep = h.sweep;
		}
		if (!has_ramp && (P->macro_mode > 0 || Rf (R) < 0.75)) // otherwise maybe a spiral ramp down the wall from one end of the balcony (always, in macro caves)
		{
			const bool lo_first = Rf (R) < 0.5;
			for (int e = 0; e < 2 && !has_ramp; ++e)
			{
				const int	 end = lo_first ? 1 - e : e;
				const double s0 = end ? a0 + span : a0 - sweep;
				bool		 blocked = false;
				for (int k = 0; k < n->nportals && !blocked; ++k)
				{
					const gportal_t *p = &n->portals[k];
					const bool		 upper = p->lvl > 0 && !p->arrival;
					blocked = AngIn (p->phi, s0, sweep, upper ? 0.25 : 0.3);
				}
				if (blocked)
					continue;
				const double zt0 = end ? zB : z0, zt1 = end ? z0 : zB;
				gprim_t		*rq = Arc (prims, 2, n->x, n->y, RR - 116, RR + 90, s0, sweep, zt0, zt1, z0 - 40, z0 - 40);
				rq->mat = M_ICE, rq->structural = true;
				double pts[8][3];
				for (int i = 0; i <= 6; ++i)
				{
					const double t = end ? i / 6.0 : 1 - i / 6.0; // pts run from the balcony down to the floor
					P2 (n, s0 + sweep * t, rr, zt0 + (zt1 - zt0) * t, pts[i]);
				}
				P2 (n, GAtan2 (pts[6][1] - n->y, pts[6][0] - n->x), ringR, z0, pts[7]);
				SegChain (&b->spines, (const double (*)[3])pts, 8);
				has_ramp = true, ramp_s0 = s0, ramp_sweep = sweep;
			}
		}
		if (decor) // parapet blocks along the balcony edge, with gaps
			for (double a = a0 + 0.12; a < a0 + span - 0.12; a += Rr (R, 0.16, 0.3))
			{
				if (Rf (R) < 0.35)
					continue;
				P2 (n, a, rin + 12, 0, q);
				const double hy = Rr (R, 24, 40), hz = 14 + Rr (R, 0, 8);
				gprim_t		*pq = Box (prims, 2, q[0], q[1], zB + 14, 12, hy, hz, a, 0, 0);
				pq->mat = M_ICE, pq->decor = true;
			}
		if (decor) // clear-ice columns under the balcony front
			for (int i = 0; i < 3; ++i)
			{
				const double a = a0 + span * (0.15 + 0.7 * Rf (R));
				bool		 near_door = false;
				for (int k = 0; k < n->nportals; ++k)
				{
					const gportal_t *p = &n->portals[k];
					near_door |= (!(p->lvl > 0) || p->arrival) && AngDist (p->phi, a) < 0.35;
				}
				if (near_door)
					continue;
				P2 (n, a, rin + 34, 0, q);
				const double ea[3] = {q[0], q[1], z0 - 10}, eb[3] = {q[0], q[1], zB - 30};
				const double r1 = Rr (R, 30, 40), r2 = Rr (R, 22, 30);
				Clear (Cone (prims, 1, ea, eb, r1, r2), M_CLEARICE, 30, true);
			}
		P2 (n, a0 + span / 2, rb, zB, q);
		Spot (b, q[0], q[1], q[2]);
		b->has_balcony = true, b->balc_rin = rin, b->balc_a0 = a0, b->balc_span = span, b->balc_z = zB;
	}
	// floor: ring walkway round the central mound, spokes in from the floor portals
	for (int i = 0; i < 18; ++i)
	{
		P2 (n, i / 18.0 * G_TAU, ringR, z0, q);
		P2 (n, (i + 1) / 18.0 * G_TAU, ringR, z0, q2);
		SegPush (&b->spines, q, q2);
	}
	bool approach = false;
	for (int k = 0; k < n->nportals; ++k)
	{
		const gportal_t *p = &n->portals[k];
		if (p->lvl > 0 && !p->arrival)
			continue;
		P2 (n, p->phi, ringR, z0, q);
		if (!approach)
			approach = true, memcpy (b->anchor, q, sizeof (q));
		if (p->arrival)
		{
			double land[3];
			PortalStand (n, p, land);
			SegPush (&b->spines, land, q);
		}
		else
		{
			double pts[3][3] = {{p->pos[0], p->pos[1], z0}, {p->inner[0], p->inner[1], z0}};
			memcpy (pts[2], q, sizeof (q));
			SegChain (&b->spines, (const double (*)[3])pts, 3);
		}
	}
	if (!approach)
	{
		P2 (n, 0, ringR, z0, q);
		memcpy (b->anchor, q, sizeof (q));
	}
	// wall lobes at floor level, away from the balcony and the ramp: break up the circle
	for (int i = 0; i < 3; ++i)
	{
		const double a = Rf (R) * G_TAU;
		if (balc > 0 && AngIn (a, a0, span, 0.5))
			continue;
		if (has_ramp && AngIn (a, ramp_s0, ramp_sweep, 0.4))
			continue;
		P2 (n, a, RR * 0.96, 0, q);
		const double lr = Rr (R, 150, 210), ly = lr * Rr (R, 0.6, 0.9), lz = Rr (R, 140, 190);
		gprim_t		*l = Ell (prims, 0, q[0], q[1], z0 + 40, lr, ly, lz, a);
		SetNoisy (l, z0, 10 * rough, 16 * rough, 70);
		l->scal = 1.4, l->has_ceil = true, l->ceil = z0 + 150;
	}
	if (P->macro_mode > 0)
	{
		// round 5: three bold off-axis vault lobes at mid height break the hub out of its cylinder. A private stream.
		grng_t		 AL = Rng (Hash32 (P->seed, 0x41544c42u + (uint32_t)n->id));
		const double a_base = Rf (&AL) * G_TAU;
		for (int i = 0; i < 3; ++i)
		{
			const double a = a_base + i * G_TAU / 3 + Rr (&AL, -0.4, 0.4);
			double		 lr = Rr (&AL, 0.52, 0.82) * RR * 0.7, off = Rr (&AL, 0.45, 0.62) * RR;
			const double lz = Rr (&AL, 0.28, 0.42) * H, zc = z0 + Maxd (lz + 120, Rr (&AL, 0.4, 0.6) * H);
			bool		 ok = false;
			for (int tries = 0; tries < 4 && !ok; ++tries)
			{
				P2 (n, a, off, 0, q);
				ok = LobeFits (c->m, n, P, q[0], q[1], lr, zc - lz, zc + lz);
				if (!ok)
					off *= 0.85, lr *= 0.85;
			}
			if (!ok)
				continue;
			gprim_t *l = Ell (prims, 0, q[0], q[1], zc, lr, lr * Rr (&AL, 0.7, 0.95), lz, a + 1.2);
			Noisy (l, 12 * rough, 0, 72, 1, 1);
		}
	}
	// moulin: debris mound, shaft in the ceiling, frozen fall
	const double ma = Rf (R) * G_TAU, mo = Rr (R, 0, 0.1) * RR;
	const double cx = n->x + GCos (ma) * mo, cy = n->y + GSin (ma) * mo;
	const double rm = Mind (ringR - SPINE_HW - 70, RR * 0.3), mtop = z0 + Rr (R, 60, 84);
	{
		const double my = rm * Rr (R, 0.8, 0.95), th = Rf (R) * G_TAU;
		gprim_t		*mq = Ell (prims, 1, cx, cy, mtop - 120, rm, my, 120, th);
		mq->mat = M_GRAVEL, mq->k = 50, mq->structural = true;
	}
	const double ceilz = z0 + H;
	{
		const double sa[3] = {cx, cy, ceilz - 80};
		const double dx = Rr (R, -40, 40), dy = Rr (R, -40, 40);
		const double sb[3] = {cx + dx, cy + dy, ceilz + 700};
		gprim_t		*sh = Cone (prims, 0, sa, sb, 96, 70);
		Noisy (sh, 8 * rough, 0, 60, 1.6, 1);
		sh->shaft = true;
	}
	if (decor)
	{
		// Alternate a complete frozen fall with a hanging crown. Leave the mound for cover,
		// but preserve a long sightline below the crown in the open variant.
		const bool crown = P->wide_atrium && (P->hub_override ? P->hub_override == 2 : (P->seed & 1));
		const double tip = crown ? z0 + H * 0.64 : mtop + 6;
		const double fa[3] = {cx, cy, ceilz + 60}, fb[3] = {cx, cy, tip};
		Clear (Cone (prims, 1, fa, fb, crown ? 180 : 50, crown ? 24 : 84), M_CLEARICE, 34, true);
		const int	 nl = Ri (R, 5, 7);
		const double ph = Rf (R) * G_TAU;
		for (int i = 0; i < nl; ++i) // draped lobes running down the mound
		{
			const double a = ph + (double)i / nl * G_TAU + Rr (R, -0.3, 0.3), L = rm * Rr (R, 0.75, 1.05);
			const double la[3] = {cx + GCos (a) * 30, cy + GSin (a) * 30, mtop + 30}, lb[3] = {cx + GCos (a) * L, cy + GSin (a) * L, z0 + 4};
			const double r1 = Rr (R, 48, 64), r2 = Rr (R, 20, 30);
			Clear (Cone (prims, 1, la, lb, r1, r2), M_CLEARICE, 26, true);
		}
		for (int i = 0; i < 6; ++i) // flutes on the column
		{
			const double a = Rf (R) * G_TAU, h0 = Rr (R, 0.35, 0.8);
			const double la[3] = {cx + GCos (a) * 58, cy + GSin (a) * 58, ceilz - 20};
			const double lb[3] = {cx + GCos (a) * 74, cy + GSin (a) * 74, crown ? tip + (ceilz - tip) * (1 - h0) : mtop + (ceilz - mtop) * (1 - h0)};
			Clear (Cone (prims, 1, la, lb, 14, 22), M_CLEARICE, 14, true);
		}
		b->has_lm = true, b->lm[0] = cx, b->lm[1] = cy, b->lm[2] = z0 + Maxd (150, balc * 0.6 + 60);
		// ice blocks on the floor between the ring and the wall, off the walkways
		int nb = 0;
		for (int t = 0; t < 60 && nb < 6; ++t)
		{
			const double a = Rf (R) * G_TAU, d = Rf (R) < 0.6 ? Rr (R, ringR + 70, RR - 60) : Rr (R, rm + 40, ringR - 50);
			P2 (n, a, d, 0, q);
			const double hx = Rr (R, 30, 70), hy = Rr (R, 24, 50), hz = Rr (R, 24, 46), r = Maxd (hx, hy);
			bool		 free = PortalClear (n, q[0], q[1], r);
			for (int i = 0; i < b->spines.n && free; ++i)
			{
				const double *s0 = b->spines.s[i], *s1 = b->spines.s[i] + 3;
				free = Maxd (s0[2], s1[2]) > z0 + 40 || SegDist2D (q[0], q[1], s0[0], s0[1], s1[0], s1[1]) > r + SPINE_HW + 12;
			}
			if (!free)
				continue;
			const double yaw = Rf (R) * G_TAU, pitch = Rr (R, -0.3, 0.3), roll = Rr (R, -0.25, 0.25);
			gprim_t		*bq = Box (prims, 1, q[0], q[1], z0 + hz * 0.45, hx, hy, hz, yaw, pitch, roll);
			bq->mat = M_BLOCK, bq->k = 8, bq->r = 4, bq->decor = true;
			Spot (b, q[0], q[1], z0);
			nb++;
		}
	}
	Spot (b, cx, cy, mtop);
	b->has_mound = true, b->mound[0] = cx, b->mound[1] = cy, b->mound[2] = rm, b->mound[3] = mtop;
	SegsToSpines (&b->spines, prims, 0);
}

/* ---------------- tunnels ---------------- */

typedef struct
{
	gpts_t	path, upper; // upper: a braid's second strand
	gsegs_t spines;
	gpts_t	ambush; // closets off a braid
	int		helix, stepdrop, throat; // lab_macro connectors laid on this tunnel
	int		weaves, nooks;			 // round 6: woven second strands and recessed cubbies/perches
	bool	has_temple;				 // round 7: a buried Seal Cult temple (kit_temple_*) stands on this connector
	gsock_t temple;
} gtunnel_t;

typedef struct
{
	gpts_t *v;
	int		n, cap;
	int		temples; // round 7: temple connectors placed so far this attempt
} gtaken_t; // polylines already laid, for keeping later tunnels apart

static void TakenPush (gtaken_t *t, const gpts_t *pts)
{
	if (t->n == t->cap)
	{
		t->cap = t->cap ? t->cap * 2 : 16;
		t->v = (gpts_t *)realloc (t->v, (size_t)t->cap * sizeof (*t->v));
	}
	gpts_t *d = &t->v[t->n++];
	memset (d, 0, sizeof (*d));
	for (int i = 0; i < pts->n; ++i)
		PtsPush (d, pts->p[i][0], pts->p[i][1], pts->p[i][2]);
}
static bool NearTaken (const gtaken_t *t, double x, double y, double d)
{
	for (int k = 0; k < t->n; ++k)
		for (int i = 0; i + 1 < t->v[k].n; ++i)
			if (SegDist2D (x, y, t->v[k].p[i][0], t->v[k].p[i][1], t->v[k].p[i + 1][0], t->v[k].p[i + 1][1]) < d)
				return true;
	return false;
}
static bool InOtherRoom (const gmission_t *m, int a, int b, double x, double y, double pad)
{
	for (int i = 0; i < m->nnodes; ++i)
		if (i != a && i != b && Hyp2 (x - m->nodes[i].x, y - m->nodes[i].y) < m->nodes[i].reff + pad)
			return true;
	return false;
}
static const gportal_t *EdgePortal (const gnode_t *n, int edge)
{
	for (int k = 0; k < n->nportals; ++k)
		if (n->portals[k].edge == edge)
			return &n->portals[k];
	return &n->portals[0];
}

static const struct
{
	int n;
	struct
	{
		double rw, rh, h;
	} s[2];
} glacier_profiles[] = {
	{1, {{1.0, 0.92, 0.62}}},					   // round
	{2, {{0.88, 0.78, 1.28}, {0.52, 0.95, 0.42}}}, // keyhole
	{1, {{0.6, 1.45, 0.95}}},					   // canyon
	{1, {{1.38, 0.66, 0.4}}},					   // low
};
enum
{
	PR_ROUND,
	PR_KEYHOLE,
	PR_CANYON,
	PR_LOW
};

static void TunnelBase (gprim_t *q, double rough)
{
	Noisy (q, 8 * rough, 5 * rough, 30, 1.6, 0.7);
}

static void AddSect (gprims_t *prims, const double *A, const double *B, double r, int pr, double rough)
{
	for (int i = 0; i < glacier_profiles[pr].n; ++i)
	{
		const double rw = glacier_profiles[pr].s[i].rw, rh = glacier_profiles[pr].s[i].rh, h = glacier_profiles[pr].s[i].h;
		const double a[3] = {A[0], A[1], A[2] + h * r}, b[3] = {B[0], B[1], B[2] + h * r};
		TunnelBase (OTubeF (prims, a, b, A[2], B[2], rw * r, rh * r), rough);
	}
}

typedef struct
{
	const gportal_t *pa, *pb;
	double			 s0[2], t0[2], za, zb, r, rough, stub;
} gbraidctx_t;

// Braid: two strands weave from portal to portal. They share a wide mouth at each end, split sideways, and cross in the
// middle with the upper strand bridging over the lower one. The upper strand climbs and descends by ice stairs. Slots
// in the rib between them give overlooks and one-way drops from the upper strand; ambush closets open off the outer
// walls.
static bool
BraidPrims (const gmission_t *m, const gedge_t *e, const gparams_t *P, grng_t *R, gtaken_t *taken, const gbraidctx_t *c, gprims_t *prims, gtunnel_t *tn)
{
	const gportal_t *pa = c->pa, *pb = c->pb;
	const double	 s1[2] = {c->s0[0] - pa->dir[0] * c->stub, c->s0[1] - pa->dir[1] * c->stub};
	const double	 t1[2] = {c->t0[0] - pb->dir[0] * c->stub, c->t0[1] - pb->dir[1] * c->stub};
	const double	 L = Hyp2 (t1[0] - s1[0], t1[1] - s1[1]);
	if (L < 640)
		return false;
	const double fx = (t1[0] - s1[0]) / L, fy = (t1[1] - s1[1]) / L, lx = -fy, ly = fx;
	const double W = Rr (R, 105, 140), Hs = Ri (R, 10, 11) * 16, sg = Rsign (R);
	const double sr = Hs * 1.1 / L, u0 = 0.1, u1 = u0 + sr, u3 = 0.9, u2 = u3 - sr;
	if (u1 + 0.06 > u2)
		return false;
	const double za = c->za, zb = c->zb, rough = c->rough;
#define BASEZ(u) (za + (zb - za) * Clampd (((u) - 0.12) / 0.76, 0, 1))
#define OFF(u)	 (W * GSin (G_TAU * (u)) * Mind (1, GSin (G_PI * (u)) * 1.6))
#define UPZ(u)	 ((u) <= u0 || (u) >= u3 ? 0 : (u) < u1 ? Hs * ((u) - u0) / sr : (u) > u2 ? Hs * (u3 - (u)) / sr : Hs)
	const int N = (int)Maxd (10, ceil (L / 70));
	gpts_t	  lower = {0}, upper = {0};
	for (int i = 0; i <= N; ++i)
	{
		const double u = (double)i / N, cx = s1[0] + fx * L * u, cy = s1[1] + fy * L * u, o = OFF (u) * sg, z = BASEZ (u);
		PtsPush (&lower, cx + lx * o, cy + ly * o, z);
		PtsPush (&upper, cx - lx * o, cy - ly * o, z + UPZ (u));
	}
	for (int s = 0; s < 2; ++s)
	{
		const gpts_t *l = s ? &upper : &lower;
		for (int i = 0; i < l->n; ++i)
			if (InOtherRoom (m, e->a, e->b, l->p[i][0], l->p[i][1], 120) || NearTaken (taken, l->p[i][0], l->p[i][1], 150))
			{
				PtsFree (&lower);
				PtsFree (&upper);
				return false;
			}
	}
#define BRAIDBASE(q) Noisy ((q), 7 * rough, 4 * rough, 28, 1.6, 0.8)
	// mouths: portal stubs into a wide hall where the strands meet
	for (int i = 0; i < 2; ++i)
	{
		const double A[3] = {i ? t1[0] : c->s0[0], i ? t1[1] : c->s0[1], i ? zb : za};
		const double B[3] = {i ? c->t0[0] : s1[0], i ? c->t0[1] : s1[1], i ? zb : za};
		const double a[3] = {A[0], A[1], A[2] + 52}, b[3] = {B[0], B[1], B[2] + 52};
		BRAIDBASE (OTubeF (prims, a, b, A[2], B[2], c->r, 78));
		SegPush (&tn->spines, A, B);
	}
	const double rw = 66, rh = 62;
	for (int i = 0; i < N; ++i)
	{
		const double *A = lower.p[i], *B = lower.p[i + 1];
		const double  a[3] = {A[0], A[1], A[2] + 46}, b[3] = {B[0], B[1], B[2] + 46};
		BRAIDBASE (OTubeF (prims, a, b, A[2], B[2], rw + 6, rh));
		SegPush (&tn->spines, A, B);
		const double *C = upper.p[i], *D = upper.p[i + 1], ua = (double)i / N, ub = (double)(i + 1) / N;
		const bool	  stairs = (ua < u1 && ub > u0) || (ua < u3 && ub > u2);
		// on stairs the tube floor sits below the steps, which are filled in as ice blocks
		const double  c3[3] = {C[0], C[1], C[2] + 46}, d3[3] = {D[0], D[1], D[2] + 46};
		BRAIDBASE (OTubeF (prims, c3, d3, C[2] - (stairs ? 24 : 0), D[2] - (stairs ? 24 : 0), rw, rh));
		if (!stairs)
			SegPush (&tn->spines, C, D);
	}
	// ice stairs, 16 units a step
	for (int st = 0; st < 2; ++st)
	{
		const double uA = st ? u2 : u0, uB = st ? u3 : u1;
		const bool	 up = !st;
		const int	 n = (int)GRound (Hs / 16);
		for (int k = 0; k < n; ++k)
		{
			const double u = uA + (uB - uA) * (k + 0.5) / n, cx = s1[0] + fx * L * u, cy = s1[1] + fy * L * u, o = -OFF (u) * sg;
			const double h = up ? (k + 1) * 16 : (n - k) * 16, z = BASEZ (u) + h;
			gprim_t		*q = Box (prims, 2, cx + lx * o, cy + ly * o, z - 90, (uB - uA) * L / n / 2 + 1, rw * 0.92, 90, GAtan2 (fy, fx), 0, 0);
			q->mat = M_FILL, q->r = 2;
		}
	}
	// slots in the rib: look down from the upper strand into the lower; the low sill makes them one-way drops
	static const double slot_u[2] = {0.3, 0.7};
	for (int s = 0; s < 2; ++s)
	{
		if (Rf (R) < 0.25)
			continue;
		const int	  i = (int)GRound (slot_u[s] * N);
		const double *U = upper.p[i], *Lw = lower.p[i], mx = (U[0] + Lw[0]) / 2, my = (U[1] + Lw[1]) / 2;
		const double  a[3] = {U[0], U[1], U[2] + 40}, b[3] = {Lw[0], Lw[1], U[2] + 40}, a2[3] = {mx, my, U[2] + 40}, b2[3] = {Lw[0], Lw[1], Lw[2] + 70};
		Noisy (OTube (prims, a, b, 44, 40), 4 * rough, 0, 18, 1.4, 0.8);
		Noisy (OTube (prims, a2, b2, 40, 52), 4 * rough, 0, 20, 1.4, 0.8);
	}
	// ambush closets off the outer walls
	static const struct
	{
		int	   upper;
		double u, sgn;
	} closets[3] = {{0, 0.25, 1}, {1, 0.75, 1}, {0, 0.6, -1}};
	for (int s = 0; s < 3; ++s)
	{
		if (Rf (R) < 0.3)
			continue;
		const gpts_t *pts = closets[s].upper ? &upper : &lower;
		const int	  i = (int)GRound (closets[s].u * N), j = i + 1 < pts->n ? i + 1 : pts->n - 1;
		const double *p = pts->p[i], *q2 = pts->p[j], sgn = closets[s].sgn * sg;
		const double  dx = q2[0] - p[0], dy = q2[1] - p[1], l = Hyp2 (dx, dy) ? Hyp2 (dx, dy) : 1;
		const double  q[3] = {p[0] - dy / l * sgn * (rw + 50), p[1] + dx / l * sgn * (rw + 50), p[2]};
		if (InOtherRoom (m, e->a, e->b, q[0], q[1], 80) || NearTaken (taken, q[0], q[1], 120))
			continue;
		const double ar = Rr (R, 60, 80);
		gprim_t		*cq = Ell (prims, 0, q[0], q[1], q[2] + 40, ar, ar * 0.8, 100, GAtan2 (q[1] - p[1], q[0] - p[0]));
		BRAIDBASE (cq);
		cq->k = 36, cq->has_floor = true, cq->floor = q[2], cq->has_ceil = true, cq->ceil = q[2] + 112;
		PtsPush (&tn->ambush, q[0], q[1], q[2]);
	}
#undef BASEZ
#undef OFF
#undef UPZ
#undef BRAIDBASE
	SegsToSpines (&tn->spines, prims, 0);
	TakenPush (taken, &lower);
	TakenPush (taken, &upper);
	PtsPush (&tn->path, c->s0[0], c->s0[1], za);
	for (int i = 0; i < lower.n; ++i)
		PtsPush (&tn->path, lower.p[i][0], lower.p[i][1], lower.p[i][2]);
	PtsPush (&tn->path, c->t0[0], c->t0[1], zb);
	tn->upper = upper;
	PtsFree (&lower);
	return true;
}


/* ---- macro connectors (lab_macro): corkscrew climbs, stepped drop shafts, pinched throats ---- */

// Do the legs of a planned polyline keep clear of every room but the two it joins, and of tunnels already laid?
static bool PlanClear (const gmission_t *m, const gedge_t *e, const gtaken_t *taken, const double (*plan)[2], int np, double r)
{
	for (int i = 0; i + 1 < np; ++i)
	{
		if (i > 0 && NearTaken (taken, plan[i][0], plan[i][1], 2 * r))
			return false;
		for (int k = 0; k < m->nnodes; ++k)
		{
			if (k == e->a || k == e->b)
				continue;
			if (SegDist2D (m->nodes[k].x, m->nodes[k].y, plan[i][0], plan[i][1], plan[i + 1][0], plan[i + 1][1]) < m->nodes[k].reff + r + 60)
				return false;
		}
	}
	return true;
}

// ---- tall caves (lab_vertical): rooms and tunnels stack in plan, so every clearance test also asks about height ----
#define GPLAN 40 // plan points per tunnel: a coil of two turns needs many
// A room blocks a connector point at height z (the tunnel is ~170 tall) only where their heights meet.
static bool InOtherRoomZ (const gmission_t *m, int a, int b, double x, double y, double z, double pad)
{
	for (int i = 0; i < m->nnodes; ++i)
	{
		if (i == a || i == b || Hyp2 (x - m->nodes[i].x, y - m->nodes[i].y) >= m->nodes[i].reff + pad)
			continue;
		double lo, hi;
		NodeZ (&m->nodes[i], &lo, &hi);
		if (z + 290 > lo && z - 120 < hi)
			return true;
	}
	return false;
}
static bool NearTakenZ (const gtaken_t *t, double x, double y, double z, double d)
{
	for (int k = 0; k < t->n; ++k)
		for (int i = 0; i + 1 < t->v[k].n; ++i)
		{
			const double *A = t->v[k].p[i], *B = t->v[k].p[i + 1], dx = B[0] - A[0], dy = B[1] - A[1], l2 = dx * dx + dy * dy;
			const double  f = l2 > 0 ? Clampd (((x - A[0]) * dx + (y - A[1]) * dy) / l2, 0, 1) : 0;
			if (Hyp2 (A[0] + dx * f - x, A[1] + dy * f - y) < d && fabs (A[2] + (B[2] - A[2]) * f - z) < 240)
				return true;
		}
	return false;
}
// PlanClear with heights: the plan's floor is estimated as a straight ramp from za to zb over the polyline's length.
// `relax` (the retry number) trades clearance for success: the layout is shared by all retries, so only the tunnels can change.
static bool PlanClearZ (const gmission_t *m, const gedge_t *e, const gtaken_t *taken, const double (*plan)[2], int np, double r, double za, double zb, int relax)
{
	const double apart = relax > 1 ? 1.3 : relax ? 1.65 : 2.0, over = relax > 1 ? 200 : relax ? 240 : 290;
	double cum[GPLAN] = {0};
	for (int i = 1; i < np; ++i)
		cum[i] = cum[i - 1] + Hyp2 (plan[i][0] - plan[i - 1][0], plan[i][1] - plan[i - 1][1]);
	const double tot = cum[np - 1] + cum[1]; // the stub into t0 mirrors the one out of s0
	// a coil's floor is one even slope from 70 in to 70 short of the end (TunnelPrims)
	#define PLANZ(d) (za + (zb - za) * Clampd (((d) - 70) / Maxd (1.0, tot - 140), 0, 1))
	// the coil must not run over itself without a floor's height between the passes
	for (int i = 0; i + 1 < np; ++i)
		for (int j = i + 2; j + 1 < np; ++j)
		{
			const double zi = PLANZ ((cum[i] + cum[i + 1]) * 0.5), zj = PLANZ ((cum[j] + cum[j + 1]) * 0.5);
			if (cum[j] - cum[i + 1] < 5 * r) // passes close along the tube itself are one bend, not a crossing
				continue;
			if (fabs (zi - zj) < 2.6 * r && SegSegDist2D (plan[i], plan[i + 1], plan[j], plan[j + 1]) < 2.2 * r)
			{
				return false;
			}
		}
	for (int i = 0; i + 1 < np; ++i)
	{
		const double z0 = PLANZ (cum[i]), z1 = PLANZ (cum[i + 1]);
		if (i > 0 && NearTakenZ (taken, plan[i][0], plan[i][1], apart * r, z0))
		{
			return false;
		}
		for (int k = 0; k < m->nnodes; ++k)
		{
			if (k == e->a || k == e->b || i == 0) // segment 0 is the stub inside the tunnel's own room
				continue;
			double lo, hi;
			NodeZ (&m->nodes[k], &lo, &hi);
			if (Maxd (z0, z1) + over > lo && Mind (z0, z1) - 120 < hi &&
				SegDist2D (m->nodes[k].x, m->nodes[k].y, plan[i][0], plan[i][1], plan[i + 1][0], plan[i + 1][1]) < m->nodes[k].reff + r + 60)
			{
				return false;
			}
		}
	}
	#undef PLANZ
	return true;
}
static double PlanLen (const double (*plan)[2], int np, const double *t1, const double *t0)
{
	double len = Hyp2 (t0[0] - t1[0], t0[1] - t1[1]);
	for (int i = 0; i + 1 < np; ++i)
		len += Hyp2 (plan[i + 1][0] - plan[i][0], plan[i + 1][1] - plan[i][1]);
	return len + (np ? Hyp2 (t1[0] - plan[np - 1][0], t1[1] - plan[np - 1][1]) : 0);
}
// Is the plan point clear of the two rooms the tunnel joins (an ellipse test), so a coil never cuts through its own rooms' floors?
static bool OutsideOwnRooms (const gmission_t *m, const gedge_t *e, double x, double y, double pad)
{
	for (int k = 0; k < 2; ++k)
	{
		const gnode_t *n = &m->nodes[k ? e->b : e->a];
		double		   u, v;
		ToLocal (n, x, y, &u, &v);
		if (Sq (u / (n->R * n->ax + pad)) + Sq (v / (n->R * n->ay + pad)) < 1)
			return false;
	}
	return true;
}

// Every leg of a plan (from s1 on) stays out of the two rooms it joins, sampled along its length; near the plan's ends, which sit
// just outside the doorways, only the room itself is excluded.
static bool LegsOutsideOwnRooms (const gmission_t *m, const gedge_t *e, const double (*cand)[2], int n, double pad)
{
	double total = 0;
	for (int i = 1; i + 1 < n; ++i)
		total += Hyp2 (cand[i + 1][0] - cand[i][0], cand[i + 1][1] - cand[i][1]);
	double walked = 0;
	for (int i = 1; i + 1 < n; ++i)
	{
		const double L = Hyp2 (cand[i + 1][0] - cand[i][0], cand[i + 1][1] - cand[i][1]);
		const int	 k = (int)ceil (L / 40.0);
		for (int j = 0; j <= k; ++j)
		{
			const double f = k ? (double)j / k : 0, d = walked + L * f;
			if (!OutsideOwnRooms (m, e, cand[i][0] + (cand[i + 1][0] - cand[i][0]) * f, cand[i][1] + (cand[i + 1][1] - cand[i][1]) * f, d < 80 || total - d < 80 ? 0.0 : pad))
				return false;
		}
		walked += L;
	}
	return true;
}

// Coil: a tangent run from s1 onto a circle, one to three turns round it (the floor keeps falling), a tangent run off to t1.
// Used where a steep drop between stacked rooms leaves too little plan distance for a straight climb of at most 26 degrees.
static bool SpiralPlan (const gmission_t *m, const gedge_t *e, const gparams_t *P, grng_t *R, const gtaken_t *taken, double r, double za, double zb,
						double need, const double *s1o, const double *t1o, const double *outa, const double *outb, double (*plan)[2], int *np)
{
	const double stub0 = Hyp2 (plan[1][0] - plan[0][0], plan[1][1] - plan[0][1]);
	// The coil starts and ends on each doorway's own axis, a little way out of its room, so no leg cuts across the rooms.
	const double lax = Maxd (1.6 * r, 200.0), sa[2] = {s1o[0] + outa[0] * lax, s1o[1] + outa[1] * lax}, ta[2] = {t1o[0] + outb[0] * lax, t1o[1] + outb[1] * lax};
	const double *s1 = sa, *t1 = ta;
	const double Dx = t1[0] - s1[0], Dy = t1[1] - s1[1], D = Hyp2 (Dx, Dy) > 1e-6 ? Hyp2 (Dx, Dy) : 1e-6, lx = -Dy / D, ly = Dx / D;
	const double mx = (s1[0] + t1[0]) * 0.5, my = (s1[1] + t1[1]) * 0.5, sg0 = Rsign (R);
	static const double rho_tab[4] = {250, 200, 320, 170}, off_tab[7] = {0.0, 1.1, -1.1, 0.6, -0.6, 1.7, -1.7}, slide_tab[3] = {0.0, 0.5, -0.5};
	const double		rho_min = 2.0 * r;
	for (int attempt = 0; attempt < 4 * 2 * 3 * 7; ++attempt)
	{
		const double sense = attempt & 1 ? -sg0 : sg0, rho = Maxd (rho_tab[(attempt >> 1) & 3], rho_min), off = off_tab[(attempt >> 3) % 7] * rho;
		const double slide = slide_tab[(attempt >> 3) / 7] * D * 0.5;
		const double cx = mx + lx * off + (Dx / D) * slide, cy = my + ly * off + (Dy / D) * slide;
		const double d1 = Hyp2 (s1[0] - cx, s1[1] - cy), d2 = Hyp2 (t1[0] - cx, t1[1] - cy);
		if (d1 < rho * 1.08 || d2 < rho * 1.08)
		{
			continue;
		}
		const double a1 = GAtan2 (s1[1] - cy, s1[0] - cx), a2 = GAtan2 (t1[1] - cy, t1[0] - cx);
		const double l1 = sqrt (d1 * d1 - rho * rho), l2 = sqrt (d2 * d2 - rho * rho);
		const double ph1 = a1 + sense * GAtan2 (l1, rho), ph2 = a2 - sense * GAtan2 (l2, rho);
		double		 arc = sense * (ph2 - ph1);
		while (arc < 0)
			arc += G_TAU;
		while (arc >= G_TAU)
			arc -= G_TAU;
		double turns = 0, len = l1 + l2 + rho * arc;
		while (len + 2 * lax < need && turns < 3)
			turns += 1, len += G_TAU * rho;
		if (len + 2 * lax < need)
		{
			continue;
		}
		arc += turns * G_TAU;
		const int N = (int)ceil (arc * rho / 130.0);
		if (N < 2 || 1 + 2 + N > GPLAN - 4)
		{
			continue;
		}
		double cand[GPLAN][2];
		int	   n = 0;
		cand[n][0] = plan[0][0], cand[n][1] = plan[0][1], n++;
		cand[n][0] = plan[1][0], cand[n][1] = plan[1][1], n++;
		cand[n][0] = sa[0], cand[n][1] = sa[1], n++;
		bool ok = true;
		for (int i = 0; i <= N && ok; ++i)
		{
			const double ph = ph1 + sense * arc * i / N, x = cx + GCos (ph) * rho, y = cy + GSin (ph) * rho;
			ok = fabs (x) + r + 96 <= P->half[0] && fabs (y) + r + 96 <= P->half[1] && OutsideOwnRooms (m, e, x, y, (P->attempt > 1 ? 0.0 : P->attempt ? 0.15 : 0.35) * r);
			cand[n][0] = x, cand[n][1] = y, n++;
		}
		cand[n][0] = ta[0], cand[n][1] = ta[1], n++;
		cand[n][0] = t1o[0], cand[n][1] = t1o[1], n++;
		if (ok)
			ok = LegsOutsideOwnRooms (m, e, (const double (*)[2])cand, n, (P->attempt > 1 ? 0.0 : P->attempt ? 0.15 : 0.35) * r);
		if (!ok)
		{
			continue;
		}
		if (!PlanClearZ (m, e, taken, (const double (*)[2])cand, n, r, za, zb, (int)P->attempt))
		{
			continue;
		}
		// z-aware room test on the points themselves (the segments above only sample the ramp estimate)
		for (int i = 3; i < n - 2 && ok; ++i)
		{
			double len_i = 0;
			for (int k = 1; k <= i; ++k)
				len_i += Hyp2 (cand[k][0] - cand[k - 1][0], cand[k][1] - cand[k - 1][1]);
			ok = !InOtherRoomZ (m, e->a, e->b, cand[i][0], cand[i][1], za + (zb - za) * Clampd ((len_i - 70) / Maxd (1.0, len + 2 * lax + 2 * stub0 - 140), 0, 1), r + 64);
		}
		if (!ok)
		{
			continue;
		}
		for (int i = 2; i < n - 1; ++i)
			plan[i][0] = cand[i][0], plan[i][1] = cand[i][1];
		*np = n - 1;
		return true;
	}
	return false;
}

// Corkscrew: waypoints bow the route out sideways, 0.38 to 0.52 of the run, so a big climb has room for gentle grade.
static bool HelixPlan (const gmission_t *m, const gedge_t *e, const gparams_t *P, grng_t *R, const gtaken_t *taken, double r, double D, const double *s1,
					   const double *t1, double lx, double ly, double (*plan)[2], int *np, int *bends, int *nbends, double za, double zb)
{
	const int	 nw = D > 1200 ? 4 : 3;
	const double bow = Rr (R, 0.38, 0.52), sg0 = Rsign (R);
	for (int attempt = 0; attempt < 4; ++attempt)
	{
		const double sg = attempt & 1 ? -sg0 : sg0, mag = D * (attempt < 2 ? bow : 0.38);
		double		 cand[8][2];
		int			 n = 0;
		bool		 ok = true;
		cand[n][0] = plan[0][0], cand[n][1] = plan[0][1], n++;
		cand[n][0] = plan[1][0], cand[n][1] = plan[1][1], n++;
		for (int i = 0; i < nw && ok; ++i)
		{
			const double f = (i + 1.0) / (nw + 1), off = mag * GSin (G_PI * f) * sg;
			const double x = s1[0] + (t1[0] - s1[0]) * f + lx * off, y = s1[1] + (t1[1] - s1[1]) * f + ly * off;
			ok = fabs (x) + r + 96 <= P->half[0] && fabs (y) + r + 96 <= P->half[1] &&
				 !(P->tall_vertical ? InOtherRoomZ (m, e->a, e->b, x, y, za + (zb - za) * f, r + 64) : InOtherRoom (m, e->a, e->b, x, y, r + 64));
			cand[n][0] = x, cand[n][1] = y, n++;
		}
		cand[n][0] = t1[0], cand[n][1] = t1[1], n++;
		if (ok && P->tall_vertical)
			ok = LegsOutsideOwnRooms (m, e, (const double (*)[2])cand, n, 0.2 * r);
		if (!ok || !(P->tall_vertical ? PlanClearZ (m, e, taken, (const double (*)[2])cand, n, r, za, zb, (int)P->attempt) : PlanClear (m, e, taken, (const double (*)[2])cand, n, r)))
			continue;
		for (int i = 2; i < n - 1; ++i)
		{
			plan[i][0] = cand[i][0], plan[i][1] = cand[i][1];
			bends[(*nbends)++] = i;
		}
		*np = n - 1;
		return true;
	}
	return false;
}

static void PathAt (const gpts_t *p, bool from_end, double d, double *out)
{
	const int n = p->n;
	for (int i = 0; i + 1 < n; ++i)
	{
		const double *a = p->p[from_end ? n - 1 - i : i], *b = p->p[from_end ? n - 2 - i : i + 1], l = Hyp2 (b[0] - a[0], b[1] - a[1]);
		if (d <= l || i + 2 == n)
		{
			const double f = l > 0 ? Clampd (d / l, 0, 1) : 0;
			out[0] = a[0] + (b[0] - a[0]) * f, out[1] = a[1] + (b[1] - a[1]) * f, out[2] = a[2] + (b[2] - a[2]) * f;
			return;
		}
		d -= l;
	}
}

// Drop shaft: out of the high room a short level run, a vertical shaft to a landing ledge halfway down, an elbow of
// about 75 degrees, and a second shaft to the low mouth.
static bool StepDropPrims (const gmission_t *m, const gedge_t *e, const gparams_t *P, grng_t *R, gtaken_t *taken, const gportal_t *pa, const gportal_t *pb,
						   double r, gprims_t *prims, gtunnel_t *tn)
{
	const double s0[2] = {pa->pos[0] + pa->dir[0] * 40, pa->pos[1] + pa->dir[1] * 40}, t0[2] = {pb->pos[0] + pb->dir[0] * 40, pb->pos[1] + pb->dir[1] * 40};
	const double za = pa->pos[2], zb = pb->pos[2], rough = P->rough, sr = Mind (0.62 * r, 108.0);
	double		 D = Hyp2 (t0[0] - s0[0], t0[1] - s0[1]);
	if (za - zb < 32 || D < 4.0 * sr)
		return false;
	const double fx = (t0[0] - s0[0]) / D, fy = (t0[1] - s0[1]) / D, stub = Mind (80, D * 0.14), zm = floor ((za + zb) * 0.5 / 16) * 16;
	const double s1[2] = {s0[0] - pa->dir[0] * stub, s0[1] - pa->dir[1] * stub}, t1[2] = {t0[0] - pb->dir[0] * stub, t0[1] - pb->dir[1] * stub};
	const double sgn0 = Rsign (R);
	for (int attempt = 0; attempt < 6; ++attempt)
	{
		const double frac = attempt < 2 ? 0.34 : attempt < 4 ? 0.52 : 0.44;
		const double dA = Maxd (1.6 * sr, frac * D), sg = attempt & 1 ? -sgn0 : sgn0;
		const double ang = sg * (attempt < 4 ? 1.25 : 0.9), ca = GCos (ang), sa = GSin (ang);
		const double jog = (attempt < 4 ? 2.1 : 1.5) * sr;
		const double ex = fx * ca - fy * sa, ey = fx * sa + fy * ca;
		const double XA[2] = {s0[0] + fx * dA, s0[1] + fy * dA}, XB[2] = {XA[0] + ex * jog, XA[1] + ey * jog};
		const double plan[5][2] = {{s0[0], s0[1]}, {s1[0], s1[1]}, {XA[0], XA[1]}, {XB[0], XB[1]}, {t1[0], t1[1]}};
		bool		 ok = Hyp2 (t1[0] - XB[0], t1[1] - XB[1]) > 1.4 * sr;
		for (int i = 2; i < 4 && ok; ++i)
			ok = fabs (plan[i][0]) + sr + 80 <= P->half[0] && fabs (plan[i][1]) + sr + 80 <= P->half[1] && !InOtherRoom (m, e->a, e->b, plan[i][0], plan[i][1], sr + 48);
		if (!ok || !PlanClear (m, e, taken, plan, 5, sr))
			continue;
		const double A0[3] = {s0[0], s0[1], za}, A1[3] = {s1[0], s1[1], za}, XAu[3] = {XA[0], XA[1], za}, XAd[3] = {XA[0], XA[1], zm};
		const double XBm[3] = {XB[0], XB[1], zm}, XBd[3] = {XB[0], XB[1], zb}, T1[3] = {t1[0], t1[1], zb}, T0[3] = {t0[0], t0[1], zb};
		AddSect (prims, A0, A1, sr, PR_ROUND, rough);
		AddSect (prims, A1, XAu, sr, PR_ROUND, rough);
		AddSect (prims, XAd, XBm, sr, PR_ROUND, rough);
		AddSect (prims, XBd, T1, sr, PR_ROUND, rough);
		AddSect (prims, T1, T0, sr, PR_ROUND, rough);
		for (int k = 0; k < 2; ++k)
		{
			const double *top = k ? XBm : XAu, *bot = k ? XBd : XAd, ztop = top[2] + 1.3 * r;
			gprim_t		 *q = Cyl (prims, 0, bot[0], bot[1], (bot[2] + ztop) / 2, sr, (ztop - bot[2]) / 2);
			Noisy (q, 6 * rough, 0, 30, 1.6, 0.7);
		}
		SegPush (&tn->spines, A0, A1);
		SegPush (&tn->spines, A1, XAu);
		SegPush (&tn->spines, XAu, XAd);
		SegPush (&tn->spines, XAd, XBm);
		SegPush (&tn->spines, XBm, XBd);
		SegPush (&tn->spines, XBd, T1);
		SegPush (&tn->spines, T1, T0);
		const double *path[8] = {A0, A1, XAu, XAd, XBm, XBd, T1, T0};
		for (int i = 0; i < 8; ++i)
			PtsPush (&tn->path, path[i][0], path[i][1], path[i][2]);
		tn->stepdrop = 1;
		return true;
	}
	return false;
}

// Throat: from the room mouth a tall vaulted flare, then a pair of skewed jaws that pinch the tunnel to 0.72 of its radius.
static void ThroatPrims (const gmission_t *m, const gpts_t *path, bool from_end, double r, double rough, gprims_t *prims)
{
	double len = 0;
	for (int i = 0; i + 1 < path->n; ++i)
		len += Hyp2 (path->p[i + 1][0] - path->p[i][0], path->p[i + 1][1] - path->p[i][1]);
	if (len < 900)
		return;
	double E0[3], E1[3], E2[3];
	PathAt (path, from_end, 0, E0);
	PathAt (path, from_end, 190, E1);
	PathAt (path, from_end, 380, E2);
	const double c0[3] = {E0[0], E0[1], E0[2] + 0.62 * r}, c1[3] = {E1[0], E1[1], E1[2] + 0.62 * r}, c2[3] = {E2[0], E2[1], E2[2] + 0.62 * r};
	TunnelBase (OTubeF (prims, c0, c1, E0[2], E1[2], 1.25 * r, 1.55 * r), rough);
	TunnelBase (OTubeF (prims, c1, c2, E1[2], E2[2], 1.1 * r, 1.3 * r), rough);
	double J0[3], J1[3], J2[3];
	PathAt (path, from_end, 440, J0);
	PathAt (path, from_end, 520, J1);
	PathAt (path, from_end, 600, J2);
	const double d1x = J1[0] - J0[0], d1y = J1[1] - J0[1], d2x = J2[0] - J1[0], d2y = J2[1] - J1[1], l1 = Hyp2 (d1x, d1y), l2 = Hyp2 (d2x, d2y);
	if (l1 < 40 || l2 < 40 || (d1x * d2x + d1y * d2y) / (l1 * l2) < 0.985 || fabs (J2[2] - J0[2]) > 6)
		return;
	const double yaw = GAtan2 (J2[1] - J0[1], J2[0] - J0[0]), nx = -GSin (yaw), ny = GCos (yaw), hy = 0.9 * r;
	for (int sd = -1; sd <= 1; sd += 2)
	{
		const double off = 0.72 * r + hy;
		// the slabs are solid fill: leave one out when its centre lies inside a hall (a staggered doorway can run along a wall)
		bool inside = false;
		for (int i = 0; i < m->nnodes && !inside; ++i)
		{
			double u, v;
			ToLocal (&m->nodes[i], J1[0] + nx * sd * off, J1[1] + ny * sd * off, &u, &v);
			inside = Sq (u / (m->nodes[i].R * m->nodes[i].ax)) + Sq (v / (m->nodes[i].R * m->nodes[i].ay)) < 1;
			// nor beside any doorway: a path that doubles back would wall one in
			for (int k = 0; k < m->nodes[i].nportals && !inside; ++k)
				inside = Hyp2 (J1[0] + nx * sd * off - m->nodes[i].portals[k].inner[0], J1[1] + ny * sd * off - m->nodes[i].portals[k].inner[1]) < 480;
		}
		if (inside)
			continue;
		gprim_t		*q = Box (prims, 2, J1[0] + nx * sd * off, J1[1] + ny * sd * off, J1[2] + 1.3 * r, 170, hy, 1.4 * r, yaw + 0.2, 0, 0);
		q->mat = M_ROCK, q->structural = true;
	}
}


// Round 5 merged chambers. A rock rib over the breach: two leaning cones from the flanks meeting in an off-centre crown,
// high enough that the walkway underneath keeps full headroom.
static void BreachRib (gprims_t *prims, const double *c, double ux, double uy, double vx, double vy, double half, double r, double z, int mat)
{
	const double crown[3] = {c[0] + ux * 0.3 * r, c[1] + uy * 0.3 * r, z + 2.25 * r + 20};
	for (int side = -1; side <= 1; side += 2)
	{
		const double foot[3] = {c[0] + vx * side * half - ux * 0.2 * r * side, c[1] + vy * side * half - uy * 0.2 * r * side, z - 24};
		Clear (Cone (prims, 1, foot, crown, 0.5 * r, 0.3 * r), mat, 20, false);
	}
}

// Fused pair: the halls overlap, so no tunnel. Three wide vault lobes sit in the lens where their walls meet, so the opening is
// never thinner than a pair of tunnels, and a rib arches over it.
static void FusedBreachPrims (const gmission_t *m, const gedge_t *e, const gparams_t *P, double r, gprims_t *prims, gtunnel_t *tn, gtaken_t *taken)
{
	const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
	const double   dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, ux = dx / d, uy = dy / d, vx = -uy, vy = ux;
	const double   phi = GAtan2 (dy, dx), ra = RadiusAt (a, phi), rb = RadiusAt (b, phi + G_PI), overlap = ra + rb - d;
	const double   xc = (d * d + ra * ra - rb * rb) / (2 * d), hh = Clampd (sqrt (Maxd (0.0, ra * ra - xc * xc)), 1.5 * r, 0.9 * Mind (a->R * a->ay, b->R * b->ay) + 1.5 * r);
	const double   z = a->z0, rr = 2.5 * r, rough = P->rough;
	const double   t_c = ra - Maxd (overlap, 0.0) * 0.5;
	const double   c[3] = {a->x + ux * t_c, a->y + uy * t_c, z};
	for (int k = -1; k <= 1; ++k)
	{
		gprim_t *q = Ell (prims, 0, c[0] + vx * k * 0.5 * hh, c[1] + vy * k * 0.5 * hh, z, rr * (k ? 1.1 : 1.4), rr * (k ? 1.0 : 1.2), 2.4 * r, phi + 0.2 * k);
		SetNoisy (q, z, 10 * rough, 10 * rough, 72);
	}
	BreachRib (prims, c, ux, uy, vx, vy, Maxd (hh * 0.9, 1.2 * rr), r, z, SubRib (a));
	const gportal_t *pa = EdgePortal (a, (int)(e - m->edges)), *pb = EdgePortal (b, (int)(e - m->edges));
	PtsPush (&tn->path, pa->inner[0], pa->inner[1], pa->inner[2]);
	PtsPush (&tn->path, pb->inner[0], pb->inner[1], pb->inner[2]);
	TakenPush (taken, &tn->path);
}

// Merged pair that keeps its tunnel (different floors, or a terrace/shaft): swell the tunnel into three overlapping vault
// lobes where it is level enough, and arch a rib over the middle one.
static void BreachLobes (const gmission_t *m, const gedge_t *e, const gparams_t *P, double r, gprims_t *prims, const gtunnel_t *tn)
{
	const gpts_t *path = &tn->path;
	double		  len = 0;
	for (int i = 0; i + 1 < path->n; ++i)
		len += Hyp2 (path->p[i + 1][0] - path->p[i][0], path->p[i + 1][1] - path->p[i][1]);
	const double rr = 2.5 * r, rough = P->rough;
	if (len < 5 * rr)
		return;
	const double fr[3] = {0.32, 0.5, 0.68};
	for (int i = 0; i < 3; ++i)
	{
		const double d = len * fr[i];
		double		 c[3], c0[3], c1[3];
		PathAt (path, false, d, c);
		PathAt (path, false, d - rr, c0);
		PathAt (path, false, d + rr, c1);
		const double zlo = Mind (c0[2], Mind (c[2], c1[2])), zhi = Maxd (c0[2], Maxd (c[2], c1[2]));
		if (zhi - zlo > 70 || fabs (c[0]) + rr + 96 > P->half[0] || fabs (c[1]) + rr + 96 > P->half[1] || InOtherRoom (m, e->a, e->b, c[0], c[1], rr * 1.4 + 60))
			continue;
		const double th = GAtan2 (c1[1] - c0[1], c1[0] - c0[0]);
		gprim_t		*q = Ell (prims, 0, c[0], c[1], zhi, rr * 1.4, rr * (i == 1 ? 1.15 : 1.0), 2.4 * r, th);
		SetNoisy (q, zhi, 10 * rough, 10 * rough, 72);
		if (i == 1)
		{
			const double ux = GCos (th), uy = GSin (th);
			BreachRib (prims, c, ux, uy, -uy, ux, 0.95 * rr, r, zhi, M_BASALT);
		}
	}
}

/* ---- round 6 (lab_macro): woven dual-strand connectors, duck-in cover cubbies and raised enemy perches ---- */

static double WeavePathLen (const gpts_t *p)
{
	double L = 0;
	for (int i = 0; i + 1 < p->n; ++i)
		L += Hyp3 (p->p[i + 1][0] - p->p[i][0], p->p[i + 1][1] - p->p[i][1], p->p[i + 1][2] - p->p[i][2]);
	return L;
}
// The point at arc distance d along a polyline (clamped to its ends).
static void WeavePathAt (const gpts_t *p, double d, double out[3])
{
	double acc = 0;
	for (int i = 0; i + 1 < p->n; ++i)
	{
		const double *A = p->p[i], *B = p->p[i + 1], l = Hyp3 (B[0] - A[0], B[1] - A[1], B[2] - A[2]);
		if (d <= acc + l || i + 2 == p->n)
		{
			const double f = l > 1e-6 ? Clampd ((d - acc) / l, 0, 1) : 0;
			for (int k = 0; k < 3; ++k)
				out[k] = A[k] + (B[k] - A[k]) * f;
			return;
		}
		acc += l;
	}
}
// Horizontal unit tangent of the polyline around distance d (a chord of +-45 u, so corners do not kink it).
static bool WeavePathDir (const gpts_t *p, double d, double len, double *tx, double *ty)
{
	double a[3], b[3];
	WeavePathAt (p, Maxd (0, d - 45), a), WeavePathAt (p, Mind (len, d + 45), b);
	const double h = Hyp2 (b[0] - a[0], b[1] - a[1]);
	if (h < 20)
		return false;
	*tx = (b[0] - a[0]) / h, *ty = (b[1] - a[1]) / h;
	return true;
}
static bool MacroSpotClear (const gmission_t *m, const gedge_t *e, const gparams_t *P, const gtaken_t *taken, double x, double y, double z, double edge, double room_pad, double near)
{
	if (fabs (x) > P->half[0] - edge || fabs (y) > P->half[1] - edge)
		return false;
	if (P->tall_vertical ? InOtherRoomZ (m, e->a, e->b, x, y, z, room_pad) : InOtherRoom (m, e->a, e->b, x, y, room_pad))
		return false;
	return near <= 0 || !(P->tall_vertical ? NearTakenZ (taken, x, y, z, near) : NearTaken (taken, x, y, near));
}

// ---- Round 7: buried Seal Cult / Agartha temple connectors (macro caves only) ----
// One or two main/loop connectors per macro cave carry a prebuilt temple passage (kit_temple_cloister / _vault: flat, 512 / 448 long;
// kit_temple_stairhall: 512 long climbing 128). The connector is straightened for the temple's length (one plan segment, floor knots
// rewritten so the tunnel's floor meets the kit's exactly), the kit's footprint gets a cavity and a pad (ContactPrims), and the
// connector's own weaves and nooks keep 300 u away.
#define TEMPLE_MIN_D 700
// The straight portal-to-portal distance of an edge that may carry a temple (0 when it may not): not merged, fused or a drop, and the
// straight route (which a temple connector takes) keeps 1.25 room radii off every room it could touch.
static double TempleEdgeD (const gmission_t *m, int ei, bool tall)
{
	const gedge_t *e = &m->edges[ei];
	if (e->merged || e->fused || e->kind == E_DROP)
		return 0;
	const gportal_t *pa = EdgePortal (&m->nodes[e->a], ei), *pb = EdgePortal (&m->nodes[e->b], ei);
	const double	 x0 = pa->pos[0] + pa->dir[0] * 40, y0 = pa->pos[1] + pa->dir[1] * 40, x1 = pb->pos[0] + pb->dir[0] * 40, y1 = pb->pos[1] + pb->dir[1] * 40;
	const double	 D = Hyp2 (x1 - x0, y1 - y0);
	if (fabs (pb->pos[2] - pa->pos[2]) > (tall ? 0.34 : 0.2) * (D - 140)) // a straight route is the shortest one: it must still be walkable (below 26 degrees) uphill or down
		return 0;
	for (int ni = 0; ni < m->nnodes; ++ni)
	{
		const gnode_t *n = &m->nodes[ni];
		if (ni == e->a || ni == e->b)
			continue;
		double lo, hi;
		NodeZ (n, &lo, &hi);
		for (int q = 0; q <= 48; ++q)
		{
			const double f = q / 48.0, x = x0 + (x1 - x0) * f, y = y0 + (y1 - y0) * f, z = pa->pos[2] + (pb->pos[2] - pa->pos[2]) * f;
			if (tall && !(z + 290 > lo && z - 120 < hi))
				continue;
			double u, v;
			ToLocal (n, x, y, &u, &v);
			if (Sq (u / (n->R * n->ax)) + Sq (v / (n->R * n->ay)) < 1.25 * 1.25)
				return 0;
		}
	}
	return D;
}
static bool TempleEdgePrio (const gmission_t *m, int ei)
{
	const gedge_t *e = &m->edges[ei];
	const int	   sa = m->nodes[e->a].subbiome, sb = m->nodes[e->b].subbiome;
	return sa == SB_AGARTHA || sa == SB_BASALT || sb == SB_AGARTHA || sb == SB_BASALT;
}
// Whether this connector should try for a temple: the first two eligible ones in edge order, Agartha/basalt-room connectors first.
static bool WantTemple (const gmission_t *m, int ei, const gparams_t *P, const gtaken_t *taken)
{
	if (P->macro_mode <= 0 || taken->temples >= 1 || TempleEdgeD (m, ei, P->tall_vertical) < TEMPLE_MIN_D)
		return false;
	if (TempleEdgePrio (m, ei))
		return true;
	for (int j = ei + 1; j < m->nedges; ++j)
		if (TempleEdgePrio (m, j) && TempleEdgeD (m, j, P->tall_vertical) >= TEMPLE_MIN_D)
			return false;
	return true;
}
// Round 8: a cave with four or more galleries merges a second, vertex-disjoint, level gallery pair. It is chosen after the layout, so the
// temple connector stays possible: the pair is skipped if it would take away the last connector that may carry a temple.
static void MarkSecondMerged (gmission_t *m, const gparams_t *P)
{
	int galleries = 0, fa = -1, fb = -1;
	for (int i = 0; i < m->nnodes; ++i)
		galleries += m->nodes[i].role == R_GALLERY;
	for (int k = 0; k < m->nedges; ++k)
		if (m->edges[k].merged)
			fa = m->edges[k].a, fb = m->edges[k].b;
	if (P->macro_mode <= 0 || galleries < 4 || fa < 0)
		return;
	unsigned long long skip = 0;
	for (int tries = 0; tries < 4; ++tries)
	{
		const int k = PickMerged (m, fa, fb, false, skip);
		if (k < 0)
			return;
		int open = 0;
		for (int ei = 0; ei < m->nedges && !open; ++ei)
			open = TempleEdgeD (m, ei, P->tall_vertical) >= TEMPLE_MIN_D;
		if (open)
			return;
		m->edges[k].merged = false, skip |= 1ull << k;
	}
}
static bool TempleNear (const gtunnel_t *tn, double x, double y, double rad)
{
	return tn->has_temple && Hyp2 (x - tn->temple.x, y - tn->temple.y) < rad;
}
// Fits a temple on one straight plan segment of the connector and replaces the floor profile: flat 70 at each portal, then a steady
// grade into the temple's floor (flat, or the stair hall's exact 128 climb), through it, and a steady grade out. plan/cum are the zigzag
// plan and its cumulative lengths; knots[24] receives the new profile. Tries the 512 kits first on even hashes, the 448 vault first on odd.
static bool TemplePlace (const gmission_t *m, int ei, const gparams_t *P, const gtaken_t *taken, const double (*plan)[2], int np, const double *cum, double tot,
						 double (*knots)[2], int *nk, double za, double zb, gtunnel_t *tn)
{
	const gedge_t *e = &m->edges[ei];
	const int	   pref = (int)(Hash32 (P->seed, 0x54454d50u + (uint32_t)ei) & 1);
	const double   delta = zb - za, maxgrade = 0.45;
	for (int li = 0; li < 2; ++li)
	{
		const double len = (li ^ pref) ? 448 : 512;
		for (int k = 1; k < np; ++k)
		{
			const double sl = cum[k] - cum[k - 1];
			if (sl < len + 16)
				continue;
			const double lo_d = Maxd (80, cum[k - 1] + 8), hi_d = Mind (tot - 80, cum[k] - 8) - len;
			if (hi_d < lo_d)
				continue;
			const double ux = (plan[k][0] - plan[k - 1][0]) / sl, uy = (plan[k][1] - plan[k - 1][1]) / sl;
			for (int j = 0; j < 160; ++j)
			{
				const double d0 = (lo_d + hi_d) / 2 + (j & 1 ? 1 : -1) * ((j + 1) / 2) * 48.0, d1 = d0 + len;
				if (d0 < lo_d - 1e-6 || d0 > hi_d + 1e-6)
					continue;
				bool clear = true;
				for (int q = 0; q <= 4 && clear; ++q)
				{
					const double d = d0 + len * q / 4, x = plan[k - 1][0] + ux * (d - cum[k - 1]), y = plan[k - 1][1] + uy * (d - cum[k - 1]);
					const double z = za + delta * d / tot; // a tall cave asks about heights: the straight-line floor is close enough for the room test
					clear = fabs (x) <= P->half[0] - 260 && fabs (y) <= P->half[1] - 260 &&
							!(P->tall_vertical ? InOtherRoomZ (m, e->a, e->b, x, y, z, 110) : InOtherRoom (m, e->a, e->b, x, y, 110)) &&
							!(P->tall_vertical ? NearTakenZ (taken, x, y, z, 130) : NearTaken (taken, x, y, 190));
				}
#ifdef DEBUG_TEMPLE
				if (!clear)
				{
					const double dm = d0 + len / 2, mx = plan[k - 1][0] + ux * (dm - cum[k - 1]), my = plan[k - 1][1] + uy * (dm - cum[k - 1]);
					fprintf (stderr, "    window len %.0f d0 %.0f mid (%.0f,%.0f) not clear: bounds %d room %d taken %d\n", len, d0, mx, my, fabs (mx) <= P->half[0] - 260 && fabs (my) <= P->half[1] - 260,
							 !InOtherRoom (m, e->a, e->b, mx, my, 110), !NearTaken (taken, mx, my, 210));
				}
#endif
				if (!clear)
					continue;
				const bool	 stair_first = len > 480 && (fabs (delta) >= 80 || (P->attempt & 1)); // a retry may ask for the stair hall on level ground too
				for (int pass = 0; pass < 2; ++pass)
				{
					const bool	 stair = (pass == 0) == stair_first; // the preferred kind first, then the other
					if (stair && len < 480)
						continue;
					const double c = stair ? (delta >= 0 ? 128 : -128) : 0, rest = delta - c;
					double		 flat = 70, l1 = d0 - flat, l2 = tot - flat - d1, zs0 = za + rest * l1 / (l1 + l2), zs1 = zs0 + c;
					if (fabs (zs0 - za) > maxgrade * l1 || fabs (zb - zs1) > maxgrade * l2)
					{
						// tight on a short connector: shorten the flat landings at the portals so the ramp has room
						flat = 24, l1 = d0 - flat, l2 = tot - flat - d1, zs0 = za + rest * l1 / (l1 + l2), zs1 = zs0 + c;
						if (fabs (zs0 - za) > maxgrade * l1 || fabs (zb - zs1) > maxgrade * l2)
							continue;
					}
					const bool up = c >= 0;
					const int  kind = stair ? TERRAIN_KIT_TEMPLE_STAIRHALL : len > 480 ? TERRAIN_KIT_TEMPLE_CLOISTER : TERRAIN_KIT_TEMPLE_VAULT;
#ifdef DEBUG_TEMPLE
					if (getenv ("TEMPLE_MASK") && !((atoi (getenv ("TEMPLE_MASK")) >> (kind - TERRAIN_KIT_TEMPLE_CLOISTER)) & 1))
						continue;
					if (getenv ("TEMPLE_EDGE") && atoi (getenv ("TEMPLE_EDGE")) != ei)
						continue;
#endif
					const double kz[6][2] = {{0, za}, {flat, za}, {d0, zs0}, {d1, zs1}, {tot - flat, zb}, {tot, zb}};
					for (int i = 0; i < 6; ++i)
						knots[i][0] = kz[i][0], knots[i][1] = kz[i][1];
					*nk = 6;
					const double dm = d0 + len / 2, mx = plan[k - 1][0] + ux * (dm - cum[k - 1]), my = plan[k - 1][1] + uy * (dm - cum[k - 1]);
					const bool	 flip = stair && !up; // the stair hall climbs +X: a connector that descends along the path faces backwards
					tn->has_temple = true;
					tn->temple = (gsock_t){mx, my, stair ? (up ? zs0 : zs1) : zs0, GAtan2 (flip ? -uy : uy, flip ? -ux : ux), kind, e->a};
					return true;
				}
			}
		}
	}
	return false;
}

// Two strands for a stretch of a long connector. Form 0 bows a second tube sideways and back, which leaves a rock pillar
// between the strands; form 1 raises a second tube beside the route as a high-ground bypass with ramped ends. The main
// route (already laid, and spined) is never touched, so the strands are pure combat flanks.
static int MacroWeaveConnector (const gmission_t *m, int ei, const gparams_t *P, const gtaken_t *taken, gprims_t *prims, gtunnel_t *tn, double r, double wall, double rough)
{
	const gedge_t *e = &m->edges[ei];
	const double   len = WeavePathLen (&tn->path);
	if (len < 560)
		return 0;
	grng_t		 wr = Rng (Hash32 (P->seed, 0x57454156u + (uint32_t)ei));
	const int	 nw = len >= 1350 ? 2 : 1;
	const double margin = Clampd ((len - 300) / 2, 120, 240), span = len - 2 * margin;
	int			 made = 0;
	enum { NS = 9 };
	for (int k = 0; k < nw; ++k)
	{
		const int	 form = (ei + k) & 1;
		const double slot = span / nw, lo = margin + slot * k;
		const double wl = Mind (form ? Rr (&wr, 380, 460) : Rr (&wr, 280, 440), slot);
		const double d0 = lo + Rr (&wr, 0, Maxd (0, slot - wl)), sg0 = Rsign (&wr);
		const double amp = Maxd (Rr (&wr, 1.75, 2.15) * r, wall + 0.78 * r + 64), off1 = Rr (&wr, 1.05, 1.35) * r;
		const double raise = Mind (Rr (&wr, 76, 104), 0.225 * wl);
		if (wl < 260)
			continue;
		double base[NS][3], tx[NS], ty[NS];
		bool   ok = true;
		for (int i = 0; i < NS && ok; ++i)
		{
			WeavePathAt (&tn->path, d0 + wl * i / (NS - 1), base[i]);
			ok = WeavePathDir (&tn->path, d0 + wl * i / (NS - 1), len, &tx[i], &ty[i]);
		}
		if (!ok || fabs (base[NS - 1][2] - base[0][2]) > 0.3 * wl)
			continue;
		for (int i = 0; i < NS && ok; ++i)
			ok = !TempleNear (tn, base[i][0], base[i][1], 300); // keep clear of a temple on this connector
		if (!ok)
			continue;
		for (int s = 0; s < 2; ++s)
		{
			const double sd = s ? -sg0 : sg0;
			double		 c[NS][3], fl[NS];
			for (int i = 0; i < NS; ++i)
			{
				const double t = (double)i / (NS - 1), u = Mind (t, 1 - t);
				double		 lat, rz = 0;
				if (form == 0)
					lat = amp * GSin (G_PI * t);
				else
					lat = off1 * Clampd (u / 0.2, 0, 1), rz = raise * Clampd (u / 0.45, 0, 1);
				fl[i] = base[i][2] + rz;
				c[i][0] = base[i][0] - ty[i] * sd * lat, c[i][1] = base[i][1] + tx[i] * sd * lat, c[i][2] = fl[i] + 0.62 * r;
			}
			bool clear = true;
			for (int i = 2; i <= 6 && clear; ++i)
				clear = MacroSpotClear (m, e, P, taken, c[i][0], c[i][1], fl[i], r + 96, r + 64, 1.7 * r);
			if (!clear)
				continue;
			for (int i = 0; i + 1 < NS; ++i)
			{
				gprim_t *q = OTubeF (prims, c[i], c[i + 1], fl[i], fl[i + 1], 0.78 * r, 0.85 * r);
				TunnelBase (q, rough);
				q->k = 28;
			}
			++made;
			break;
		}
	}
	return made;
}

// Recessed side pockets along a connector: floor-level cover cubbies (with a rock lip shielding one flank) and raised
// ledges that enemies can perch on above eye level.
static int MacroConnectorNooks (const gmission_t *m, int ei, const gparams_t *P, const gtaken_t *taken, gprims_t *prims, gtunnel_t *tn, double r, double wall, double rough)
{
	const gedge_t *e = &m->edges[ei];
	const double   len = WeavePathLen (&tn->path);
	grng_t		   nr = Rng (Hash32 (P->seed, 0x4e4f4f4bu + (uint32_t)ei));
	int			   made = 0, idx = 0;
	double		   d = 220 + Rr (&nr, 0, 60);
	const double   sg0 = Rsign (&nr);
	for (; d <= len - 220; d += Rr (&nr, 320, 420), ++idx)
	{
		double c[3], f[3], tx, ty;
		WeavePathAt (&tn->path, d, c), WeavePathAt (&tn->path, Mind (len, d + 60), f);
		const int	 type = ((idx >> 1) ^ ei) & 1;
		const double rn = Rr (&nr, 88, 118), depth = Rr (&nr, 100, 135), raise = Rr (&nr, 56, 78);
		if (!WeavePathDir (&tn->path, d, len, &tx, &ty) || fabs (f[2] - c[2]) > 0.55 * 60)
			continue;
		for (int s = 0; s < 2; ++s)
		{
			const double sd = (idx & 1 ? -sg0 : sg0) * (s ? -1 : 1), lx = -ty * sd, ly = tx * sd;
			const double cen = wall + 0.4 * depth, ox = c[0] + lx * cen, oy = c[1] + ly * cen, tipx = c[0] + lx * (wall + depth), tipy = c[1] + ly * (wall + depth);
			if (!MacroSpotClear (m, e, P, taken, ox, oy, c[2], 96, 80, 0) || !MacroSpotClear (m, e, P, taken, tipx, tipy, c[2], 96, 80, 0))
				continue;
			if (TempleNear (tn, c[0], c[1], 300) || TempleNear (tn, tipx, tipy, 300))
				continue;
			const double fz = c[2] + (type ? raise : 0), theta = GAtan2 (ly, lx);
			gprim_t		*q = Ell (prims, 0, ox, oy, fz + 0.5 * 104, 0.6 * depth, 0.62 * rn, 0.5 * 104, theta);
			TunnelBase (q, rough);
			q->k = 24, q->amp = 6 * rough, q->has_floor = true, q->floor = fz, q->has_ceil = true, q->ceil = fz + 104;
			if (!type && P->decor && wall >= 70)
			{
				const double fs = (idx & 2) ? 1 : -1, off = (0.62 * rn + 22) * fs;
				gprim_t		*b = Box (prims, 1, c[0] + lx * 0.8 * wall + tx * off, c[1] + ly * 0.8 * wall + ty * off, c[2] + 30, 26, 14, 34, GAtan2 (ty, tx), 0, 0);
				b->mat = (idx & 1) ? M_BASALT : M_ICE, b->k = 8, b->r = 4, b->decor = true;
			}
			++made;
			break;
		}
	}
	return made;
}

static void TunnelPrims (gmission_t *m, int ei, const gparams_t *P, grng_t *R, gtaken_t *taken, gprims_t *prims, gtunnel_t *tn)
{
	const gedge_t	*e = &m->edges[ei];
	const gnode_t	*a = &m->nodes[e->a], *b = &m->nodes[e->b];
	const gportal_t *pa = EdgePortal (a, ei), *pb = EdgePortal (b, ei);
	const double	 r = P->tunnel_scale * (e->kind == E_MAIN ? 84 : e->kind == E_LOOP ? 76 : 68), rough = P->rough;
	const bool		 shape = P->shape;
	const double	 s0[2] = {pa->pos[0] + pa->dir[0] * 40, pa->pos[1] + pa->dir[1] * 40}, t0[2] = {pb->pos[0] + pb->dir[0] * 40, pb->pos[1] + pb->dir[1] * 40};
	const double	 za = pa->pos[2], zb = pb->pos[2];
	double			 D = Hyp2 (t0[0] - s0[0], t0[1] - s0[1]);
	if (D == 0)
		D = 1;
	const double fx = (t0[0] - s0[0]) / D, fy = (t0[1] - s0[1]) / D, lx = -fy, ly = fx;
	const double stub = Mind (90, D * 0.15);
	memset (tn, 0, sizeof (*tn));
	if (P->macro_mode > 0 && e->fused)
	{
		FusedBreachPrims (m, e, P, r, prims, tn, taken);
		return;
	}

#ifdef DEBUG_TEMPLE
	if (getenv ("T_LIST"))
		fprintf (stderr, "  edge %d (%d-%d) kind %d merged %d fused %d D %.0f dz %.0f eligD %.0f\n", ei, e->a, e->b, e->kind, e->merged, e->fused, D, zb - za, TempleEdgeD (m, ei, P->tall_vertical));
#endif
	const bool want_temple = WantTemple (m, ei, P, taken);

	// braid: a long main tunnel becomes two intertwined strands, a hall/hallway hybrid
	if (shape && e->kind == E_MAIN && P->braids && D > 780 && m->braids < 2 && !(P->macro_mode > 0 && e->merged) && !want_temple && Rf (R) < 0.6)
	{
		const gbraidctx_t bc = {pa, pb, {s0[0], s0[1]}, {t0[0], t0[1]}, za, zb, r, rough, stub};
		if (BraidPrims (m, e, P, R, taken, &bc, prims, tn))
		{
			m->braids++;
			return;
		}
	}

	if (P->macro_mode > 0 && e->kind == E_DROP && StepDropPrims (m, e, P, R, taken, pa, pb, r, prims, tn))
	{
		SegsToSpines (&tn->spines, prims, 0);
		TakenPush (taken, &tn->path);
		return;
	}

	// plan: stubs straight out of each portal, then a zigzag
	const double s1[2] = {s0[0] - pa->dir[0] * stub, s0[1] - pa->dir[1] * stub}, t1[2] = {t0[0] - pb->dir[0] * stub, t0[1] - pb->dir[1] * stub};
	double		 plan[GPLAN][2] = {{s0[0], s0[1]}, {s1[0], s1[1]}};
	int			 np = 2, bends[16], nbends = 0;
	bool		 helix = false;
	if (P->tall_vertical && e->kind != E_DROP && fabs (zb - za) > 130 && D > 160 && !want_temple)
	{
		// Steep: the floor needs about |dz| / tan 26 of path (and the profile below keeps 70 level at each end). A bowed helix if it is
		// long enough, else a coil of one to three turns.
		const double need = fabs (zb - za) / TAN26 * 1.06 + 200;
		if (D > 420 && HelixPlan (m, e, P, R, taken, r, D, s1, t1, lx, ly, plan, &np, bends, &nbends, za, zb))
		{
			const double t1b[2] = {t1[0], t1[1]}, t0b[2] = {t0[0], t0[1]};
			helix = PlanLen ((const double (*)[2])plan, np, t1b, t0b) + 0 >= need + 40;
			if (!helix)
				np = 2, nbends = 0;
		}
		if (!helix)
			{
			const double oa[2] = {-pa->dir[0], -pa->dir[1]}, ob[2] = {-pb->dir[0], -pb->dir[1]};
			helix = SpiralPlan (m, e, P, R, taken, r, za, zb, need, s1, t1, oa, ob, plan, &np);
		}
		tn->helix = helix;
	}
	else if (P->macro_mode > 0 && e->kind != E_DROP && fabs (zb - za) > 130 && D > 420 && !want_temple)
	{
		helix = HelixPlan (m, e, P, R, taken, r, D, s1, t1, lx, ly, plan, &np, bends, &nbends, za, zb);
		tn->helix = helix;
	}
	const bool detour = P->doglegs && shape && D > 460;
	const int	 nbend = helix || want_temple ? 0 : detour ? (D > 1050 ? 2 : 1) : !shape ? 0 : e->kind == E_POCKET ? Ri (R, 0, 1) : D < 520 ? Ri (R, 0, 1) : D < 950 ? Ri (R, 1, 2) : Ri (R, 2, 3);
	if (nbend)
	{
		double sign = Rsign (R);
		for (int i = 0; i < nbend; ++i)
		{
			const double f = (i + 1.0) / (nbend + 1) + Rr (R, -0.08, 0.08);
			const double bx = s1[0] + (t1[0] - s1[0]) * f, by = s1[1] + (t1[1] - s1[1]) * f;
			const double mags[3] = {detour ? 1.8*r + 96 : Rr (R, 140, 300), detour ? 1.3*r : 110, 70};
			bool		 ok = false;
			for (int mi = 0; mi < 3 && !ok; ++mi)
				for (int si = 0; si < 2 && !ok; ++si)
				{
					const double sg = si ? -sign : sign, off = Mind (mags[mi], D * (detour ? .48 : .3)) * sg, x = bx + lx * off, y = by + ly * off;
					if (detour && (fabs (x) + r + 96 > P->half[0] || fabs (y) + r + 96 > P->half[1]))
						continue;
					if (!InOtherRoom (m, e->a, e->b, x, y, detour ? r + 64 : 160) && !NearTaken (taken, x, y, detour ? 2*r : 200))
					{
						plan[np][0] = x, plan[np][1] = y;
						bends[nbends++] = np++;
						sign = detour ? sg : -sg, ok = true;
					}
				}
		}
	}
	plan[np][0] = t1[0], plan[np][1] = t1[1], np++;
	plan[np][0] = t0[0], plan[np][1] = t0[1], np++;
	double cum[GPLAN] = {0};
	for (int i = 1; i < np; ++i)
		cum[i] = cum[i - 1] + Hyp2 (plan[i][0] - plan[i - 1][0], plan[i][1] - plan[i - 1][1]);
	const double tot = cum[np - 1];

	// floor profile: knots (d, z)
	const double dz = zb - za, lo = 70, hi = tot - 70, avail = hi - lo, need = fabs (dz) / TAN26;
	double		 knots[24][2];
	int			 nk = 0;
#define KNOT(d, z) (knots[nk][0] = (d), knots[nk][1] = (z), nk++)
	if (detour && !want_temple && fabs (dz) < 90 && avail > 480)
	{
		// Leave an 80-unit landing and keep both approaches below 26 degrees.
		const double run = (avail - 80) / 2;
		const double crest = Mind (za, zb) + Mind (200, run * .46);
		KNOT (0, za);
		KNOT (lo, za);
		KNOT (lo + run, crest);
		KNOT (hi - run, crest);
		KNOT (hi, zb);
		KNOT (tot, zb);
	}
	else if (!shape || avail <= need + 40 || (P->tall_vertical && helix && fabs (dz) > 130))
	{
		KNOT (0, za);
		KNOT (lo, za);
		KNOT (hi, zb);
		KNOT (tot, zb);
	}
	else
	{
		const int	 nr = fabs (dz) > 120 && avail > need + 260 ? 2 : 1; // split the climb in two with a landing
		const double part = nr == 2 ? 0.5 : 1, flat = avail - need;
		double		 gaps[3], gs = 0;
		for (int i = 0; i <= nr; ++i)
			gaps[i] = Rr (R, 0.4, 1), gs += gaps[i];
		KNOT (0, za);
		KNOT (lo, za);
		double d = lo, z = za;
		for (int i = 0; i < nr; ++i)
		{
			d += flat * gaps[i] / gs;
			KNOT (d, z);
			d += need * part, z += dz * part;
			KNOT (d, z);
		}
		KNOT (tot, zb);
		// vertical dogleg on a long level-ish run: a hump (rarely a dip) in the longest flat
		if (fabs (dz) < 60 && avail > 520 && Rf (R) < 0.7)
		{
			int	   bi = 1;
			double bl = 0;
			for (int i = 1; i + 1 < nk; ++i)
			{
				const double l = knots[i + 1][0] - knots[i][0];
				if (fabs (knots[i + 1][1] - knots[i][1]) < 1 && l > bl)
					bl = l, bi = i;
			}
			const double up = Rf (R) < 0.75 ? 1 : -1, hh = up * Rr (R, 64, 104), rr = fabs (hh) / TAN26, top = Rr (R, 40, 120);
			if (bl > 2 * rr + top + 80)
			{
				const double c = knots[bi][0] + bl / 2, kz = knots[bi][1];
				const double ins[4][2] = {{c - top / 2 - rr, kz}, {c - top / 2, kz + hh}, {c + top / 2, kz + hh}, {c + top / 2 + rr, kz}};
				memmove (knots[bi + 5], knots[bi + 1], (size_t)(nk - bi - 1) * sizeof (knots[0]));
				memcpy (knots[bi + 1], ins, sizeof (ins));
				nk += 4;
			}
		}
	}
#undef KNOT
#ifdef DEBUG_TEMPLE
	if (want_temple)
	{
		fprintf (stderr, "  edge %d orig knots", ei);
		for (int i = 0; i < nk; ++i)
			fprintf (stderr, " (%.0f,%.0f)", knots[i][0], knots[i][1]);
		fprintf (stderr, "\n");
	}
#endif
#ifdef DEBUG_TEMPLE
	if (getenv ("T_FLAT") && ei == atoi (getenv ("T_FLAT")))
	{
		const double fk[7][2] = {{0, za}, {70, za}, {408, za}, {920, za}, {tot - 70, zb}, {tot, zb}, {tot, zb}};
		memcpy (knots, fk, sizeof (fk));
		nk = getenv ("T_FLAT2") ? 6 : 4;
		if (!getenv ("T_FLAT2"))
		{
			knots[2][0] = tot - 70, knots[2][1] = zb, knots[3][0] = tot, knots[3][1] = zb;
		}
	}
#endif
	if (want_temple && !helix)
		TemplePlace (m, ei, P, taken, (const double (*)[2])plan, np, cum, tot, knots, &nk, za, zb, tn);
#ifdef DEBUG_TEMPLE
	if (want_temple)
	{
		fprintf (stderr, "  new knots"); for (int i = 0; i < nk; ++i) fprintf (stderr, " (%.0f,%.0f)", knots[i][0], knots[i][1]); fprintf (stderr, "\n");
		for (int ni = 0; ni < m->nnodes; ++ni)
		{
			if (ni == e->a || ni == e->b)
				continue;
			double mn = 1e9;
			for (int q = 0; q <= 40; ++q)
			{
				const double x = plan[1][0] + (plan[np - 2][0] - plan[1][0]) * q / 40, y = plan[1][1] + (plan[np - 2][1] - plan[1][1]) * q / 40, rr = m->nodes[ni].R;
				double		 u, v;
				ToLocal (&m->nodes[ni], x, y, &u, &v);
				mn = Mind (mn, sqrt (Sq (u / (rr * m->nodes[ni].ax)) + Sq (v / (rr * m->nodes[ni].ay))));
			}
			if (mn < 1.6)
				fprintf (stderr, "    path passes node %d at ellipse radius %.2f (R %.0f ax %.2f ay %.2f reff %.0f)\n", ni, mn, m->nodes[ni].R, m->nodes[ni].ax, m->nodes[ni].ay, m->nodes[ni].reff);
		}
		fprintf (stderr, "  temple edge %d (%d-%d) kind %d D %.0f tot %.0f np %d helix %d placed %d kind %d (zbdz %.0f) segs", ei, e->a, e->b, e->kind, D, tot, np, helix, tn->has_temple, tn->has_temple ? tn->temple.kind : -1, zb - za);
		for (int i = 1; i < np; ++i)
			fprintf (stderr, " %.0f", cum[i] - cum[i - 1]);
		fprintf (stderr, "\n");
	}
#endif

	// sample into segments: break at plan corners and floor knots, at most 170 long
	double ds[GPLAN + 24], ds2[128];
	int	   nds = 0, nds2 = 0;
	for (int i = 0; i < np; ++i)
		if (cum[i] >= 0 && cum[i] <= tot)
			ds[nds++] = cum[i];
	for (int i = 0; i < nk; ++i)
		if (knots[i][0] >= 0 && knots[i][0] <= tot)
			ds[nds++] = knots[i][0];
	for (int i = 1; i < nds; ++i) // insertion sort
		for (int j = i; j > 0 && ds[j - 1] > ds[j]; --j)
		{
			const double t = ds[j];
			ds[j] = ds[j - 1], ds[j - 1] = t;
		}
	for (int i = 0; i < nds; ++i)
	{
		if (nds2 && ds[i] - ds2[nds2 - 1] < 10)
			continue;
		if (nds2)
		{
			const double g = ds[i] - ds2[nds2 - 1];
			const int	 k = (int)ceil (g / 170);
			for (int j = 1; j < k && nds2 < 127; ++j)
			{
				const double next = ds2[nds2 - 1] + (ds[i] - ds2[nds2 - 1]) / (k - j + 1);
				ds2[nds2++] = next;
			}
		}
		if (nds2 < 128)
			ds2[nds2++] = ds[i];
	}
	for (int i = 0; i < nds2; ++i)
	{
		const double d = ds2[i];
		int			 k = 1;
		while (k < np - 1 && cum[k] < d)
			++k;
		const double f = Clampd ((d - cum[k - 1]) / Maxd (1e-6, cum[k] - cum[k - 1]), 0, 1);
		double		 z = zb;
		for (int j = 1; j < nk; ++j)
			if (d <= knots[j][0] + 1e-6)
			{
				z = knots[j - 1][1] + (knots[j][1] - knots[j - 1][1]) * Clampd ((d - knots[j - 1][0]) / Maxd (1e-6, knots[j][0] - knots[j - 1][0]), 0, 1);
				break;
			}
		PtsPush (&tn->path, plan[k - 1][0] + (plan[k][0] - plan[k - 1][0]) * f, plan[k - 1][1] + (plan[k][1] - plan[k - 1][1]) * f, z);
	}
	double (*pts)[3] = tn->path.p;
	const int npts = tn->path.n;

	// profile per tunnel
	static const double weights[4][4] = {
		// round, keyhole, canyon, low
		[E_MAIN] = {3, 4, 2, 1.5},
		[E_LOOP] = {3, 1, 1, 3},
		[E_DROP] = {1, 0, 3, 0},
		[E_POCKET] = {2, 0, 0, 1},
	};
	int prof = PR_ROUND;
	if (shape)
	{
		const double *w = weights[e->kind];
		double		  x = Rf (R) * (w[0] + w[1] + w[2] + w[3]);
		for (int i = 0; i < 4; ++i)
			if (w[i] > 0 && (x -= w[i]) <= 0)
			{
				prof = i;
				break;
			}
	}

	// pillared chamber on one long, flat, straight segment of a main or loop tunnel
	int chamber_seg = -1;
	if (shape && (e->kind == E_MAIN || e->kind == E_LOOP) && Rf (R) < 0.55 && !tn->has_temple)
	{
		int	   best = -1;
		double bl = 0;
		for (int i = 1; i + 2 < npts; ++i)
		{
			const double l = Hyp2 (pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1]);
			if (fabs (pts[i + 1][2] - pts[i][2]) < 2 && l > bl)
				bl = l, best = i;
		}
		if (best > 0 && bl >= 150)
			chamber_seg = best;
	}
	for (int i = 0; i + 1 < npts; ++i)
	{
		const double *A = pts[i], *B = pts[i + 1], run = Hyp2 (B[0] - A[0], B[1] - A[1]);
		if (i == chamber_seg)
		{
			// widen, stand an ice pillar a little off the centreline, and swing the walkway round the other side
			const double ux = (B[0] - A[0]) / run, uy = (B[1] - A[1]) / run, nx = -uy, ny = ux, sd = Rsign (R), ext = 70;
			const double a2[3] = {A[0] - ux * ext, A[1] - uy * ext, A[2] + 0.5 * r}, b2[3] = {B[0] + ux * ext, B[1] + uy * ext, B[2] + 0.5 * r};
			gprim_t		*wq = OTubeF (prims, a2, b2, A[2], B[2], 2.0 * r, 1.25 * r);
			TunnelBase (wq, rough);
			wq->k = 50, wq->facet = 1.0;
			AddSect (prims, A, B, r, prof, rough);
			const double mx = (A[0] + B[0]) / 2, my = (A[1] + B[1]) / 2, z = A[2], pr = Rr (R, 34, 50);
			if (P->decor)
			{
				const double ca[3] = {mx - nx * sd * 40, my - ny * sd * 40, z - 20}, cb[3] = {ca[0], ca[1], z + 2.6 * r};
				Clear (Cone (prims, 1, ca, cb, pr * 1.35, pr), M_CLEARICE, 30, true);
			}
			const double M1[3] = {mx + nx * sd * (pr + 60) - ux * run * 0.25, my + ny * sd * (pr + 60) - uy * run * 0.25, z};
			const double M2[3] = {mx + nx * sd * (pr + 60) + ux * run * 0.25, my + ny * sd * (pr + 60) + uy * run * 0.25, z};
			SegPush (&tn->spines, A, M1);
			SegPush (&tn->spines, M1, M2);
			SegPush (&tn->spines, M2, B);
			continue;
		}
		AddSect (prims, A, B, r, i == 0 || i == npts - 2 ? PR_ROUND : prof, rough);
		SegPush (&tn->spines, A, B);
	}
	// alcoves on the outside of bends
	if (shape && P->nooks)
		for (int k = 0; k < nbends; ++k)
		{
			if (Rf (R) < 0.35)
				continue;
			const int	  bi = bends[k];
			const double *P0 = plan[bi - 1], *P1 = plan[bi], *Q2 = plan[bi + 1];
			const double  u1x = P1[0] - P0[0], u1y = P1[1] - P0[1], u2x = Q2[0] - P1[0], u2y = Q2[1] - P1[1], l1 = Hyp2 (u1x, u1y), l2 = Hyp2 (u2x, u2y);
			const double  ox = u1x / l1 - u2x / l2, oy = u1y / l1 - u2y / l2, ol = Hyp2 (ox, oy) ? Hyp2 (ox, oy) : 1;
			double		  z = zb;
			for (int j = 1; j < nk; ++j)
				if (cum[bi] <= knots[j][0] + 1e-6)
				{
					z = knots[j - 1][1] +
						(knots[j][1] - knots[j - 1][1]) * Clampd ((cum[bi] - knots[j - 1][0]) / Maxd (1e-6, knots[j][0] - knots[j - 1][0]), 0, 1);
					break;
				}
			const double ar = Rr (R, 80, 110), x = P1[0] + ox / ol * (r * 0.9 + ar * 0.4), y = P1[1] + oy / ol * (r * 0.9 + ar * 0.4);
			if (InOtherRoom (m, e->a, e->b, x, y, 120))
				continue;
			const double raised = Rf (R) < 0.3 ? 16 : 0;
			gprim_t		*q = Ell (prims, 0, x, y, z + raised + 30, ar, ar * 0.8, 110, GAtan2 (oy, ox));
			TunnelBase (q, rough);
			q->k = 40, q->amp = 6 * rough, q->has_floor = true, q->floor = z + raised, q->has_ceil = true, q->ceil = z + raised + 110;
		}
	// ice blocks against the walls on wide sections
	if (shape && P->decor)
	{
		double wide = 0;
		for (int i = 0; i < glacier_profiles[prof].n; ++i)
			if (glacier_profiles[prof].s[i].h < 0.9)
				wide = Maxd (wide, glacier_profiles[prof].s[i].rw);
		const double room = wide * r - SPINE_HW - 10;
		for (int i = 1; i + 2 < npts; ++i)
		{
			if (i == chamber_seg || Rf (R) < 0.55 || room < 30)
				continue;
			const double *A = pts[i], *B = pts[i + 1], run = Hyp2 (B[0] - A[0], B[1] - A[1]);
			if (run < 60)
				continue;
			const double ux = (B[0] - A[0]) / run, uy = (B[1] - A[1]) / run, t = Rr (R, 0.3, 0.7), sd = Rsign (R);
			const double hy = Mind (room * 0.5, Rr (R, 18, 30)), off = SPINE_HW + 8 + hy;
			const double x = A[0] + (B[0] - A[0]) * t - uy * sd * off, y = A[1] + (B[1] - A[1]) * t + ux * sd * off;
			const double hx = Rr (R, 30, 50), hz = Rr (R, 22, 34), yaw = GAtan2 (uy, ux) + Rr (R, -0.25, 0.25), pitch = Rr (R, -0.2, 0.2);
			gprim_t		*q = Box (prims, 1, x, y, A[2] + (B[2] - A[2]) * t + 18, hx, hy, hz, yaw, pitch, 0);
			q->mat = M_BLOCK, q->k = 8, q->r = 4, q->decor = true;
		}
	}
	// dead-end spur with a small chamber
	if (shape && P->nooks && (e->kind == E_MAIN || e->kind == E_LOOP) && npts > 4 && Rf (R) < 0.45)
		for (int tries = 0; tries < 6; ++tries)
		{
			const int	  i = Ri (R, 1, npts - 3);
			const double *A = pts[i], *B = pts[i + 1];
			if (i == chamber_seg || fabs (B[2] - A[2]) > 2)
				continue;
			const double run = Hyp2 (B[0] - A[0], B[1] - A[1]), ux = (B[0] - A[0]) / run, uy = (B[1] - A[1]) / run, sd = Rsign (R);
			const double mm[3] = {(A[0] + B[0]) / 2, (A[1] + B[1]) / 2, A[2]};
			const double len = Rr (R, 170, 280), ang = GAtan2 (ux * sd, -uy * sd) + Rr (R, -0.5, 0.5);
			const double end[3] = {mm[0] + GCos (ang) * len, mm[1] + GSin (ang) * len, A[2]};
			const double cr = Rr (R, 100, 130);
			bool		 bad = InOtherRoom (m, e->a, e->b, end[0], end[1], cr + 120) || NearTaken (taken, end[0], end[1], cr + 140);
			for (int j = 0; j < npts && !bad; ++j)
				bad = Hyp2 (pts[j][0] - end[0], pts[j][1] - end[1]) < cr + r + 40;
			if (bad)
				continue;
			const double ta[3] = {mm[0], mm[1], mm[2] + 0.55 * 64}, tb[3] = {end[0], end[1], end[2] + 0.55 * 64};
			TunnelBase (OTubeF (prims, ta, tb, mm[2], end[2], 64, 60), rough);
			const double ey = cr * Rr (R, 0.75, 0.95);
			gprim_t		*q = Ell (prims, 0, end[0], end[1], end[2] + 40, cr, ey, 130, ang);
			TunnelBase (q, rough);
			q->k = 40, q->has_floor = true, q->floor = end[2], q->has_ceil = true, q->ceil = end[2] + 140;
			SegPush (&tn->spines, mm, end);
			break;
		}
	if (P->macro_mode > 0 && e->kind == E_MAIN)
		for (int end = 0; end < 2; ++end)
			if ((end ? b : a)->macro_kind && npts >= 3)
			{
				const int before = prims->n;
				ThroatPrims (m, &tn->path, end != 0, r, rough, prims);
				tn->throat += prims->n > before;
			}
	if (P->macro_mode > 0 && e->merged)
		BreachLobes (m, e, P, r, prims, tn);
	if (P->macro_mode > 0 && !e->merged && e->kind != E_DROP && tn->path.n >= 5)
	{
		const double wall = glacier_profiles[prof].s[0].rw * r;
		tn->weaves = MacroWeaveConnector (m, ei, P, taken, prims, tn, r, wall, rough);
		tn->nooks = MacroConnectorNooks (m, ei, P, taken, prims, tn, r, wall, rough);
	}
	SegsToSpines (&tn->spines, prims, 0);
	TakenPush (taken, &tn->path);
}

/* ---------------- rift gallery ---------------- */

// x^0.7 for x in [0, 1] from square roots only, so every platform rounds it the same way
static double Pow07 (double x)
{
	if (x <= 0)
		return 0;
	// 0.7 = 0.10110011001100... in binary
	static const int bits[] = {1, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1};
	double			 s = x, out = 1;
	for (int i = 0; i < 16; ++i)
	{
		s = sqrt (s);
		if (bits[i])
			out *= s;
	}
	return out;
}

// Rift gallery: a hallway carved outside the rift's far long wall. It climbs from the rift floor at one tip, runs a
// tier up with its centreline wandering in and out of the wall line, so stretches of it are a ledge open to the rift
// and stretches are a sealed corridor with windows, then breaks back into the rift as a drop.
static void RiftGallery (const gnode_t *n, grng_t *R, groom_t *b, double rough, const gtunnel_t *tunnels, int ntunnels, gprims_t *prims)
{
	const double rx = n->R * n->ax, ry = n->R * n->ay, z0 = n->z0, side = b->gallery_side;
	const double rw = 64, rh = 60, climb = 176 / TAN32, lim = rx * 0.82;
	struct
	{
		double gs, zb, dir, ua, v_in, pad;
	} plans[3] = {{-side, z0, 1, -lim, ry * 0.45, 0}, {-side, z0, -1, lim, ry * 0.45, 0}};
	int nplans = 2;
	if (b->ledge.has)
	{
		const gledge_t *lg = &b->ledge;
		const double	dir = lg->ramp_hi ? 1 : -1;
		plans[2].gs = side, plans[2].zb = lg->top, plans[2].dir = dir, plans[2].ua = dir > 0 ? lg->lu0 : lg->lu1;
		plans[2].v_in = fabs (lg->v_in + lg->v_out) / 2, plans[2].pad = 50;
		nplans = 3;
	}
	// tunnel segments outside this room: the gallery must pass over or around them
	struct
	{
		const double *A, *B;
		double		  lo, hi;
	}  *segs = NULL;
	int nsegs = 0, capsegs = 0;
	for (int t = 0; t < ntunnels; ++t)
		for (int s = 0; s < 2; ++s)
		{
			const gpts_t *l = s ? &tunnels[t].upper : &tunnels[t].path;
			for (int i = 0; i + 1 < l->n; ++i)
			{
				const double *A = l->p[i], *B = l->p[i + 1];
				double		  ua, va, ub, vb;
				ToLocal (n, A[0], A[1], &ua, &va);
				ToLocal (n, B[0], B[1], &ub, &vb);
				if (Sq (ua / rx) + Sq (va / ry) < 1.05 && Sq (ub / rx) + Sq (vb / ry) < 1.05)
					continue;
				if (nsegs == capsegs)
				{
					capsegs = capsegs ? capsegs * 2 : 64;
					segs = realloc (segs, (size_t)capsegs * sizeof (*segs));
				}
				segs[nsegs].A = A, segs[nsegs].B = B, segs[nsegs].lo = Mind (A[2], B[2]), segs[nsegs].hi = Maxd (A[2], B[2]);
				nsegs++;
			}
		}
	double (*best)[4] = NULL, (*cur)[4] = NULL;
	int	   best_cost = -1, bestN = 0;
	double best_gs = 0, best_zg = 0;
	for (int tr = 0; tr < 12 && best_cost != 0; ++tr)
	{
		const int	 pi = tr % nplans;
		const double gs = plans[pi].gs, zb = plans[pi].zb, dir = plans[pi].dir, ua = plans[pi].ua, v_in = plans[pi].v_in, pad = plans[pi].pad;
		const double ub = dir * lim, span = (ub - ua) * dir, zg = zb + 176;
		if (span < climb + 300)
			continue;
		const double cc = Rr (R, 58, 80), A = Rr (R, 40, 60), kk = G_TAU / Rr (R, 360, 520), ph = Rf (R) * 6.28;
		const int	 N = (int)Maxd (12, ceil (span / 48));
		int			 cost = 0;
		cur = malloc ((size_t)(N + 1) * sizeof (*cur));
		for (int i = 0; i <= N; ++i)
		{
			const double d = (double)i / N * span, u = ua + dir * d;
			const double e = Pow07 (Mind (Clampd (d / 80, 0, 1), Clampd ((span - d) / 160, 0, 1))); // 0 inside the rift at both ends
			const double wall = ry * sqrt (Maxd (0, 1 - Sq (u / rx)));
			const double v_out = wall + pad + cc + A * GSin (kk * d + ph), v = gs * (v_in * (1 - e) + v_out * e);
			const double z = d < 70 ? zb : d < 70 + climb ? zb + 176 * ((d - 70) / climb) : zg;
			double		 w[2];
			ToWorld (n, u, v, w);
			cur[i][0] = w[0], cur[i][1] = w[1], cur[i][2] = z, cur[i][3] = v_out - wall - pad;
			if (e > 0.5)
				for (int s = 0; s < nsegs; ++s)
				{
					if (SegDist2D (w[0], w[1], segs[s].A[0], segs[s].A[1], segs[s].B[0], segs[s].B[1]) > 150)
						continue;
					if (segs[s].hi + 118 < z || segs[s].lo > z + 140)
						continue;
					if (fabs (segs[s].lo - z) < 20 && fabs (segs[s].hi - z) < 20)
						continue; // a level junction
					cost++;
					break;
				}
		}
		if (best_cost < 0 || cost < best_cost)
		{
			free (best);
			best = cur, best_cost = cost, bestN = N, best_gs = gs, best_zg = zg;
		}
		else
			free (cur);
	}
	free (segs);
	if (best_cost != 0)
	{
		free (best);
		return;
	}
	const int	 N = bestN;
	const double gs = best_gs, zg = best_zg;
	for (int i = 0; i < N; ++i)
	{
		const double *a = best[i], *c = best[i + 1];
		const double  ta[3] = {a[0], a[1], a[2] + 44}, tb[3] = {c[0], c[1], c[2] + 44};
		Noisy (OTubeF (prims, ta, tb, a[2], c[2], rw, rh), 6 * rough, 3 * rough, 26, 1.5, 0.8);
	}
	for (int i = 0; i + 1 < N; ++i)
		Spine (prims, best[i], best[i + 1]);
	// windows where the wall between gallery and rift is thin but intact
	int	   nw = 0;
	double lastw[2] = {0, 0};
	for (int i = 2; i < N - 1 && nw < 4; ++i)
	{
		const double *p = best[i], gap = p[3] - rw;
		if (p[2] < zg - 1 || gap < 12 || gap > 90)
			continue;
		if (nw && Hyp2 (p[0] - lastw[0], p[1] - lastw[1]) < 150)
			continue;
		double pu, pv, q[2];
		ToLocal (n, p[0], p[1], &pu, &pv);
		ToWorld (n, pu, pv - gs * (gap + rw + 40), q);
		const double ta[3] = {p[0], p[1], zg + 52}, tb[3] = {q[0], q[1], zg + 52};
		Noisy (OTube (prims, ta, tb, 40, 24), 3 * rough, 0, 16, 1.4, 0.8);
		lastw[0] = p[0], lastw[1] = p[1], nw++;
	}
	const double *mid = best[(int)floor (N * 0.65)];
	Spot (b, mid[0], mid[1], zg);
	free (best);
}

/* ---------------- windows into the hub ---------------- */

// Short horizontal openings from nearby rooms and tunnels through the ice wall, with the sill above step height so they
// are for looking (and shooting), not walking. Places on the route keep catching sight of the atrium and the icefall.
static bool WinTunnelClear (const gtunnel_t *tunnels, int ntunnels, const double *A, const double *B, double z, int skip)
{
	for (int t = 0; t < ntunnels; ++t)
	{
		if (t == skip)
			continue;
		const gpts_t *l = &tunnels[t].path;
		for (int i = 0; i + 1 < l->n; ++i)
		{
			if (Mind (l->p[i][2], l->p[i + 1][2]) > z + 150 || Maxd (l->p[i][2], l->p[i + 1][2]) < z - 170)
				continue;
			if (SegSegDist2D (A, B, l->p[i], l->p[i + 1]) < 120)
				return false;
		}
	}
	return true;
}
static bool WinRoomClear (const gmission_t *m, const double *A, const double *B, double z, int ex0, int ex1)
{
	for (int i = 0; i < m->nnodes; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		if (i == ex0 || i == ex1 || z > n->z0 + n->H + 40 || z < n->z0 - 140)
			continue;
		if (SegDist2D (n->x, n->y, A[0], A[1], B[0], B[1]) <= n->reff + 50)
			return false;
	}
	return true;
}
static bool WinPortalClear (const gnode_t *n, double x, double y, double z, double r)
{
	for (int k = 0; k < n->nportals; ++k)
		if (fabs (n->portals[k].pos[2] - z) <= 130 && Hyp2 (n->portals[k].pos[0] - x, n->portals[k].pos[1] - y) <= r)
			return false;
	return true;
}

typedef struct
{
	double gap, A[2], B[2], z;
} gwincand_t;

static void WindowPrims (const gmission_t *m, const gtunnel_t *tunnels, const gparams_t *P, grng_t *R, gprims_t *prims)
{
	int hi = -1;
	for (int i = 0; i < m->nnodes && hi < 0; ++i)
		if (m->nodes[i].role == R_HUB)
			hi = i;
	if (hi < 0 || !P->windows)
		return;
	const gnode_t *hub = &m->nodes[hi];
	const double   zlo = hub->z0 + 30, zhi = hub->z0 + hub->H - 130;
	gwincand_t	   cands[GMAX_NODES + GMAX_EDGES];
	int			   nc = 0;
	for (int ni = 0; ni < m->nnodes; ++ni)
	{
		const gnode_t *n = &m->nodes[ni];
		if (ni == hi || n->role == R_POCKET)
			continue;
		const double dx = hub->x - n->x, dy = hub->y - n->y, d = Hyp2 (dx, dy), ux = dx / d, uy = dy / d, lx = -uy, ly = ux;
		const double rn = RadiusAt (n, GAtan2 (uy, ux)), gap = d - rn - hub->R;
		if (gap > 640 || gap < 40)
			continue;
		const double z = n->z0 + Rr (R, 76, 92);
		if (z < zlo || z > zhi)
			continue;
		// try parallel offsets so the window misses the tunnel that joins the two rooms
		static const double fs[7] = {0, 0.25, -0.25, 0.45, -0.45, 0.65, -0.65};
		for (int fi = 0; fi < 7; ++fi)
		{
			const double off = fs[fi] * Mind (rn, hub->R), ax = n->x + lx * off, ay = n->y + ly * off;
			const double ra = sqrt (Maxd (0, rn * rn - off * off)), rh2 = sqrt (Maxd (0, hub->R * hub->R - off * off));
			const double A[2] = {ax + ux * (ra - 70), ay + uy * (ra - 70)}, B[2] = {hub->x + lx * off - ux * (rh2 - 50), hub->y + ly * off - uy * (rh2 - 50)};
			if (!WinPortalClear (n, A[0], A[1], n->z0, 150) || !WinPortalClear (hub, B[0] - ux * 50, B[1] - uy * 50, z - 60, 120))
				continue;
			if (!WinRoomClear (m, A, B, z, ni, hi) || !WinTunnelClear (tunnels, m->nedges, A, B, z, -1))
				continue;
			cands[nc].gap = gap + fabs (fs[fi]) * 120, cands[nc].z = z;
			memcpy (cands[nc].A, A, sizeof (A));
			memcpy (cands[nc].B, B, sizeof (B));
			nc++;
			break;
		}
	}
	for (int ti = 0; ti < m->nedges; ++ti) // a tunnel running past the hub
	{
		const gedge_t *e = &m->edges[ti];
		if (e->a == hi || e->b == hi || e->kind == E_POCKET)
			continue;
		const gpts_t *l = &tunnels[ti].path;
		bool		  have = false;
		for (int i = 2; i + 2 < l->n; ++i)
		{
			const double *p = l->p[i], dx = hub->x - p[0], dy = hub->y - p[1], d = Hyp2 (dx, dy), gap = d - hub->R;
			const double  z = p[2] + Rr (R, 72, 84);
			if (gap < 110 || gap > 360 || z < zlo || z > zhi)
				continue;
			const double ux = dx / d, uy = dy / d, A[2] = {p[0] + ux * 40, p[1] + uy * 40}, B[2] = {hub->x - ux * (hub->R - 50), hub->y - uy * (hub->R - 50)};
			if (!WinRoomClear (m, A, B, z, hi, hi) || !WinTunnelClear (tunnels, m->nedges, A, B, z, ti) ||
				!WinPortalClear (hub, B[0] - ux * 50, B[1] - uy * 50, z - 60, 150))
				continue;
			if (!have || gap < cands[nc].gap)
			{
				have = true;
				cands[nc].gap = gap, cands[nc].z = z;
				memcpy (cands[nc].A, A, sizeof (A));
				memcpy (cands[nc].B, B, sizeof (B));
			}
		}
		if (have)
			nc++;
	}
	for (int i = 1; i < nc; ++i) // stable sort by gap
		for (int j = i; j > 0 && cands[j - 1].gap > cands[j].gap; --j)
		{
			const gwincand_t t = cands[j];
			cands[j] = cands[j - 1], cands[j - 1] = t;
		}
	double to[3][3];
	int	   nw = 0;
	for (int i = 0; i < nc && nw < 3; ++i)
	{
		bool close = false;
		for (int k = 0; k < nw; ++k)
			close |= Hyp2 (to[k][0] - cands[i].B[0], to[k][1] - cands[i].B[1]) < 260 && fabs (to[k][2] - cands[i].z) < 120;
		if (close)
			continue;
		const double rw = Rr (R, 56, 80), rh = Rr (R, 40, 52);
		const double a[3] = {cands[i].A[0], cands[i].A[1], cands[i].z + rh}, b[3] = {cands[i].B[0], cands[i].B[1], cands[i].z + rh};
		gprim_t		*q = OTube (prims, a, b, rw, rh);
		q->k = 20, q->scal = 1.2, q->facet = 0.8;
		to[nw][0] = cands[i].B[0], to[nw][1] = cands[i].B[1], to[nw][2] = cands[i].z, nw++;
	}
}

/* ---------------- field ---------------- */

#define GCELL 16.0
#define GBS	  8 // block edge, samples

typedef struct
{
	double	 ox, oy, oz;
	int		 nx, ny, nz, bx, by, bz;
	float	*f;
	uint8_t *mat;
} ggrid_t;

typedef struct // prim indices per block, compressed rows
{
	int *start, *idx;
} gblocks_t;

static void BlockLists (const ggrid_t *G, const gprims_t *prims, double warp_amp, gblocks_t *out)
{
	const int nb = G->bx * G->by * G->bz;
	out->start = (int *)calloc ((size_t)nb + 1, sizeof (int));
	for (int pass = 0; pass < 2; ++pass)
	{
		int *fill = NULL;
		if (pass)
		{
			for (int i = 0; i < nb; ++i)
				out->start[i + 1] += out->start[i];
			out->idx = (int *)malloc ((size_t)Maxd (1, out->start[nb]) * sizeof (int));
			fill = (int *)malloc ((size_t)nb * sizeof (int));
			memcpy (fill, out->start, (size_t)nb * sizeof (int));
		}
		for (int qi = 0; qi < prims->n; ++qi)
		{
			const gprim_t *q = &prims->v[qi];
			const double   m = q->k + (q->noisy ? q->amp + q->famp + warp_amp : 0) + 2 * GCELL + 24;
			const double   span = GCELL * GBS;
			const int	   i0 = (int)Maxd (0, floor ((q->bb[0] - m - G->ox) / span)), i1 = (int)Mind (G->bx - 1, floor ((q->bb[3] + m - G->ox) / span));
			const int	   j0 = (int)Maxd (0, floor ((q->bb[1] - m - G->oy) / span)), j1 = (int)Mind (G->by - 1, floor ((q->bb[4] + m - G->oy) / span));
			const int	   k0 = (int)Maxd (0, floor ((q->bb[2] - m - G->oz) / span)), k1 = (int)Mind (G->bz - 1, floor ((q->bb[5] + m - G->oz) / span));
			for (int k = k0; k <= k1; ++k)
				for (int j = j0; j <= j1; ++j)
					for (int i = i0; i <= i1; ++i)
					{
						const int id = i + G->bx * (j + G->by * k);
						if (pass)
							out->idx[fill[id]++] = qi;
						else
							out->start[id + 1]++;
					}
		}
		free (fill);
	}
}
static void BlocksFree (gblocks_t *b)
{
	free (b->start);
	free (b->idx);
	memset (b, 0, sizeof (*b));
}

typedef struct // fracture planes by Voronoi cell id
{
	uint32_t *keys;
	double (*planes)[7];
	uint8_t *used;
	int		 cap, n;
} gplanes_t;

// Two cells can share a 32-bit id. exact also matches the cell's seed point (the first three numbers of its plane); without it the
// first cell visited wins, which the older recipes keep because their saved hashes depend on it.
static double *PlaneSlot (gplanes_t *h, const gvor_t *cell, bool exact, bool *fresh)
{
	if ((h->n + 1) * 2 > h->cap)
	{
		gplanes_t g = {0};
		g.cap = h->cap ? h->cap * 2 : 4096;
		g.keys = (uint32_t *)calloc ((size_t)g.cap, sizeof (uint32_t));
		g.planes = (double (*)[7])malloc ((size_t)g.cap * sizeof (*g.planes));
		g.used = (uint8_t *)calloc ((size_t)g.cap, 1);
		for (int i = 0; i < h->cap; ++i)
			if (h->used[i])
			{
				uint32_t s = (h->keys[i] * 2654435761u) & (uint32_t)(g.cap - 1);
				while (g.used[s])
					s = (s + 1) & (uint32_t)(g.cap - 1);
				g.used[s] = 1, g.keys[s] = h->keys[i];
				memcpy (g.planes[s], h->planes[i], sizeof (g.planes[s]));
			}
		g.n = h->n;
		free (h->keys);
		free (h->planes);
		free (h->used);
		*h = g;
	}
	const uint32_t key = cell->id;
	uint32_t	   s = (key * 2654435761u) & (uint32_t)(h->cap - 1);
	while (h->used[s] && (h->keys[s] != key || (exact && (h->planes[s][0] != cell->sx || h->planes[s][1] != cell->sy || h->planes[s][2] != cell->sz))))
		s = (s + 1) & (uint32_t)(h->cap - 1);
	*fresh = !h->used[s];
	if (*fresh)
		h->used[s] = 1, h->keys[s] = key, h->n++;
	return h->planes[s];
}

static double GridAt (const ggrid_t *G, const float *v0, double x, double y, double z) // trilinear
{
	const double gx = (x - G->ox) / GCELL, gy = (y - G->oy) / GCELL, gz = (z - G->oz) / GCELL;
	const int	 i = (int)floor (gx), j = (int)floor (gy), k = (int)floor (gz);
	if (i < 0 || j < 0 || k < 0 || i >= G->nx - 1 || j >= G->ny - 1 || k >= G->nz - 1)
		return -FAR;
	const double fx = gx - i, fy = gy - j, fz = gz - k;
	const size_t sx = 1, sy = (size_t)G->nx, sz = (size_t)G->nx * G->ny, b = i + sy * (j + (size_t)G->ny * k);
	const double c00 = v0[b] + (v0[b + sx] - v0[b]) * fx, c10 = v0[b + sy] + (v0[b + sy + sx] - v0[b + sy]) * fx;
	const double c01 = v0[b + sz] + (v0[b + sz + sx] - v0[b + sz]) * fx, c11 = v0[b + sz + sy] + (v0[b + sz + sy + sx] - v0[b + sz + sy]) * fx;
	const double c0 = c00 + (c10 - c00) * fy, c1 = c01 + (c11 - c01) * fy;
	return c0 + (c1 - c0) * fz;
}

// Field in three passes.
// A: stage-0 air (smooth union of noisy cavities, floor cuts, flat ceilings). Records which samples sit under a floor.
// B: fracture facets: each anisotropic Voronoi cell replaces the surface by a jittered tangent plane, with the change
//    clamped, so walls break into flat panels with sharp creases that dual contouring keeps.
// C: meltwater scallops on walls and ceilings (Voronoi F1 dimples, cusped ridges), then stages 1-4 on top.
// Every pass writes only the samples of its own slab (GBS layers) and reads nothing another slab of the same pass writes, so the
// slabs run in any order on any number of threads with the same result (Terrain_RunSlabs).
typedef struct
{
	ggrid_t			*G;
	const gprims_t	*prims;
	const gparams_t *P;
	const gnoise_t	*g;
	gblocks_t		 L;
	bool			 noise, scal_on;
	double			 warp_amp, macro_warp, macro_bend, margin;
	const float		*v0; // pass B's input, a copy of pass A's output
	uint8_t			*floor_bit, *facw, *scw;
} gfield_t;

static void FieldAir (int BK, void *ctx)
{
	const gfield_t	*const F = (const gfield_t *)ctx;
	ggrid_t			*const G = F->G;
	const gparams_t *const P = F->P;
	const gnoise_t	*const g = F->g;
	const gprims_t	*const prims = F->prims;
	const gblocks_t	 L = F->L;
	const bool		 noise = F->noise;
	const double	 warp_amp = F->warp_amp, macro_warp = F->macro_warp, macro_bend = F->macro_bend, margin = F->margin;
	uint8_t			*const floor_bit = F->floor_bit, *const facw = F->facw, *const scw = F->scw;
		for (int BJ = 0; BJ < G->by; ++BJ)
			for (int BI = 0; BI < G->bx; ++BI)
			{
				const int  bid = BI + G->bx * (BJ + G->by * BK);
				const int *lst = L.idx + L.start[bid], nl = L.start[bid + 1] - L.start[bid];
				for (int k = BK * GBS; k < G->nz && k < BK * GBS + GBS; ++k)
					for (int j = BJ * GBS; j < G->ny && j < BJ * GBS + GBS; ++j)
						for (int i = BI * GBS; i < G->nx && i < BI * GBS + GBS; ++i)
						{
							const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
							double		 v = -FAR;
							int			 m = M_ICE;
							const double p[3] = {G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL};
							double		 dmin = 1e9;
							for (int a = 0; a < nl; ++a)
							{
								const gprim_t *q = &prims->v[lst[a]];
								if (q->stage != 0)
									continue;
								double d = PrimSd (g, p, q);
								if (q->has_ceil)
									d = Maxd (d, p[2] - q->ceil);
								if (q->has_floor)
									d = Maxd (d, q->floor - p[2]);
								if (q->has_fab)
									d = Maxd (d, TubeFloor (p, q) - p[2]);
								if (d < dmin)
									dmin = d;
							}
							if (dmin < 1e8)
							{
								if (fabs (dmin) > margin)
									v = Clampd (-dmin, -FAR, FAR);
								else
								{
									double n1 = 0, w[3] = {0, 0, 0};
									if (noise)
									{
										n1 = Fbm (g, p[0], p[1], p[2]);
										if (warp_amp > 0)
										{
											const double s = 1.0 / 420;
											w[0] = VNoise (g, p[0] * s + 5.2, p[1] * s, p[2] * s) * warp_amp;
											w[1] = VNoise (g, p[0] * s, p[1] * s + 9.1, p[2] * s) * warp_amp;
											w[2] = VNoise (g, p[0] * s, p[1] * s, p[2] * s + 2.7) * warp_amp * 0.35;
										}
									}
									double		 wm[3] = {0, 0, 0}; // macro octave: tapers to nothing within 200 u of the region wall
									if (macro_warp > 0)
									{
										const double sm = 1.0 / 760, sb = 1.0 / 1300;
										const double edge = Mind (Mind (P->half[0] - fabs (p[0]), P->half[1] - fabs (p[1])), P->half[2] - fabs (p[2])) / 200.0;
										double		 dt = 1e9; // distance to the nearest connector tunnel
										for (int a = 0; a < nl; ++a)
										{
											const gprim_t *q = &prims->v[lst[a]];
											if (q->conn && q->stage == 0)
												dt = Mind (dt, PrimSd (g, p, q));
										}
										const double ft = Clampd ((dt - 30) / 270.0, 0.0, 1.0), e1c = Clampd (edge, 0.0, 1.0);
										const double tp = e1c * e1c * (3 - 2 * e1c) * ft * ft * (3 - 2 * ft);
										wm[0] = (VNoise (g, p[0] * sm + 11.7, p[1] * sm + 3.1, p[2] * sm) * macro_warp + VNoise (g, p[0] * sb + 4.3, p[1] * sb + 21.9, p[2] * sb + 7.7) * macro_bend) * tp;
										wm[1] = (VNoise (g, p[0] * sm + 1.9, p[1] * sm + 17.3, p[2] * sm + 6.4) * macro_warp + VNoise (g, p[0] * sb + 15.1, p[1] * sb + 2.6, p[2] * sb + 9.3) * macro_bend) * tp;
										wm[2] = (VNoise (g, p[0] * sm + 8.8, p[1] * sm + 4.6, p[2] * sm + 13.9) * macro_warp * 0.49 + VNoise (g, p[0] * sb + 8.2, p[1] * sb + 12.4, p[2] * sb + 19.5) * macro_bend * 0.49) * tp;
									}
									const double pw[3] = {p[0] + w[0] + wm[0], p[1] + w[1] + wm[1], p[2] + w[2] + wm[2]};
									const double ptw[3] = {p[0] + w[0], p[1] + w[1], p[2] + w[2]}; // fine octave only
									const double pt[3] = {p[0] + w[0] + 0.25 * wm[0], p[1] + w[1] + 0.25 * wm[1], p[2] + w[2]}; // tunnels bend sideways only: headroom stays
									// mostly dips: basins, no humps across walkways
									const double nf =
										noise ? Mind (0.2, VNoise (g, p[0] / 150, p[1] / 150, 3.3) * 0.8 + VNoise (g, p[0] / 56, p[1] / 56, 7.1) * 0.35 - 0.15)
											  : 0;
									double		   best = -1e9;
									const gprim_t *bq = NULL;
									bool		   bfloor = false;
									for (int a = 0; a < nl; ++a)
									{
										const gprim_t *q = &prims->v[lst[a]];
										if (q->stage != 0)
											continue;
										double dw = PrimSd (g, q->noisy ? (macro_warp > 0 && (q->type == GP_TUBE || q->type == GP_OTUBE) ? pt : macro_warp > 0 && !q->mwarp ? ptw : pw) : p, q) + (q->noisy ? q->amp * n1 : 0);
										if (q->has_ceil)
											dw = SMax (dw, p[2] - q->ceil - (q->noisy ? q->amp * 0.4 * n1 : 0), 56);
										double df = -1e9;
										if (q->has_floor)
											df = q->floor + q->famp * nf - p[2];
										if (q->has_fab)
											df = Maxd (df, TubeFloor (p, q) + q->famp * nf - p[2]);
										const double d = Maxd (dw, df);
										if (-d > best)
											best = -d, bq = q, bfloor = df > dw;
										v = SMax (v, -d, q->k);
									}
									if (bq)
									{
										// macro rooms paint their walls by sub-biome; walkable floors stay packed snow
										if (P->macro_mode > 0 && bq->mat != M_ICE && (!bfloor || v <= -56))
											m = bq->mat;
										if (bfloor)
										{
											floor_bit[idx] = 1;
											if (v < 0 && v > -56)
												m = M_GRAVEL;
										}
										facw[idx] = (uint8_t)GRound (Clampd (bq->facet, 0, 2) * 127);
										scw[idx] = (uint8_t)GRound (Clampd (bq->scal, 0, 2) * 127);
									}
								}
							}
							G->f[idx] = (float)Clampd (v, -FAR, FAR);
							G->mat[idx] = (uint8_t)m;
						}
			}
}

static void FieldFacets (int slab, void *ctx)
{
	const gfield_t	*const F = (const gfield_t *)ctx;
	ggrid_t			*const G = F->G;
	const gparams_t *const P = F->P;
	const gnoise_t	*const g = F->g;
	const float		*const v0 = F->v0;
	const uint8_t	*const floor_bit = F->floor_bit, *const facw = F->facw;
	const size_t	 sx = 1, sy = (size_t)G->nx, sz = (size_t)G->nx * G->ny;
	const bool		 macro = P->macro_mode > 0;
	const double	 A0 = (macro ? 28 : 15) * P->facet;
	gplanes_t		 planes = {0}, planes2 = {0}; // a slab keeps its own: a plane depends only on its cell and v0
	const int		 last = macro && slab * GBS + GBS < G->nz - 1 ? slab * GBS + GBS : G->nz - 1; // older recipes: slab 0 does it all, in the old order
	for (int k = slab ? slab * GBS : 1; k < last; ++k)
		for (int j = 1; j < G->ny - 1; ++j)
			for (int i = 1; i < G->nx - 1; ++i)
			{
				const size_t idx = i + sy * (j + (size_t)G->ny * k);
				const double v = v0[idx];
				if (v > 30 || v < -30 || !facw[idx] || floor_bit[idx])
					continue;
				const double gx = v0[idx + sx] - v0[idx - sx], gy = v0[idx + sy] - v0[idx - sy], gz = v0[idx + sz] - v0[idx - sz];
				const double gl = Hyp3 (gx, gy, gz) ? Hyp3 (gx, gy, gz) : 1, up = gz / gl;
				double		 w = facw[idx] / 127.0;
				const bool	 lo = up > 0.25; // near floors facets may only add ice, never cut trenches
				if (up > 0.25)
					w *= Clampd ((0.8 - up) / 0.55, 0, 1);
				if (w <= 0.01)
					continue;
				const double x = G->ox + i * GCELL, y = G->oy + j * GCELL, z = G->oz + k * GCELL;
				gvor_t		 vr;
				Voronoi (g, x, y, z, 132, 132, 84, 911, &vr);
				bool	fresh;
				double *pl = PlaneSlot (&planes, &vr, macro, &fresh);
				if (fresh)
				{
					const double   s0 = vr.sx, s1 = vr.sy, s2 = vr.sz, h = 10;
					double		   nX = GridAt (G, v0, s0 + h, s1, s2) - GridAt (G, v0, s0 - h, s1, s2);
					double		   nY = GridAt (G, v0, s0, s1 + h, s2) - GridAt (G, v0, s0, s1 - h, s2);
					double		   nZ = GridAt (G, v0, s0, s1, s2 + h) - GridAt (G, v0, s0, s1, s2 - h);
					const uint32_t hh = vr.id;
					const double   jx = ((hh & 255) / 255.0 - 0.5) * 0.7, jy = (((hh >> 8) & 255) / 255.0 - 0.5) * 0.7,
								 jz = (((hh >> 16) & 255) / 255.0 - 0.5) * 0.5;
					double nl = Hyp3 (nX, nY, nZ) ? Hyp3 (nX, nY, nZ) : 1;
					nX = nX / nl + jx, nY = nY / nl + jy, nZ = nZ / nl + jz;
					nl = Hyp3 (nX, nY, nZ) ? Hyp3 (nX, nY, nZ) : 1;
					const double plane[7] = {s0, s1, s2, nX / nl, nY / nl, nZ / nl, GridAt (G, v0, s0, s1, s2) + ((hh >> 24) / 255.0 - 0.5) * 10};
					memcpy (pl, plane, sizeof (plane));
				}
				const double pv = pl[6] + (x - pl[0]) * pl[3] + (y - pl[1]) * pl[4] + (z - pl[2]) * pl[5];
				const double A = A0 * w;
				double nv = v + Clampd (pv - v, -A, lo ? 0 : A);
				if (macro && up < 0.35 && v >= -28 && v <= 28)
				{
					// secondary chipped cleavage: smaller panels step the broad planes (never a trench on a floor-ish face)
					gvor_t vr2;
					Voronoi (g, x, y, z, 64, 64, 46, 977, &vr2);
					bool	fresh2;
					double *p2 = PlaneSlot (&planes2, &vr2, macro, &fresh2);
					if (fresh2)
					{
						const double   s0 = vr2.sx, s1 = vr2.sy, s2 = vr2.sz, h = 6;
						double		   nX = GridAt (G, v0, s0 + h, s1, s2) - GridAt (G, v0, s0 - h, s1, s2);
						double		   nY = GridAt (G, v0, s0, s1 + h, s2) - GridAt (G, v0, s0, s1 - h, s2);
						double		   nZ = GridAt (G, v0, s0, s1, s2 + h) - GridAt (G, v0, s0, s1, s2 - h);
						const uint32_t hh = vr2.id;
						const double   jx = ((hh & 255) / 255.0 - 0.5) * 0.9, jy = (((hh >> 8) & 255) / 255.0 - 0.5) * 0.9,
									 jz = (((hh >> 16) & 255) / 255.0 - 0.5) * 0.6;
						double nl = Hyp3 (nX, nY, nZ) ? Hyp3 (nX, nY, nZ) : 1;
						nX = nX / nl + jx, nY = nY / nl + jy, nZ = nZ / nl + jz;
						nl = Hyp3 (nX, nY, nZ) ? Hyp3 (nX, nY, nZ) : 1;
						const double plane[7] = {s0, s1, s2, nX / nl, nY / nl, nZ / nl, GridAt (G, v0, s0, s1, s2) + ((hh >> 24) / 255.0 - 0.5) * 8};
						memcpy (p2, plane, sizeof (plane));
					}
					const double pv2 = p2[6] + (x - p2[0]) * p2[3] + (y - p2[1]) * p2[4] + (z - p2[2]) * p2[5];
					const double B = 9 * w;
					nv += Clampd (pv2 - nv, -B, lo ? 0 : B);
				}
				G->f[idx] = (float)nv;
			}
	free (planes2.keys);
	free (planes2.planes);
	free (planes2.used);
	free (planes.keys);
	free (planes.planes);
	free (planes.used);
}

static void FieldStages (int BK, void *ctx)
{
	const gfield_t	*const F = (const gfield_t *)ctx;
	ggrid_t			*const G = F->G;
	const gparams_t *const P = F->P;
	const gnoise_t	*const g = F->g;
	const gprims_t	*const prims = F->prims;
	const gblocks_t	 L = F->L;
	const bool		 scal_on = F->scal_on;
	const double	 sc_a = 9 * P->scallop;
	const uint8_t	*const floor_bit = F->floor_bit, *const scw = F->scw;
		for (int BJ = 0; BJ < G->by; ++BJ)
			for (int BI = 0; BI < G->bx; ++BI)
			{
				const int  bid = BI + G->bx * (BJ + G->by * BK);
				const int *lst = L.idx + L.start[bid], nl = L.start[bid + 1] - L.start[bid];
				if (!nl)
					continue;
				for (int k = BK * GBS; k < G->nz && k < BK * GBS + GBS; ++k)
					for (int j = BJ * GBS; j < G->ny && j < BJ * GBS + GBS; ++j)
						for (int i = BI * GBS; i < G->nx && i < BI * GBS + GBS; ++i)
						{
							const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
							double		 v = G->f[idx];
							int			 m = G->mat[idx];
							const double p[3] = {G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL};
							if (scal_on && v > -24 && v < 24 && scw[idx] && !floor_bit[idx])
							{
								gvor_t vr;
								Voronoi (g, p[0], p[1], p[2], 70, 70, 52, 313, &vr);
								const double s = 1 - Mind (1, vr.f1 * vr.f1 * 1.6); // dimple depth, cusps where cells meet
								v += sc_a * (scw[idx] / 127.0) * (s - 0.45);
							}
							for (int a = 0; a < nl; ++a)
							{
								const gprim_t *q = &prims->v[lst[a]];
								const int	   st = q->stage;
								if (!st)
									continue;
								const double d = PrimSd (g, p, q);
								if (st == 1)
								{
									if (d < v + q->k)
									{
										const double nv = SMin (v, d, q->k);
										if (d < v)
											m = q->mat;
										v = nv;
									}
								}
								else if (st == 2)
								{
									if (d < v)
										v = d, m = q->mat;
								}
								else if (-d > v)
									v = -d;
							}
							G->f[idx] = (float)Clampd (v, -FAR, FAR);
							G->mat[idx] = (uint8_t)m;
						}
			}
}

static void EvalField (ggrid_t *G, const gprims_t *prims, const gparams_t *P, const gnoise_t *g)
{
	gfield_t	 F = {0};
	const size_t N = (size_t)G->nx * G->ny * G->nz;
	double		 max_amp = 0;
	F.G = G, F.prims = prims, F.P = P, F.g = g;
	F.noise = P->rough > 0;
	F.scal_on = F.noise && P->scallop > 0;
	F.warp_amp = F.noise ? 30 * P->warp : 0;
	for (int i = 0; i < prims->n; ++i)
		if (prims->v[i].noisy)
			max_amp = Maxd (max_amp, prims->v[i].amp + prims->v[i].famp);
	F.macro_warp = F.noise && P->macro_mode > 0 ? 155.0 * P->warp : 0; // round 8: coarse second octave (760 u), cranked so rooms stop reading as primitives
	F.macro_bend = F.noise && P->macro_mode > 0 ? 45.0 * P->warp : 0;  // round 8: broad 1300 u slow-bend sway on top: caverns twist at cavern scale
	BlockLists (G, prims, F.warp_amp + F.macro_warp + F.macro_bend, &F.L);
	F.margin = max_amp + F.warp_amp + F.macro_warp + F.macro_bend + 64;
	F.floor_bit = (uint8_t *)calloc (N, 1), F.facw = (uint8_t *)calloc (N, 1), F.scw = (uint8_t *)calloc (N, 1);

	Terrain_RunSlabs (FieldAir, G->bz, &F, 0.0f, 0.55f);
	if (F.noise && P->facet > 0)
	{
		float *v0 = (float *)malloc (N * sizeof (float));
		memcpy (v0, G->f, N * sizeof (float));
		F.v0 = v0;
		Terrain_RunSlabs (FieldFacets, P->macro_mode > 0 ? G->bz : 1, &F, 0.55f, 0.75f);
		free (v0);
	}
	Terrain_RunSlabs (FieldStages, G->bz, &F, 0.75f, 0.95f);
	free (F.floor_bit);
	free (F.facw);
	free (F.scw);
	BlocksFree (&F.L);
}

// Formation prims go on top of the finished field: decor ice and pools, then the late air and walkways again so
// nothing they add closes a walkway.
static void EvalExtra (ggrid_t *G, const gprims_t *prims, const gprims_t *extra, const gnoise_t *g)
{
	if (!extra->n)
		return;
	gblocks_t L, X;
	BlockLists (G, prims, 0, &L);
	BlockLists (G, extra, 0, &X);
	for (int bid = 0; bid < G->bx * G->by * G->bz; ++bid)
	{
		const int nx = X.start[bid + 1] - X.start[bid];
		if (!nx)
			continue;
		const int BI = bid % G->bx, BJ = (bid / G->bx) % G->by, BK = bid / (G->bx * G->by);
		for (int k = BK * GBS; k < G->nz && k < BK * GBS + GBS; ++k)
			for (int j = BJ * GBS; j < G->ny && j < BJ * GBS + GBS; ++j)
				for (int i = BI * GBS; i < G->nx && i < BI * GBS + GBS; ++i)
				{
					const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
					double		 v = G->f[idx];
					int			 m = G->mat[idx];
					const double p[3] = {G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL};
					for (int a = X.start[bid]; a < X.start[bid + 1]; ++a)
					{
						const gprim_t *q = &extra->v[X.idx[a]];
						const double   d = PrimSd (g, p, q);
						if (q->stage == 1)
						{
							if (d < v + q->k)
							{
								const double nv = SMin (v, d, q->k);
								if (d < v)
									m = q->mat;
								v = nv;
							}
						}
						else if (d < v)
							v = d, m = q->mat;
					}
					for (int a = L.start[bid]; a < L.start[bid + 1]; ++a)
					{
						const gprim_t *q = &prims->v[L.idx[a]];
						if (q->stage < 3)
							continue;
						const double d = PrimSd (g, p, q);
						if (-d > v)
							v = -d;
					}
					G->f[idx] = (float)Clampd (v, -FAR, FAR);
					G->mat[idx] = (uint8_t)m;
				}
	}
	BlocksFree (&L);
	BlocksFree (&X);
}

/* ---------------- formations ---------------- */

typedef struct
{
	double key;
	int	   i;
	double v[6];
} gcand_t;
static int CandDesc (const void *a, const void *b)
{
	const gcand_t *x = (const gcand_t *)a, *y = (const gcand_t *)b;
	if (x->key != y->key)
		return x->key > y->key ? -1 : 1;
	return x->i - y->i;
}
static int CandAsc (const void *a, const void *b)
{
	const gcand_t *x = (const gcand_t *)a, *y = (const gcand_t *)b;
	if (x->key != y->key)
		return x->key < y->key ? -1 : 1;
	return x->i - y->i;
}

typedef struct
{
	const gnode_t *n;
	const groom_t *b;
	double		   placed[16][3];
	int			   nplaced;
} gformctx_t;

static bool FormFree (const gformctx_t *c, double x, double y, double z, double r)
{
	const gnode_t *n = c->n;
	const groom_t *b = c->b;
	for (int i = 0; i < b->spines.n; ++i)
	{
		const double *a = b->spines.s[i], *e = b->spines.s[i] + 3;
		if (fabs (Mind (a[2], e[2]) - z) < 90 && SegDist2D (x, y, a[0], a[1], e[0], e[1]) < r + SPINE_HW + 20)
			return false;
	}
	for (int k = 0; k < n->nportals; ++k)
		if (Hyp2 (x - n->portals[k].inner[0], y - n->portals[k].inner[1]) < r + 110 || Hyp2 (x - n->portals[k].pos[0], y - n->portals[k].pos[1]) < r + 110)
			return false;
	for (int i = 0; i < b->spots.n; ++i)
		if (Hyp2 (x - b->spots.p[i][0], y - b->spots.p[i][1]) < r + 50 && fabs (b->spots.p[i][2] - z) < 100)
			return false;
	if (b->has_lm && Hyp2 (x - b->lm[0], y - b->lm[1]) < r + 150)
		return false;
	if (b->plateau.has && Hyp2 (x - b->plateau.x, y - b->plateau.y) < b->plateau.rp + r + 40)
		return false;
	if (b->has_mound && Hyp2 (x - b->mound[0], y - b->mound[1]) < b->mound[2] + r + 60)
		return false;
	if (b->ledge.has) // the ledge band and its ramp read as a mound; leave them alone
	{
		const gledge_t *lg = &b->ledge;
		r = Maxd (r, 120);
		if (SegDist2D (x, y, lg->ramp_base[0], lg->ramp_base[1], lg->ramp_top[0], lg->ramp_top[1]) < lg->hw + r + 80)
			return false;
		double u, v;
		ToLocal (n, x, y, &u, &v);
		const double Lr = 112 / TAN27;
		if (v * lg->side > lg->v_in * lg->side - r - 70 && u > lg->lu0 - Lr - r - 60 && u < lg->lu1 + Lr + r + 60)
			return false;
	}
	if (b->has_balcony && Hyp2 (x - n->x, y - n->y) > b->balc_rin - r - 40 && z > n->z0 + 60)
		return false;
	for (int i = 0; i < c->nplaced; ++i)
		if (Hyp2 (x - c->placed[i][0], y - c->placed[i][1]) < r + c->placed[i][2] + 60)
			return false;
	return true;
}

// Reads the room's floor and roof heights off the field and grows glacial formations where the topology calls for
// them: icefalls over mounds, frozen pools in basins, icicle clusters under high roofs, hourglass columns in bays.
// Standing cover for the arena-size rooms: piers and broken rib walls on the finished floor. Shambler and vore rooms in the id1,
// mission pack and mod maps hide a quarter to a half of the floor within 512 units of the monster, and put a hidden spot about 140
// units from any exposed one (utw-beta-audit/architecture-review.md). Gaps stay wide enough for a shambler, and walkways, portals,
// decks and kit pieces stay clear; EvalExtra carves the walkways again afterwards.
#define COVER_GAP 112
#define COVER_MAX 26
static double GridFloor (const ggrid_t *G, double x, double y, double zlo, double zhi, double *roof)
{
	const int gi = (int)GRound ((x - G->ox) / GCELL), gj = (int)GRound ((y - G->oy) / GCELL);
	if (gi < 1 || gj < 1 || gi >= G->nx - 1 || gj >= G->ny - 1)
		return -1e18;
	const size_t sz = (size_t)G->nx * G->ny, col = gi + (size_t)G->nx * gj;
	const int	 k0 = (int)Maxd (1, floor ((zlo - G->oz) / GCELL)), k1 = (int)Mind (G->nz - 1, ceil ((zhi - G->oz) / GCELL));
	for (int k = k0; k <= k1; ++k)
	{
		const double a = G->f[col + sz * (k - 1)], c = G->f[col + sz * k];
		if (a >= 0 || c < 0)
			continue;
		int top = k + 1;
		while (top < G->nz - 1 && G->f[col + sz * top] >= 0)
			++top;
		if ((top - k) * GCELL < 130)
			continue; // a crack or a low undercut, not a floor
		*roof = G->oz + top * GCELL;
		return G->oz + (k - 1) * GCELL + GCELL * (-a) / (c - a);
	}
	return -1e18;
}

static void RoomCover (const gnode_t *n, const groom_t *b, const ggrid_t *G, grng_t *R, gprims_t *out)
{
	const double rx = n->R * n->ax, ry = n->R * n->ay, zlo = n->z0 - 240, zhi = n->z0 + 330;
	const int	 want = (int)Clampd (rx * ry / 26000.0, 6, COVER_MAX);
	double		 put[COVER_MAX][3];
	int			 nput = 0;
	for (int t = 0; t < 1600 && nput < want; ++t)
	{
		const double a = Rf (R) * G_TAU, d = 0.1 + 0.8 * Rf (R), pick = Rf (R), size = Rf (R), turn = Rf (R) - 0.5;
		double		 w[2], roof, roof2;
		ToWorld (n, GCos (a) * d * rx, GSin (a) * d * ry, w);
		const double z = GridFloor (G, w[0], w[1], zlo, zhi, &roof);
		if (z < -1e17)
			continue;
		const bool	 pier = pick < 0.30, mound = !pier && pick < 0.58;
		const double r = pier ? 48 + 32 * size : 90 + 60 * size; // half extent
		bool		 ok = SpineClear (&b->spines, w[0], w[1], z, pier || mound ? r : r * 0.8) && PortalClear (n, w[0], w[1], r + 60);
		for (int i = 0; ok && i < b->nplates; ++i)
			ok = Hyp2 (w[0] - b->plates[i][0], w[1] - b->plates[i][1]) >= b->plates[i][2] + r;
		for (int i = 0; ok && i < b->nsocks; ++i)
			ok = Hyp2 (w[0] - b->socks[i].x, w[1] - b->socks[i].y) >= 190 + r;
		for (int i = 0; ok && i < nput; ++i)
			ok = Hyp2 (w[0] - put[i][0], w[1] - put[i][1]) >= put[i][2] + r + COVER_GAP;
		for (int i = 0; ok && i < 8; ++i) // open floor all round, so nothing plugs a passage
		{
			const double q = i * G_TAU / 8, z2 = GridFloor (G, w[0] + GCos (q) * (r + 72), w[1] + GSin (q) * (r + 72), z - 90, z + 90, &roof2);
			ok = z2 > -1e17;
		}
		if (!ok)
			continue;
		put[nput][0] = w[0], put[nput][1] = w[1], put[nput++][2] = r;
		const int mat = SubMat (n); // the room's own rock, so cover belongs to the wall it broke from
		if (pier)
		{
			const double h = roof - z;
			const double p0[3] = {w[0], w[1], z - 40};
			if (h < 480) // up to the roof, waisted
			{
				const double mid[3] = {w[0] + 30 * turn, w[1] - 30 * turn, z + h * 0.5}, p1[3] = {w[0], w[1], z + h + 40};
				Clear (Cone (out, 1, p0, mid, r, r * 0.72), mat, 18, true);
				Clear (Cone (out, 1, p1, mid, r * 1.15, r * 0.72), mat, 18, true);
			}
			else // a broken stump with a shoulder
			{
				const double p1[3] = {w[0] + 60 * turn, w[1] + 40 * turn, z + 180 + 110 * size}, p2[3] = {w[0] + r * 0.8, w[1] - r * 0.4, z + 96};
				Clear (Cone (out, 1, p0, p1, r, r * 0.55), mat, 14, true);
				Clear (Cone (out, 1, p0, p2, r * 0.9, r * 0.5), mat, 14, true);
			}
			continue;
		}
		if (mound) // boulders fallen together: one to stand behind, two to vault
		{
			const double yaw = turn * G_TAU, u = GCos (yaw), v = GSin (yaw), h = 104 + 56 * size;
			Clear (Ell (out, 1, w[0], w[1], z + 0.30 * h, r * 0.62, r * 0.48, 0.70 * h, yaw), mat, 14, true);
			Clear (Ell (out, 1, w[0] + u * r * 0.55, w[1] + v * r * 0.55, z + 12, r * 0.42, r * 0.50, 62 + 20 * size, yaw + 0.9), mat, 14, true);
			Clear (Ell (out, 1, w[0] - v * r * 0.52, w[1] + u * r * 0.52, z + 6, r * 0.38, r * 0.34, 48, yaw - 0.6), mat, 14, true);
			continue;
		}
		// a rib across the line to the middle of the room, broken into slabs of falling height
		const double yaw = GAtan2 (w[1] - n->y, w[0] - n->x) + 1.5707963 + turn, u = GCos (yaw), v = GSin (yaw), end = turn < 0 ? -1 : 1;
		for (int i = -1; i <= 1; ++i)
		{
			const double x = w[0] + u * i * r * 0.62, y = w[1] + v * i * r * 0.62, h = (i * end < 0 ? 88 : i ? 128 : 156) + 40 * size;
			double		 zs = GridFloor (G, x, y, z - 90, z + 90, &roof2);
			if (zs < -1e17)
				zs = z;
			gprim_t *q = Box (out, 1, x - v * i * 12, y + u * i * 12, zs + h / 2 - 20, r * (0.40 + 0.10 * i * turn), 24 + 12 * size + 8 * (i & 1), h / 2 + 20, yaw + 0.5 * i * turn, 0.10 * i, 0.30 * turn);
			q->mat = (uint8_t)mat, q->k = 10, q->r = 5, q->decor = true;
		}
	}
}

static void Formations (const gnode_t *n, groom_t *b, const ggrid_t *G, const gparams_t *P, grng_t *R, gprims_t *out)
{
	if (n->arche == A_ENTRANCE || n->arche == A_EXTRACTION || n->arche == A_POCKET)
		return;
	const double rx = n->R * n->ax, ry = n->R * n->ay, m = Maxd (rx, ry) + 32;
	const int	 i0 = (int)Maxd (1, floor ((n->x - m - G->ox) / GCELL)), i1 = (int)Mind (G->nx - 2, ceil ((n->x + m - G->ox) / GCELL));
	const int	 j0 = (int)Maxd (1, floor ((n->y - m - G->oy) / GCELL)), j1 = (int)Mind (G->ny - 2, ceil ((n->y + m - G->oy) / GCELL));
	if (i1 < i0 || j1 < j0)
		return;
	const int	 W = i1 - i0 + 1, H = j1 - j0 + 1;
	double		*F = (double *)malloc ((size_t)W * H * sizeof (double)), *C = (double *)malloc ((size_t)W * H * sizeof (double));
	double		*S = (double *)calloc ((size_t)W * H, sizeof (double));
	bool		*has = (bool *)calloc ((size_t)W * H, sizeof (bool));
	int			*cells = (int *)malloc ((size_t)W * H * sizeof (int)), ncells = 0;
	const size_t sz = (size_t)G->nx * G->ny;
	for (int j = 0; j < H; ++j)
		for (int i = 0; i < W; ++i)
		{
			const int	 gi = i0 + i, gj = j0 + j;
			const double x = G->ox + gi * GCELL, y = G->oy + gj * GCELL;
			double		 u, v;
			ToLocal (n, x, y, &u, &v);
			const double s = Hyp2 (u / rx, v / ry);
			if (s > 0.95)
				continue;
			const size_t col = gi + (size_t)G->nx * gj;
			for (int k = 1; k < G->nz; ++k)
			{
				const double a = G->f[col + sz * (k - 1)], c = G->f[col + sz * k];
				if (a < 0 && c >= 0)
				{
					const double zf = G->oz + (k - 1) * GCELL + GCELL * (-a) / (c - a);
					if (zf < n->z0 - 80)
						continue;
					double zc = G->oz + (G->nz - 1) * GCELL;
					for (int k2 = k + 1; k2 < G->nz; ++k2)
					{
						const double c1 = G->f[col + sz * k2];
						if (c1 < 0)
						{
							const double c0 = G->f[col + sz * (k2 - 1)];
							zc = G->oz + (k2 - 1) * GCELL + GCELL * c0 / (c0 - c1);
							break;
						}
					}
					F[i + W * j] = zf, C[i + W * j] = zc, S[i + W * j] = s, has[i + W * j] = true;
					cells[ncells++] = i + W * j;
					break;
				}
			}
		}
#define FAT(x, y, out)                                                                                            \
	do                                                                                                            \
	{                                                                                                             \
		const int ii_ = (int)GRound (((x) - G->ox) / GCELL) - i0, jj_ = (int)GRound (((y) - G->oy) / GCELL) - j0; \
		(out) = ii_ >= 0 && jj_ >= 0 && ii_ < W && jj_ < H && has[ii_ + W * jj_];                                 \
		if (out)                                                                                                  \
			ring_z = F[ii_ + W * jj_];                                                                            \
	} while (0)
	double ring_z;
	double rv[16];
	int	   nrv;
#define RING(x, y, r0, r1)                                                    \
	do                                                                        \
	{                                                                         \
		nrv = 0;                                                              \
		for (int k_ = 0; k_ < 16; ++k_)                                       \
		{                                                                     \
			const double a_ = k_ / 16.0 * G_TAU, r_ = (k_ & 1) ? (r1) : (r0); \
			bool		 ok_;                                                 \
			FAT ((x) + GCos (a_) * r_, (y) + GSin (a_) * r_, ok_);            \
			if (ok_)                                                          \
				rv[nrv++] = ring_z;                                           \
		}                                                                     \
	} while (0)
#define CX(c) (G->ox + (i0 + (c) % W) * GCELL)
#define CY(c) (G->oy + (j0 + (c) / W) * GCELL)
	gformctx_t fc = {n, b};
	gcand_t	  *cands = (gcand_t *)malloc ((size_t)Maxd (1, ncells) * sizeof (gcand_t));
	int		   nc;
	bool	   have_icefall = false;

	// 1. mounds -> icefalls (not in the atrium, which has its own)
	if (n->role != R_HUB && P->decor)
	{
		nc = 0;
		for (int t = 0; t < ncells; t += 2)
		{
			const int	 c = cells[t];
			const double x = CX (c), y = CY (c), z = F[c];
			if (C[c] - z < 150 || S[c] > 0.75)
				continue;
			RING (x, y, 128, 192);
			if (nrv < 10)
				continue;
			for (int a = 1; a < nrv; ++a)
				for (int e = a; e > 0 && rv[e - 1] > rv[e]; --e)
				{
					const double tmp = rv[e];
					rv[e] = rv[e - 1], rv[e - 1] = tmp;
				}
			const double med = rv[nrv >> 1], prom = z - med;
			if (prom < 36 || prom > 150)
				continue;
			RING (x, y, 64, 64);
			int low = 0;
			for (int a = 0; a < nrv; ++a)
				low += rv[a] < z - 12;
			if (low < nrv * 0.75)
				continue; // rounded top, not a deck
			const gcand_t cd = {prom, nc, {x, y, z, med, C[c]}};
			cands[nc++] = cd;
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandDesc);
		for (int a = 0; a < nc && !have_icefall; ++a)
		{
			const double *q = cands[a].v;
			if (!FormFree (&fc, q[0], q[1], q[2], 36))
				continue;
			IcefallAt (out, R, q[0], q[1], q[2], q[3], 150, q[4]);
			fc.placed[fc.nplaced][0] = q[0], fc.placed[fc.nplaced][1] = q[1], fc.placed[fc.nplaced++][2] = 110;
			have_icefall = true;
		}
	}
	// 2. basins -> frozen pools
	{
		nc = 0;
		for (int t = 0; t < ncells; t += 2)
		{
			const int	 c = cells[t];
			const double x = CX (c), y = CY (c), z = F[c];
			if (S[c] > 0.85)
				continue;
			RING (x, y, 128, 168);
			if (nrv < 12)
				continue;
			double rim = rv[0];
			for (int a = 1; a < nrv; ++a)
				rim = Mind (rim, rv[a]);
			const double depth = rim - z;
			if (depth < 10)
				continue;
			const gcand_t cd = {depth, nc, {x, y, z, rim}};
			cands[nc++] = cd;
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandDesc);
		int npool = 0;
		for (int a = 0; a < nc && npool < 2; ++a)
		{
			const double *q = cands[a].v;
			if (!FormFree (&fc, q[0], q[1], q[2], 40))
				continue;
			gprim_t *pool = Cyl (out, 2, q[0], q[1], q[3] - 1 - 20, 150, 20);
			pool->mat = M_POOL, pool->r = 0, pool->k = 0;
			fc.placed[fc.nplaced][0] = q[0], fc.placed[fc.nplaced][1] = q[1], fc.placed[fc.nplaced++][2] = 90;
			npool++;
		}
	}
	// 3. high roofs -> icicle clusters, with ice stalagmites under some
	{
		nc = 0;
		for (int t = 0; t < ncells; ++t)
		{
			const int c = cells[t];
			if (C[c] - F[c] > 230 && S[c] < 0.8)
			{
				const gcand_t cd = {C[c] - F[c] + Rf (R) * 40, nc, {(double)c}};
				cands[nc++] = cd;
			}
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandDesc);
		int k = 0;
		for (int a = 0; a < nc && k < 3; ++a)
		{
			const int	 c = (int)cands[a].v[0];
			const double x = CX (c), y = CY (c), z = F[c], cz = C[c];
			bool		 near = false;
			for (int e = 0; e < fc.nplaced; ++e)
				near |= Hyp2 (x - fc.placed[e][0], y - fc.placed[e][1]) < 220;
			if (near)
				continue;
			const int ni = Ri (R, 6, 10);
			for (int e = 0; e < ni; ++e)
			{
				const double an = Rf (R) * G_TAU, d = Rr (R, 0, 70), px = x + GCos (an) * d, py = y + GSin (an) * d;
				const double L = Mind (cz - z - 130, Rr (R, 40, 130) * (1 - d / 110));
				if (L < 24)
					continue;
				const double ca[3] = {px, py, cz + 24}, cb[3] = {px, py, cz - L};
				Clear (Cone (out, 1, ca, cb, Rr (R, 9, 16), 2), M_CLEARICE, 6, true);
				if (Rf (R) < 0.35 && FormFree (&fc, px, py, z, 16))
				{
					const double sa[3] = {px, py, z - 10}, sb[3] = {px, py, z + Rr (R, 18, 44)};
					Clear (Cone (out, 1, sa, sb, Rr (R, 16, 22), 6), M_CLEARICE, 6, true);
				}
			}
			if (fc.nplaced < 16)
				fc.placed[fc.nplaced][0] = x, fc.placed[fc.nplaced][1] = y, fc.placed[fc.nplaced++][2] = 80;
			k++;
		}
	}
	// 4. low-roofed bays near walls -> hourglass ice columns (cover)
	{
		nc = 0;
		for (int t = 0; t < ncells; ++t)
		{
			const int	 c = cells[t];
			const double h = C[c] - F[c];
			if (h > 110 && h < 260 && S[c] > 0.55 && S[c] < 0.85)
			{
				const gcand_t cd = {Rf (R), nc, {(double)c}};
				cands[nc++] = cd;
			}
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandAsc);
		int k = 0;
		for (int a = 0; a < nc && k < 2; ++a)
		{
			const int	 c = (int)cands[a].v[0];
			const double x = CX (c), y = CY (c), z = F[c], cz = C[c];
			if (!FormFree (&fc, x, y, z, 40))
				continue;
			const double mid = z + (cz - z) * Rr (R, 0.4, 0.6), w = Rr (R, 18, 26);
			const double a0[3] = {x, y, z - 20}, a1[3] = {x, y, mid}, b0[3] = {x, y, cz + 30};
			Clear (Cone (out, 1, a0, a1, Rr (R, 40, 52), w), M_CLEARICE, 20, true);
			Clear (Cone (out, 1, b0, a1, Rr (R, 46, 60), w), M_CLEARICE, 20, true);
			if (fc.nplaced < 16)
				fc.placed[fc.nplaced][0] = x, fc.placed[fc.nplaced][1] = y, fc.placed[fc.nplaced++][2] = 52;
			Spot (b, x, y, z);
			k++;
		}
	}
#undef FAT
#undef RING
#undef CX
#undef CY
	free (cands);
	free (F);
	free (C);
	free (S);
	free (has);
	free (cells);
}

/* ---------------- driver ---------------- */

typedef struct
{
	gparams_t  P;
	gmission_t m;
	groom_t	   rooms[GMAX_NODES];
	int		   anchor_node[KARST_CAMPAIGN_ANCHORS];
	double	   anchors[KARST_CAMPAIGN_ANCHORS][3];
	gprims_t   room_prims; // attempt-invariant
	gsock_t	   conn_socks[8]; // round 7: kit mount points laid by connectors (temples), rebuilt every attempt
	int		   nconn_socks;
} gcave_t;

static void Params (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features, gparams_t *P)
{
	if (!relief)
		relief = terrain_relief_defaults;
	memset (P, 0, sizeof (*P));
	P->seed = t->seed;
	P->warp = relief[RELIEF_WARP] / 100.0;
	P->rough = relief[RELIEF_ROUGHNESS] / 100.0;
	P->facet = relief[RELIEF_FRACTURES] ? 1 : 0;
	P->scallop = relief[RELIEF_ICE] ? 1 : 0;
	P->galleries = 3, P->pockets = 1, P->tiers = 3;
	P->loops = P->drops = (features & KARST_FULL_GRAPH) ? 1 : 0;
	P->windows = (features & KARST_FULL_GRAPH) != 0;
	P->rift_galleries = P->terraces = (features & KARST_FULL_GALLERIES) != 0;
	P->shape = (features & KARST_FULL_BENDS) != 0;
	P->nooks = (features & KARST_FULL_POCKETS) != 0;
	P->decor = P->formations = (features & KARST_FULL_COVER) != 0;
	P->braids = (features & KARST_FULL_BYPASSES) != 0;
	P->turn = (int)((t->seed - 1u) & 3);
	for (int a = 0; a < 3; ++a)
		P->half[a] = t->size[a] * TERRAIN_CHUNK_UNITS / 2.0;
	// Only a region wider than drgbox's 7 chunks (the holdout's drgbig shell) changes: drgbox caves stay as they were.
	P->wide_atrium = (features & KARST_GLACIER_ATRIUM) != 0;
	P->tunnel_scale = 1 + 0.25 * ((features >> KARST_LAB_TUBE) & 15);
	P->gallery_scale = 1 + 0.10 * ((features >> KARST_LAB_HALL) & 15);
	P->entry_scale = 1 + 0.25 * ((features >> KARST_LAB_ENTRY) & 15);
	P->hub_override = (features >> KARST_LAB_HUB) & 3;
	P->doglegs = (features >> KARST_LAB_BENDS) & 1;
	P->arrival = (features >> KARST_LAB_ARRIVAL) & 3;
	P->macro_mode = (int)((features >> KARST_LAB_MACRO) & 7);
	if (P->macro_mode > 6)
		P->macro_mode = 0;
	P->big = t->size[0] > 7 || t->size[1] > 7;
	if (P->big)
		P->galleries = 4;
	if (P->macro_mode > 0 && P->half[2] >= 1500.0 && P->tiers < 4)
		P->tiers = 4; // tall macro caves use the whole height: four floors, three steps
	// Eight galleries + hub, entry, exit and one pocket fill GMAX_NODES.
	const int extra = (features >> KARST_LAB_EXTRA) & 7;
	P->galleries += extra > 4 ? 4 : extra;
	if (extra)
	{
		P->loops += extra >= 3 ? 2 : 1;
		P->tiers += extra >= 3;
	}
	// ~1:1 DRG verticality, seen only from the region's height (6 chunks give 1536, 11 give 2816): no extra feature bit
	P->tall_vertical = P->macro_mode > 0 && P->half[2] >= 2400.0;
	if (P->tall_vertical)
	{
		P->tiers = P->galleries >= 5 ? 6 : 5; // four or five full tier drops, entrance to extraction
		P->gallery_scale = Mind (P->gallery_scale, 1.1); // rooms short enough that floors three tiers apart can stack in plan
		P->roomy = P->half[0] >= 3500.0 && P->half[1] >= 3500.0;
		P->tunnel_scale = Mind (P->tunnel_scale, P->roomy ? 1.65 : 1.5); // and tunnels narrow enough to coil between them
	}
	if (P->turn & 1)
	{
		const double h = P->half[0];
		P->half[0] = P->half[1], P->half[1] = h;
	}
}

static void CaveFree (gcave_t *c)
{
	for (int i = 0; i < GMAX_NODES; ++i)
	{
		free (c->rooms[i].spines.s);
		PtsFree (&c->rooms[i].spots);
	}
	free (c->room_prims.v);
	free (c);
}

// Mission, layout and rooms: everything that does not depend on the retry.
static gcave_t *CaveLayoutRank (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features, int rank)
{
	gcave_t *c = (gcave_t *)calloc (1, sizeof (gcave_t));
	Params (t, relief, features, &c->P);
	c->P.layout_rank = rank;
	gmission_t *m = &c->m;
	grng_t		R = Rng (Hash32 (c->P.seed, 1)), LR = Rng (Hash32 (c->P.seed, 2)), MR = Rng (Hash32 (c->P.seed, 3));
	BuildMission (m, &c->P, &R);
	Layout (m, &LR, &c->P);
	MakePortals (m);
	MarkSecondMerged (m, &c->P);
	const int lmi = Ri (&MR, 0, 4);
	for (int i = 0; i < m->nnodes; ++i)
		m->nodes[i].lm_type = (lmi + i * 2) % 5;
	for (int i = 0; i < m->nnodes; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		grng_t		   RR = Rng (Hash32 (Hash32 (c->P.seed, 1000 + n->id), 0));
		groomctx_t	   ctx = {0};
		ctx.m = m, ctx.n = n, ctx.P = &c->P, ctx.R = &RR, ctx.prims = &c->room_prims, ctx.b = &c->rooms[i];
		ctx.rx = n->R * n->ax, ctx.ry = n->R * n->ay, ctx.H = n->H, ctx.z0 = n->z0;
		const int first_prim = c->room_prims.n;
		if (n->arche == A_ATRIUM)
			BuildAtrium (&ctx);
		else
			BuildRoom (&ctx);
		if (n->macro_kind)
			for (int k = first_prim; k < c->room_prims.n; ++k)
				c->room_prims.v[k].mwarp = true;
	}

	// Anchors sit on the room's walkways, nearest its core: walkways are kept clear of landmarks, blocks and
	// formations, so there is always floor under them. The atrium's anchor is already its approach landing.
	for (int i = 0; i < m->nnodes; ++i)
	{
		groom_t		 *b = &c->rooms[i];
		const double *q = b->anchor;
		double		  best = 1e18, pt[3];
		if (m->nodes[i].role == R_HUB)
			continue;
		for (int k = 0; k < b->spines.n; ++k)
		{
			const double *a = b->spines.s[k], *e = b->spines.s[k] + 3;
			const double  dx = e[0] - a[0], dy = e[1] - a[1], l2 = dx * dx + dy * dy;
			const double  tt = l2 > 0 ? Clampd (((q[0] - a[0]) * dx + (q[1] - a[1]) * dy) / l2, 0, 1) : 0;
			const double  x = a[0] + dx * tt, y = a[1] + dy * tt, z = a[2] + (e[2] - a[2]) * tt;
			const double  d = Hyp2 (x - q[0], y - q[1]) + 2 * fabs (z - q[2]);
			if (d < best)
				best = d, pt[0] = x, pt[1] = y, pt[2] = z;
		}
		if (best < 1e17)
			memcpy (b->anchor, pt, sizeof (pt));
	}

	// anchors
	int lower = -1, upper = -1, junction = -1;
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
		c->anchor_node[i] = -1;
	for (int i = 0; i < m->nnodes; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		if (n->role == R_ENTRANCE)
			c->anchor_node[KARST_START] = i;
		else if (n->role == R_HUB)
			c->anchor_node[KARST_APPROACH] = i;
		else if (n->role == R_EXTRACTION)
			c->anchor_node[KARST_EXIT] = i;
		else if (n->role == R_POCKET && c->anchor_node[KARST_SUPPLY] < 0)
			c->anchor_node[KARST_SUPPLY] = i;
		else if (n->role == R_GALLERY)
		{
			if (n->objective)
			{
				if (lower < 0 || n->z0 < m->nodes[lower].z0)
				{
					if (lower >= 0 && upper < 0)
						upper = lower;
					lower = i;
				}
				else if (upper < 0)
					upper = i;
			}
			else if (junction < 0)
				junction = i;
		}
	}
	// fall back to any gallery so every anchor names a room
	for (int i = 0; i < m->nnodes; ++i)
		if (m->nodes[i].role == R_GALLERY)
		{
			if (lower < 0)
				lower = i;
			else if (upper < 0 && i != lower)
				upper = i;
			else if (junction < 0 && i != lower && i != upper)
				junction = i;
		}
	if (upper < 0)
		upper = lower;
	if (junction < 0)
		junction = upper;
	c->anchor_node[KARST_LOWER] = lower;
	c->anchor_node[KARST_UPPER] = c->anchor_node[KARST_RIM] = upper;
	c->anchor_node[KARST_JUNCTION] = junction;
	if (c->anchor_node[KARST_SUPPLY] < 0)
		c->anchor_node[KARST_SUPPLY] = lower;
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		const int k = c->anchor_node[i] >= 0 ? c->anchor_node[i] : 0;
		memcpy (c->anchors[i], c->rooms[k].anchor, sizeof (c->anchors[i]));
	}
	return c;
}
static gcave_t *CaveLayout (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features)
{
	return CaveLayoutRank (t, relief, features, 0);
}

static void GridFrom (const gprims_t *prims, const gcave_t *cv, ggrid_t *G)
{
	double bb[6] = {1e18, 1e18, 1e18, -1e18, -1e18, -1e18};
	for (int i = 0; i < prims->n; ++i)
	{
		const gprim_t *q = &prims->v[i];
		if (q->shaft)
			continue;
		for (int a = 0; a < 3; ++a)
			bb[a] = Mind (bb[a], q->bb[a]), bb[a + 3] = Maxd (bb[a + 3], q->bb[a + 3]);
	}
	bb[0] -= 64, bb[1] -= 64, bb[2] -= 64, bb[3] += 64, bb[4] += 64;
	const gnode_t *ent = &cv->m.nodes[cv->anchor_node[KARST_START] >= 0 ? cv->anchor_node[KARST_START] : 0];
	bb[5] = Maxd (bb[5], ent->z0 + ent->H + 420);
	// keep the outermost lattice samples solid
	for (int a = 0; a < 3; ++a)
	{
		bb[a] = Maxd (bb[a], -cv->P.half[a] + GCELL);
		bb[a + 3] = Mind (bb[a + 3], cv->P.half[a] - 2 * GCELL);
	}
	G->ox = floor (bb[0] / GCELL) * GCELL, G->oy = floor (bb[1] / GCELL) * GCELL, G->oz = floor (bb[2] / GCELL) * GCELL;
	G->nx = (int)Maxd (2, floor ((bb[3] - G->ox) / GCELL) + 1);
	G->ny = (int)Maxd (2, floor ((bb[4] - G->oy) / GCELL) + 1);
	G->nz = (int)Maxd (2, floor ((bb[5] - G->oz) / GCELL) + 1);
	G->bx = (G->nx + GBS - 1) / GBS, G->by = (G->ny + GBS - 1) / GBS, G->bz = (G->nz + GBS - 1) / GBS;
	const size_t N = (size_t)G->nx * G->ny * G->nz;
	G->f = (float *)malloc (N * sizeof (float));
	G->mat = (uint8_t *)malloc (N);
}

static void LatticeOf (const terrain_t *t, int turn, double gx, double gy, double gz, int out[3])
{
	const int x = (int)GRound (gx), y = (int)GRound (gy);
	const int rotated[4][2] = {{x, y}, {-y, x}, {-x, -y}, {y, -x}};
	const int p[3] = {rotated[turn][0], rotated[turn][1], (int)GRound (gz)};
	for (int a = 0; a < 3; ++a)
		out[a] = (p[a] + t->size[a] * TERRAIN_CHUNK_UNITS / 2) / TERRAIN_CELL;
}

static void Stamp (terrain_t *t, const ggrid_t *G, int turn)
{
	for (int k = 0; k < G->nz; ++k)
		for (int j = 0; j < G->ny; ++j)
			for (int i = 0; i < G->nx; ++i)
			{
				const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
				const double v = G->f[idx];
				if (v <= -63.25)
					continue;
				int l[3];
				LatticeOf (t, turn, G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL, l);
				const int sdf = (int)Clampd (GRound (2 * v), -TERRAIN_SDF_MAX, TERRAIN_SDF_MAX);
				Terrain_SetSample (t, l[0], l[1], l[2], sdf, glacier_material[G->mat[idx]]);
			}
}

static void ResetTerrain (terrain_t *t)
{
	const int count = t->size[0] * t->size[1] * t->size[2];
	for (int i = 0; i < count; ++i)
	{
		free (t->chunks[i].sdf);
		free (t->chunks[i].mat);
		t->chunks[i].sdf = NULL;
		t->chunks[i].mat = NULL;
		t->chunks[i].uniform_sdf = -TERRAIN_SDF_MAX;
		t->chunks[i].dirty = 1;
	}
}

static void AnchorPoint (const terrain_t *t, const gcave_t *c, int anchor, int out[3])
{
	const double *a = c->anchors[anchor];
	const int	  off[3] = {(int)GRound (a[0]), (int)GRound (a[1]), (int)GRound (a[2]) + 8};
	Terrain_KarstSlicesPoint (t, off, out);
}

// Every anchor but the rim has floor under it and reaches every other one.
static bool AnchorsConnected (const terrain_t *t, const gcave_t *c)
{
	terrain_nav_t nav;
	int			  stand[KARST_CAMPAIGN_ANCHORS];
	bool		  ok = true;
	Terrain_NavInit (&nav, t);
	Terrain_NavRefreshAll (&nav, t);
	uint16_t *dist = (uint16_t *)malloc ((size_t)nav.count * sizeof (*dist));
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS && ok; ++i)
	{
		int p[3];
		AnchorPoint (t, c, i, p);
		const float feet[3] = {(float)(t->origin[0] + p[0]), (float)(t->origin[1] + p[1]), (float)(t->origin[2] + p[2] + 8)};
		stand[i] = Terrain_NavFindStand (&nav, 0, feet, 1, 1);
		ok = i == KARST_RIM || stand[i] >= 0;
	}
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS && ok; ++i)
	{
		if (i == KARST_RIM)
			continue;
		Terrain_NavFlood (&nav, 0, &stand[i], 1, dist);
		for (int j = 0; j < KARST_CAMPAIGN_ANCHORS && ok; ++j)
			ok = j == KARST_RIM || dist[stand[j]] != TERRAIN_NAV_FAR;
	}
	free (dist);
	Terrain_NavFree (&nav);
	return ok;
}

static void StagesSort (gprims_t *prims)
{
	gprim_t *v = (gprim_t *)malloc ((size_t)Maxd (1, prims->n) * sizeof (gprim_t));
	int		 n = 0;
	for (int st = 0; st <= 4; ++st)
		for (int i = 0; i < prims->n; ++i)
			if (prims->v[i].stage == st)
				v[n++] = prims->v[i];
	free (prims->v);
	prims->v = v;
	prims->n = prims->cap = n;
}

static uint32_t AttemptSeed (const gparams_t *P, uint32_t salt)
{
	const uint32_t s = Hash32 (P->seed, salt);
	return P->attempt ? Hash32 (s, 0x51ce0000u + P->attempt) : s;
}

// Optional lab wireframe, recorded from the geometry being stamped. Each retry
// replaces the previous trace. Nothing here participates in the field hash.
static void TurnXY (int turn, double x, double y, double out[2]);

static void LabChord (terrain_t *t, int turn, const double *a, const double *b)
{
	terrain_plan_t *plan = t->plan;
	if (!plan || plan->num_chords >= 64 || Hyp2 (a[0]-b[0], a[1]-b[1]) < 400)
		return;
	for (int i = 0; i < 2; ++i)
	{
		const double *p = i ? b : a;
		double pos[3];
		TurnXY (turn, p[0], p[1], pos);
		pos[2] = p[2] + 46;
		for (int k = 0; k < 3; ++k)
			plan->chords[plan->num_chords][i][k] = (float)(pos[k] + t->origin[k] + t->size[k] * TERRAIN_CHUNK_UNITS * .5);
	}
	++plan->num_chords;
}

static void LabLine (terrain_t *t, int turn, const double *a, const double *b, uint32_t color, int route)
{
	terrain_plan_t *plan = t->plan;
	if (!plan || plan->count >= TERRAIN_PLAN_LINES)
		return;
	terrain_line_t *line = &plan->lines[plan->count++];
	line->color = color;
	line->route = route;
	for (int i = 0; i < 2; ++i)
	{
		const double *p = i ? b : a;
		double xy[2];
		TurnXY (turn, p[0], p[1], xy);
		for (int k = 0; k < 3; ++k)
			line->p[i][k] = (float)((k == 2 ? p[2] : xy[k]) + t->origin[k] + t->size[k] * TERRAIN_CHUNK_UNITS * 0.5);
	}
}

static void LabBounds (terrain_t *t, int turn, double x, double y, double z, double rx, double ry, double h, double theta, uint32_t color)
{
	double corners[8][3];
	for (int i = 0; i < 8; ++i)
	{
		const double u = i & 1 ? rx : -rx, v = i & 2 ? ry : -ry;
		corners[i][0] = x + GCos (theta) * u - GSin (theta) * v;
		corners[i][1] = y + GSin (theta) * u + GCos (theta) * v;
		corners[i][2] = z + (i & 4 ? h : 0);
		for (int bit = 1; bit <= 4; bit *= 2)
			if (i & bit)
				LabLine (t, turn, corners[i ^ bit], corners[i], color, 0);
	}
}

static void LabWorldPt (const terrain_t *t, int turn, double x, double y, double z, float out[3])
{
	double xy[2];
	TurnXY (turn, x, y, xy);
	out[0] = (float)(xy[0] + t->origin[0] + t->size[0] * TERRAIN_CHUNK_UNITS * 0.5);
	out[1] = (float)(xy[1] + t->origin[1] + t->size[1] * TERRAIN_CHUNK_UNITS * 0.5);
	out[2] = (float)(z + t->origin[2] + t->size[2] * TERRAIN_CHUNK_UNITS * 0.5);
}

static void LabRecordRoom (terrain_t *t, const gcave_t *c, int idx)
{
	terrain_plan_t *plan = t->plan;
	if (!plan || plan->num_rooms >= TERRAIN_PLAN_ROOMS)
		return;
	const gnode_t	  *n = &c->m.nodes[idx];
	const int		   turn = c->P.turn;
	terrain_plan_room_t *r = &plan->rooms[plan->num_rooms++];
	memset (r, 0, sizeof (*r));
	LabWorldPt (t, turn, n->x, n->y, n->z0, r->center);
	r->rx = (float)(n->R * n->ax);
	r->ry = (float)(n->R * n->ay);
	r->h = (float)n->H;
	r->theta = (float)(n->theta + turn * (G_PI * 0.5));
	r->role = n->role;
	r->macro = n->role == R_GALLERY ? n->macro_kind : 0;
	r->subbiome = n->subbiome;
	static const char *const macro_names[MK_COUNT] = {"CLASSIC", "TERRACE", "CATHEDRAL", "WELL", "CHASM", "SHAFT"};
	const char *label = n->role == R_ENTRANCE ? (c->P.arrival == 1 ? "ENTRY:CISTERN" : c->P.arrival == 2 ? "ENTRY:SPLIT" : "ENTRY:SHAFT") :
						n->role == R_HUB ? "HUB:ATRIUM" :
						n->role == R_EXTRACTION ? "EXTRACTION" :
						n->role == R_POCKET ? "SUPPLY POCKET" : macro_names[n->macro_kind];
	char		tagged[sizeof (r->name)];
	static const char *const sub_names[SB_COUNT] = {"CUT", "CREVASSE", "BASALT", "AGARTHA"};
	if (n->role == R_GALLERY && n->macro_kind > 0 && n->subbiome >= 0 && n->subbiome < SB_COUNT)
	{
		// gallery name with its sub-biome, e.g. TERRACE/CUT, CATHEDRAL/BASALT (at most 18 characters)
		tagged[0] = 0;
		strncat (tagged, label, sizeof (tagged) - 1);
		strncat (tagged, "/", sizeof (tagged) - 1 - strlen (tagged));
		strncat (tagged, sub_names[n->subbiome], sizeof (tagged) - 1 - strlen (tagged));
		label = tagged;
	}
	memcpy (r->name, label, Mind ((double)strlen (label), (double)sizeof (r->name) - 1)); // r was zeroed, so it stays terminated

	// Pick an elevated open-air hero viewpoint inside the room looking across its main axis.
	double cands[4][6] = {
		{-0.55, 0.15, 130, 0.35, -0.05, 40}, {0.55, -0.15, 130, -0.35, 0.05, 40},
		{0.0, 0.55, 130, 0.0, -0.25, 40}, {0.0, -0.55, 130, 0.0, 0.25, 40}
	};
	if (n->role == R_GALLERY && n->macro_kind == MK_TERRACE)
	{
		double v[4][6] = {{0.58, 0.28, 235, -0.35, -0.15, -80}, {0.5, -0.28, 230, -0.35, 0.15, -80}, {-0.55, 0.25, 70, 0.35, -0.1, 150}, {0.36, 0.0, 225, -0.5, 0.0, -90}};
		memcpy (cands, v, sizeof (v));
	}
	else if (n->role == R_GALLERY && n->macro_kind == MK_CATHEDRAL)
	{
		double v[4][6] = {{-0.62, 0.12, 140, 0.45, -0.05, 160}, {0.62, -0.12, 140, -0.45, 0.05, 160}, {-0.50, 0.0, 110, 0.50, 0.0, 150}, {0.50, 0.0, 110, -0.50, 0.0, 150}};
		memcpy (cands, v, sizeof (v));
	}
	else if (n->role == R_GALLERY && n->macro_kind == MK_WELL)
	{
		double v[4][6] = {{-0.74, 0.0, 145, 0.25, 0.0, -25}, {0.74, 0.0, 145, -0.25, 0.0, -25}, {0.0, 0.74, 145, 0.0, -0.25, -25}, {0.0, -0.74, 145, 0.0, 0.25, -25}};
		memcpy (cands, v, sizeof (v));
	}
	else if (n->role == R_GALLERY && n->macro_kind == MK_CHASM)
	{
		double v[4][6] = {{-0.55, -0.42, 150, 0.22, 0.12, -70}, {0.55, 0.42, 150, -0.22, -0.12, -70}, {-0.55, 0.42, 140, 0.22, -0.12, -80}, {0.55, -0.42, 140, -0.22, 0.12, -80}};
		memcpy (cands, v, sizeof (v));
	}
	else if (n->role == R_GALLERY && n->macro_kind == MK_SHAFT)
	{
		double v[4][6] = {{0.0, 0.62, 215, 0.0, -0.15, 20}, {0.0, -0.62, 215, 0.0, 0.15, 20}, {0.62, 0.0, 215, -0.15, 0.0, 20}, {-0.62, 0.0, 215, 0.15, 0.0, 20}};
		memcpy (cands, v, sizeof (v));
	}
	float best_eye[3] = {r->center[0], r->center[1], r->center[2] + 64}, best_look[3] = {r->center[0] + 100, r->center[1], r->center[2] + 40};
	float best_clear = -999.0f;
	for (int k = 0; k < 4; ++k)
	{
		double ew[2], lw[2];
		ToWorld (n, cands[k][0] * r->rx, cands[k][1] * r->ry, ew);
		ToWorld (n, cands[k][3] * r->rx, cands[k][4] * r->ry, lw);
		float ep[3], lp[3];
		LabWorldPt (t, turn, ew[0], ew[1], n->z0 + cands[k][2], ep);
		LabWorldPt (t, turn, lw[0], lw[1], n->z0 + cands[k][5], lp);
		float d = Terrain_SampleWorld (t, ep);
		// Keep the room's hero viewpoint outside any prebuilt .bsp kit piece (e.g. scaffold tower posts).
		for (int s = 0; s < c->rooms[idx].nsocks; ++s)
		{
			const gsock_t *so = &c->rooms[idx].socks[s];
			const double   ez = n->z0 + cands[k][2];
			if (Hyp2 (ew[0] - so->x, ew[1] - so->y) < 180.0 && ez > so->z - 32.0 && ez < so->z + 280.0)
				d -= 240.0f;
		}
		if (d > best_clear)
		{
			best_clear = d;
			memcpy (best_eye, ep, sizeof (ep));
			memcpy (best_look, lp, sizeof (lp));
		}
	}
	r->view[0] = best_eye[0], r->view[1] = best_eye[1], r->view[2] = best_eye[2] - 22.0f;
	const double dx = best_look[0] - best_eye[0], dy = best_look[1] - best_eye[1], dz = best_look[2] - best_eye[2];
	r->yaw = (float)(GAtan2 (dy, dx) * 180.0 / G_PI);
	r->pitch = (float)(-GAtan2 (dz, Hyp2 (dx, dy)) * 180.0 / G_PI);
}

static void LabPlan (terrain_t *t, const gcave_t *c, const gtunnel_t *tunnels)
{
	const int turn = c->P.turn;
	t->plan->count = t->plan->num_chords = t->plan->num_rooms = t->plan->num_edges = 0;
	t->plan->macro_mode = c->P.macro_mode;
	memset (t->plan->macro_rooms, 0, sizeof (t->plan->macro_rooms));
	memset (t->plan->macro_tunnels, 0, sizeof (t->plan->macro_tunnels));
	t->plan->macro_merged = 0, t->plan->macro_weaves = t->plan->macro_nooks = t->plan->macro_temples = 0;
	for (int i = 0; i < c->m.nedges; ++i)
		t->plan->macro_merged += c->m.edges[i].merged;
	for (int i = 0; i < c->m.nedges; ++i)
		t->plan->macro_tunnels[0] += tunnels[i].helix, t->plan->macro_tunnels[1] += tunnels[i].stepdrop, t->plan->macro_tunnels[2] += tunnels[i].throat, t->plan->macro_weaves += tunnels[i].weaves, t->plan->macro_nooks += tunnels[i].nooks, t->plan->macro_temples += tunnels[i].has_temple;
	for (int i = 0; i < c->m.nnodes; ++i)
	{
		const gnode_t *n = &c->m.nodes[i];
		if (n->role == R_ENTRANCE)
		{
			const gportal_t *p = &n->portals[n->view_portal];
			t->plan->entry_yaw = (float)(GAtan2 (p->pos[1] - n->y, p->pos[0] - n->x) * 180 / G_PI + turn * 90);
		}
		static const uint32_t macro_color[MK_COUNT] = {0x53bfffffu, 0x38d9a9ffu, 0xb197fcffu, 0xffa94dffu, 0x4dabf7ffu, 0xe7f5ffffu};
		const uint32_t		  color = n->role == R_ENTRANCE ? 0x64ff87ffu : n->role == R_EXTRACTION ? 0xff7088ffu : n->role == R_GALLERY ? macro_color[n->macro_kind] : 0x53bfffffu;
		LabBounds (t, turn, n->x, n->y, n->z0, n->R * n->ax, n->R * n->ay, n->H, n->theta, color);
		LabRecordRoom (t, c, i);
		if (n->role == R_GALLERY)
			t->plan->macro_rooms[n->macro_kind]++;
		if (c->P.macro_mode > 0) // a small vertical diamond at each doorway shows the staggered portal heights
			for (int k = 0; k < n->nportals; ++k)
			{
				const double *p = n->portals[k].pos, d = 32;
				const double  top[3] = {p[0], p[1], p[2] + d}, bot[3] = {p[0], p[1], p[2] - d};
				const double  ring[4][3] = {{p[0] + d, p[1], p[2]}, {p[0], p[1] + d, p[2]}, {p[0] - d, p[1], p[2]}, {p[0], p[1] - d, p[2]}};
				for (int q = 0; q < 4; ++q)
				{
					LabLine (t, turn, top, ring[q], 0xfff36bffu, 1);
					LabLine (t, turn, bot, ring[q], 0xfff36bffu, 1);
					LabLine (t, turn, ring[q], ring[(q + 1) % 4], 0xfff36bffu, 1);
				}
			}
	}
	for (int i = 0; i < c->m.nedges; ++i)
	{
		const gtunnel_t *tn = &tunnels[i];
		const gedge_t	*ge = &c->m.edges[i];
		if (tn->path.n >= 2)
			LabChord (t, turn, tn->path.p[0], tn->path.p[tn->path.n-1]);
		if (t->plan->num_edges < TERRAIN_PLAN_EDGES && ge->a >= 0 && ge->a < t->plan->num_rooms && ge->b >= 0 && ge->b < t->plan->num_rooms)
		{
			terrain_plan_edge_t *pe = &t->plan->edges[t->plan->num_edges++];
			pe->a = ge->a;
			pe->b = ge->b;
			pe->kind = ge->kind;
			if (tn->path.n >= 2)
			{
				const int want = tn->path.n < TERRAIN_PLAN_EDGE_PTS ? tn->path.n : TERRAIN_PLAN_EDGE_PTS;
				pe->npts = want;
				for (int k = 0; k < want; ++k)
				{
					const int idx = (want == 1) ? 0 : (k * (tn->path.n - 1)) / (want - 1);
					LabWorldPt (t, turn, tn->path.p[idx][0], tn->path.p[idx][1], tn->path.p[idx][2], pe->pts[k]);
				}
			}
			else
			{
				const gnode_t *na = &c->m.nodes[ge->a], *nb = &c->m.nodes[ge->b];
				pe->npts = 2;
				LabWorldPt (t, turn, na->x, na->y, na->z0 + 64.0, pe->pts[0]);
				LabWorldPt (t, turn, nb->x, nb->y, nb->z0 + 64.0, pe->pts[1]);
			}
		}
		const uint32_t color = ge->kind == E_MAIN ? 0xffbd44ffu : 0xe594ffffu;
		for (int j = 0; j < tn->spines.n; ++j)
			LabLine (t, turn, tn->spines.s[j], tn->spines.s[j] + 3, color, 1);
	}
}

// Kit mount points (macro caves only): the rooms' own, then a doorway frame at up to two main-route portals of every macro hall.
// They are deterministic functions of the finished layout, taken in room order, and replace any earlier attempt's.
static void PushSocket (const terrain_t *t, int turn, terrain_socket_t *out, int *count, int kind, double x, double y, double z, double yaw, int room)
{
	if (*count >= TERRAIN_MAX_SOCKETS)
		return;
	terrain_socket_t *so = &out[(*count)++];
	LabWorldPt (t, turn, x, y, z, so->pos);
	double deg = yaw * 180.0 / G_PI + turn * 90.0;
	while (deg >= 360.0)
		deg -= 360.0;
	while (deg < 0.0)
		deg += 360.0;
	so->yaw = (float)deg;
	so->kind = kind;
	so->room = room;
}
// Every kit mount point of a finished macro layout (room sockets first, then the doorway frames), layout frame, in emit order.
static int CollectSocks (const gcave_t *c, gsock_t *out, int cap)
{
	int count = 0;
	if (c->P.macro_mode <= 0)
		return 0;
	for (int i = 0; i < c->m.nnodes; ++i)
	{
		const groom_t *b = &c->rooms[i];
		for (int k = 0; k < b->nsocks && count < cap; ++k)
		{
			out[count] = b->socks[k];
			out[count++].room = i;
		}
	}
	for (int k = 0; k < c->nconn_socks && count < cap; ++k) // connector temples, after the rooms' own and before the doorway frames
		out[count++] = c->conn_socks[k];
	for (int i = 0; i < c->m.nnodes; ++i)
	{
		const gnode_t *n = &c->m.nodes[i];
		if (n->role != R_GALLERY || !n->macro_kind)
			continue;
		for (int k = 0, gates = 0; k < n->nportals && gates < 2; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (p->kind != E_MAIN || p->arrival || c->m.edges[p->edge].merged) // a merged breach stays an open natural opening
				continue;
			// a few units inside the doorway, +X along the passage into the room (the portal's dir points inward)
			if (count < cap)
				out[count++] = (gsock_t){p->pos[0] + p->dir[0] * 24, p->pos[1] + p->dir[1] * 24, n->z0 + p->lvl, GAtan2 (p->dir[1], p->dir[0]),
										 n->subbiome == SB_AGARTHA ? TERRAIN_KIT_AGARTHA_GATE : TERRAIN_KIT_BULKHEAD_ARCH, i};
			++gates;
		}
	}
	return count;
}
static void EmitSockets (terrain_t *t, const gcave_t *c)
{
	free (t->sockets);
	t->sockets = NULL;
	t->num_sockets = 0;
	if (c->P.macro_mode <= 0)
		return;
	terrain_socket_t *out = (terrain_socket_t *)calloc (TERRAIN_MAX_SOCKETS, sizeof (*out));
	if (!out)
		return;
	gsock_t	  all[TERRAIN_MAX_SOCKETS + 64];
	const int n = CollectSocks (c, all, (int)(sizeof (all) / sizeof (all[0])));
	int		  count = 0;
	for (int i = 0; i < n; ++i)
		PushSocket (t, c->P.turn, out, &count, all[i].kind, all[i].x, all[i].y, all[i].z, all[i].yaw, all[i].room);
	if (!count)
	{
		free (out);
		return;
	}
	t->sockets = out;
	t->num_sockets = count;
}

// One stretch of a temple's terrain floor in the kit's local frame (x forward, y left): an exact basalt footing whose top is 2 below the
// kit's tread, and the air above it up to 316 over the socket (stage 3), so the walking grid sees the same steps the brushwork has.
static void TempleFloor (gprims_t *prims, const gsock_t *s, double x0, double x1, double y0, double y1, double top)
{
	const double cs = GCos (s->yaw), sn = GSin (s->yaw), cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2, hy = (y1 - y0) / 2;
	const double wx = s->x + cs * cx - sn * cy, wy = s->y + sn * cx + cs * cy;
	gprim_t		*q = Box (prims, 2, wx, wy, s->z + top - 14, hx, hy + 8, 12, s->yaw, 0, 0); // top - 26 .. top - 2
	q->mat = M_BASALT, q->structural = true;
	const double zl = s->z + top - 2;
	q = Box (prims, 3, wx, wy, (zl + s->z + 316) / 2, hx, hy, (s->z + 316 - zl) / 2, s->yaw, 0, 0);
	q->k = 0, q->structural = true;
}

// Socket contact pass (macro caves only): doorway throats stay free of stray rock, kit footings sit on a leveled pad, decks keep headroom.
// Stages 2 and 3 are sorted before the field is evaluated, so these get the fracture pass and the walkways (stage 4) still win.
static void ContactPrims (const gcave_t *c, gprims_t *prims)
{
	gsock_t	  all[TERRAIN_MAX_SOCKETS + 64];
	const int n = CollectSocks (c, all, (int)(sizeof (all) / sizeof (all[0])));
	for (int i = 0; i < n; ++i)
	{
		const gsock_t *s = &all[i];
		gprim_t		  *q;
		switch (s->kind)
		{
		case TERRAIN_KIT_BULKHEAD_ARCH:
		case TERRAIN_KIT_AGARTHA_GATE:
			q = Box (prims, 2, s->x, s->y, s->z - 12, 48, 112, 12, s->yaw, 0, 0); // threshold slab
			q->mat = s->kind == TERRAIN_KIT_AGARTHA_GATE ? M_BASALT : M_SCARRED, q->structural = true;
			q = Box (prims, 3, s->x, s->y, s->z + 74, 52, 76, 70, s->yaw, 0, 0); // throat cut
			q->k = 0, q->structural = true;
			break;
		case TERRAIN_KIT_HEADFRAME:
		case TERRAIN_KIT_AGARTHA_PLINTH:
		case TERRAIN_KIT_AGARTHA_SHRINE:
		{
			const bool head = s->kind == TERRAIN_KIT_HEADFRAME;
			q = Cyl (prims, 2, s->x, s->y, s->z - 15, s->kind == TERRAIN_KIT_AGARTHA_SHRINE ? 104 : 136, 13); // apron, top at -2
			q->mat = head ? M_SCARRED : M_BASALT, q->structural = true;
			q = Cyl (prims, 3, s->x, s->y, s->z + (head ? 102 : 104), 108, head ? 94 : 56); // headroom: +8..+196 / +48..+160
			q->k = 0, q->structural = true;
			break;
		}
		case TERRAIN_KIT_BRIDGE_SPAN:
		case TERRAIN_KIT_GANTRY_DECK:
		{
			const bool bridge = s->kind == TERRAIN_KIT_BRIDGE_SPAN;
			const double hx = bridge ? 184 : 72, hy = bridge ? 76 : 128;
			q = Box (prims, 3, s->x, s->y, s->z + 72, hx, hy, 64, s->yaw, 0, 0); // +8..+136
			q->k = 0, q->structural = true;
			break;
		}
		case TERRAIN_KIT_SCAFFOLD_TOWER:
		{
			const double cs = GCos (s->yaw), sn = GSin (s->yaw);
			q = Cyl (prims, 2, s->x, s->y, s->z - 15, 100, 13); // apron, top at -2
			q->mat = M_SCARRED, q->structural = true;
			q = Cyl (prims, 3, s->x, s->y, s->z + 134, 108, 126); // headroom +8..+260
			q->k = 0, q->structural = true;
			q = Box (prims, 3, s->x - 52 * cs + 98 * sn, s->y - 52 * sn - 98 * cs, s->z + 84, 132, 26, 76, s->yaw, 0, 0); // the -Y stair run, +8..+160
			q->k = 0, q->structural = true;
			break;
		}
		case TERRAIN_KIT_RIM_WALKWAY:
			q = Box (prims, 3, s->x + 38 * GCos (s->yaw), s->y + 38 * GSin (s->yaw), s->z + 64, 112, 66, 56, s->yaw, 0, 0); // +8..+120
			q->k = 0, q->structural = true;
			break;
		case TERRAIN_KIT_STAIR_FLIGHT:
			q = Box (prims, 3, s->x, s->y, s->z + 120, 150, 54, 112, s->yaw, 0, 0); // +8..+232: the whole flight keeps its headroom
			q->k = 0, q->structural = true;
			break;
		case TERRAIN_KIT_TEMPLE_CLOISTER:
		case TERRAIN_KIT_TEMPLE_VAULT:
		{
			// the whole passage is cut clean (only the upper walls and roof edges stay embedded in the ice) on a basalt footing
			const bool vault = s->kind == TERRAIN_KIT_TEMPLE_VAULT;
			q = Box (prims, 2, s->x, s->y, s->z - 12, vault ? 224 : 256, vault ? 180 : 170, 12, s->yaw, 0, 0); // footing, top at 0
			q->mat = M_BASALT, q->structural = true;
			q = Box (prims, 3, s->x, s->y, s->z + (vault ? 102 : 100), vault ? 240 : 264, vault ? 176 : 164, vault ? 98 : 96, s->yaw, 0, 0); // +4..+200 / +196
			q->k = 0, q->structural = true;
			break;
		}
		case TERRAIN_KIT_TEMPLE_STAIRHALL:
		{
			// The terrain under the hall climbs in step with the kit (its surface 2 below each brush tread), so the cave stays walkable
			// on its own terms: lower landing, eight 16 x 32 steps (centre lane), the side-aisle step-ups and perch ledges, upper landing.
			TempleFloor (prims, s, -264, -128, -156, 156, 0);
			for (int i = 0; i < 8; ++i)
				TempleFloor (prims, s, -128 + 32 * i, -96 + 32 * i, -92, 92, 16 * (i + 1));
			for (int sy = -1; sy <= 1; sy += 2)
			{
				for (int j = 0; j < 4; ++j)
					TempleFloor (prims, s, -128 + 24 * j, -104 + 24 * j, sy > 0 ? 92 : -156, sy > 0 ? 156 : -92, 16 * (j + 1));
				TempleFloor (prims, s, -32, 128, sy > 0 ? 92 : -156, sy > 0 ? 156 : -92, 72);
			}
			TempleFloor (prims, s, 128, 264, -156, 156, 128);
			break;
		}
		default:
			break;
		}
	}
}

#ifdef DEBUG_TUNNEL
static double g_dbg_path[GMAX_EDGES][160][3];
static int	   g_dbg_n[GMAX_EDGES];
#endif
static void BuildAttempt (terrain_t *t, gcave_t *c)
{
	gmission_t		*m = &c->m;
	const gparams_t *P = &c->P;
	gnoise_t		 g = {Hash32 (P->seed, 77)};
	gprims_t		 prims = {0};
	for (int i = 0; i < c->room_prims.n; ++i)
		PrimPush (&prims, &c->room_prims.v[i]);
	groom_t rooms[GMAX_NODES]; // per-attempt copies: rift galleries and formations add spots
	for (int i = 0; i < m->nnodes; ++i)
	{
		rooms[i] = c->rooms[i];
		memset (&rooms[i].spines, 0, sizeof (rooms[i].spines));
		memset (&rooms[i].spots, 0, sizeof (rooms[i].spots));
		for (int k = 0; k < c->rooms[i].spines.n; ++k)
			SegPush (&rooms[i].spines, c->rooms[i].spines.s[k], c->rooms[i].spines.s[k] + 3);
		for (int k = 0; k < c->rooms[i].spots.n; ++k)
			PtsPush (&rooms[i].spots, c->rooms[i].spots.p[k][0], c->rooms[i].spots.p[k][1], c->rooms[i].spots.p[k][2]);
	}

	gtunnel_t tunnels[GMAX_EDGES];
	gtaken_t  taken = {0};
	c->nconn_socks = 0;
	for (int e = 0; e < m->nedges; ++e)
	{
		grng_t	  R = Rng (AttemptSeed (P, 5000 + e));
		const int first_conn = prims.n;
		TunnelPrims (m, e, P, &R, &taken, &prims, &tunnels[e]);
		if (P->macro_mode > 0 && tunnels[e].has_temple && c->nconn_socks < 8)
		{
			c->conn_socks[c->nconn_socks++] = tunnels[e].temple;
			++taken.temples;
		}
		if (P->macro_mode > 0)
			for (int k = first_conn; k < prims.n; ++k)
				prims.v[k].conn = true;
	}
#ifdef DEBUG_TUNNEL
	for (int e = 0; e < m->nedges; ++e)
	{
		g_dbg_n[e] = tunnels[e].path.n < 160 ? tunnels[e].path.n : 160;
		memcpy (g_dbg_path[e], tunnels[e].path.p, sizeof (g_dbg_path[0][0]) * g_dbg_n[e]);
	}
#endif
	if (P->rift_galleries)
		for (int i = 0; i < m->nnodes; ++i)
			if (rooms[i].gallery_side)
			{
				grng_t R = Rng (AttemptSeed (P, 9000 + m->nodes[i].id));
				RiftGallery (&m->nodes[i], &R, &rooms[i], P->rough, tunnels, m->nedges, &prims);
			}
	{
		grng_t R = Rng (AttemptSeed (P, 7000));
		WindowPrims (m, tunnels, P, &R, &prims);
	}
	if (P->rough > 0)
		ShatterBlocks (&prims, AttemptSeed (P, 7100));
	if (P->macro_mode > 0)
		ContactPrims (c, &prims);
	StagesSort (&prims);
#ifdef DEBUG_TEMPLE
	if (getenv ("T_POINT"))
	{
		double pt[3];
		sscanf (getenv ("T_POINT"), "%lf,%lf,%lf", &pt[0], &pt[1], &pt[2]);
		fprintf (stderr, " attempt %d prims %d near point:\n", (int)P->attempt, prims.n);
		for (int i = 0; i < prims.n; ++i)
		{
			const double d = PrimSd (&g, pt, &prims.v[i]);
			if (d < 60)
				fprintf (stderr, "   prim %d type %d stage %d mat %d k %.0f conn %d sd %.1f\n", i, prims.v[i].type, prims.v[i].stage, prims.v[i].mat, prims.v[i].k, prims.v[i].conn, d);
		}
	}
#endif

	ggrid_t G;
	GridFrom (&prims, c, &G);
	EvalField (&G, &prims, P, &g);
	if (P->formations)
	{
		gprims_t extra = {0};
		for (int i = 0; i < m->nnodes; ++i)
		{
			grng_t R = Rng (Hash32 (P->seed, 3000 + m->nodes[i].id));
			Formations (&m->nodes[i], &rooms[i], &G, P, &R, &extra);
			if (P->roomy && (m->nodes[i].role == R_GALLERY || m->nodes[i].role == R_HUB))
				RoomCover (&m->nodes[i], &rooms[i], &G, &R, &extra);
		}
		EvalExtra (&G, &prims, &extra, &g);
		free (extra.v);
	}
	Stamp (t, &G, P->turn);
	EmitSockets (t, c);
	if (t->plan)
		LabPlan (t, c, tunnels);

	free (G.f);
	free (G.mat);
	free (prims.v);
	for (int e = 0; e < m->nedges; ++e)
	{
		PtsFree (&tunnels[e].path);
		PtsFree (&tunnels[e].upper);
		PtsFree (&tunnels[e].ambush);
		free (tunnels[e].spines.s);
	}
	for (int i = 0; i < taken.n; ++i)
		PtsFree (&taken.v[i]);
	free (taken.v);
	for (int i = 0; i < m->nnodes; ++i)
	{
		free (rooms[i].spines.s);
		PtsFree (&rooms[i].spots);
	}
}


// sv_terrain.c's KarstFloor for an item: a 32-unit box from 58 above the point finds a floor within 96 below it
static bool AnchorFloorOk (const terrain_t *t, const float p[3])
{
	const float	  mins[3] = {-16, -16, -24}, maxs[3] = {16, 16, 64};
	const float	  from[3] = {p[0], p[1], p[2] + 58}, end[3] = {p[0], p[1], p[2] - 38};
	terrain_hit_t hit;
	if (!Terrain_TraceBox (t, from, mins, maxs, end, &hit) || hit.startsolid || hit.normal[2] < 0.75f)
		return false;
	const float at[3] = {from[0], from[1], from[2] - 96 * hit.fraction + 2};
	return !Terrain_BoxOverlaps (t, at, mins, maxs);
}
static gcave_t *CrewLayout (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features, void (**stamp) (terrain_t *, const gcave_t *, const void *), void **plan);

void Terrain_KarstGlacierLayout (const terrain_t *t, unsigned features, terrain_karst_layout_t *layout)
{
	// a macro cave: the generation that won (possibly after retries or a lower-ranked layout) recorded its own anchors
	if (t && t->has_karst_anchors && !(features & KARST_GLACIER_ROOMS))
	{
		memcpy (layout->point, t->karst_anchors, sizeof (layout->point));
		layout->graph = 0;
		return;
	}
	gcave_t *c = (features & KARST_GLACIER_ROOMS) ? CrewLayout (t, NULL, features, NULL, NULL) : CaveLayout (t, NULL, features);
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		const double *a = c->anchors[i];
		layout->point[i][0] = (int)GRound (a[0]);
		layout->point[i][1] = (int)GRound (a[1]);
		layout->point[i][2] = (int)GRound (a[2]) + 8;
	}
	layout->graph = 0; // one mission graph; the server only logs this
	// a crew cave's stitch can move a floor near an anchor a little (a room floor laid over a cave room): an anchor
	// whose spot fails the server's floor test (sv_terrain.c KarstFloor) moves onto the floor that is there now, read
	// from t's field (the server's generated cave), when that one passes
	if ((features & KARST_GLACIER_ROOMS) && t->chunks)
		for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
		{
			double xy[2];
			TurnXY (c->P.turn, c->anchors[i][0], c->anchors[i][1], xy);
			const double cz = t->origin[2] + t->size[2] * TERRAIN_CHUNK_UNITS / 2.0;
			float		 p[3] = {(float)(t->origin[0] + t->size[0] * TERRAIN_CHUNK_UNITS / 2.0 + xy[0]),
								 (float)(t->origin[1] + t->size[1] * TERRAIN_CHUNK_UNITS / 2.0 + xy[1]), (float)(cz + layout->point[i][2])};
			if (AnchorFloorOk (t, p))
				continue;
			const float z0 = p[2];
			while (p[2] < z0 + 160 && Terrain_SampleWorld (t, p) <= 0)
				p[2] += 4;
			if (Terrain_SampleWorld (t, p) <= 0)
				continue;
			const float top = p[2];
			while (p[2] > top - 200 && Terrain_SampleWorld (t, p) > 0)
				p[2] -= 4;
			if (Terrain_SampleWorld (t, p) > 0)
				continue;
			p[2] += 4 + 8;
			if (AnchorFloorOk (t, p))
				layout->point[i][2] = (int)GRound (p[2] - cz);
		}
	CaveFree (c);
}

void Terrain_GenerateKarstGlacier (terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features)
{
	void (*crew) (terrain_t *, const gcave_t *, const void *) = NULL;
	void	*plan = NULL;
	gcave_t *c = (features & KARST_GLACIER_ROOMS) ? CrewLayout (t, relief, features, &crew, &plan) : CaveLayout (t, relief, features);
	// A tall macro cave whose three retries all leave rooms cut off moves on to the next best layout arrangement (at most three more).
	for (int rank = 0, done = 0; rank < 4 && !done; ++rank)
	{
		if (rank)
		{
			CaveFree (c);
			c = CaveLayoutRank (t, relief, features, rank);
		}
		for (uint32_t attempt = 0; attempt < 3 && !done; ++attempt)
		{
			if (attempt || rank)
				ResetTerrain (t);
			c->P.attempt = attempt;
			terrain_generate_try = rank * 3 + (int)attempt;
			BuildAttempt (t, c);
			if (crew)
				crew (t, c, plan);
			done = AnchorsConnected (t, c);
		}
		if (crew || !c->P.tall_vertical)
			break;
	}
	free (plan);
	t->has_karst_anchors = 0;
	if (c->P.macro_mode > 0 && !crew)
	{
		for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
		{
			t->karst_anchors[i][0] = (int)GRound (c->anchors[i][0]);
			t->karst_anchors[i][1] = (int)GRound (c->anchors[i][1]);
			t->karst_anchors[i][2] = (int)GRound (c->anchors[i][2]) + 8;
		}
		t->has_karst_anchors = 1;
	}
	CaveFree (c);
}

/* ---------------- authored rooms (terrain_rooms.h) ----------------
 *
 * Two isolated templates built from the same primitives as the caves: Bell Foundry and Split Viaduct. Nothing in
 * the recipes above calls this code; it is reached only through Terrain_GenerateGlacierRoom. Rooms are written in
 * a local frame (u east, v north, z up from the floor) and placed by a quarter turn and two mirror flips, so a
 * variant keeps its identity and sightlines. Cover that varies lives in reserved pockets drawn from the variant.
 */
#define RM_DEG(a) ((a) * (G_PI / 180.0))

typedef struct
{
	double ox, oy, z0, rc, rs;
	int	   mu, mv;
} grx_t;

typedef struct
{
	gprims_t		prims;
	grx_t			x;
	grng_t			R;
	double			rough;
	terrain_room_t *out;
	terrain_t *trace;
} groomb_t;

static void RxPt (const grx_t *x, double u, double v, double *X, double *Y)
{
	u *= x->mu, v *= x->mv;
	*X = x->ox + u * x->rc - v * x->rs;
	*Y = x->oy + u * x->rs + v * x->rc;
}
static void RxVec (const grx_t *x, double u, double v, double *X, double *Y)
{
	u *= x->mu, v *= x->mv;
	*X = u * x->rc - v * x->rs;
	*Y = u * x->rs + v * x->rc;
}
static double RxAng (const grx_t *x, double a)
{
	double X, Y;
	RxVec (x, GCos (a), GSin (a), &X, &Y);
	return GAtan2 (Y, X);
}
static void RPoint (groomb_t *b, int idx, double u, double v, double z)
{
	double X, Y;
	RxPt (&b->x, u, v, &X, &Y);
	b->out->point[idx][0] = X, b->out->point[idx][1] = Y, b->out->point[idx][2] = b->x.z0 + z;
	b->out->have_point[idx] = 1;
}
// air primitives: noisy walls, floor clipped at z (relative)
static gprim_t *RAir (groomb_t *b, gprim_t *q, double floor_rel, double famp, double k)
{
	SetNoisy (q, b->x.z0 + floor_rel, 14 * b->rough, famp, k);
	return q;
}
static gprim_t *RSlab (groomb_t *b, double u0, double u1, double v0, double v1, double ztop, double zbot, int mat)
{
	double cx, cy;
	RxPt (&b->x, (u0 + u1) / 2, (v0 + v1) / 2, &cx, &cy);
	gprim_t *q = Box (&b->prims, 2, cx, cy, b->x.z0 + (ztop + zbot) / 2, fabs (u1 - u0) / 2, fabs (v1 - v0) / 2, (ztop - zbot) / 2, RxAng (&b->x, 0), 0, 0);
	q->mat = (uint8_t)mat, q->structural = true;
	return q;
}
static void RWedge (groomb_t *b, double u, double v, double zbase, double du, double dv, double L, double h, double w, double over)
{
	double X, Y, dx, dy;
	RxPt (&b->x, u, v, &X, &Y);
	RxVec (&b->x, du, dv, &dx, &dy);
	gprim_t q = WedgeMake (X, Y, b->x.z0 + zbase, dx, dy, L, h, w, over);
	q.structural = true;
	PrimPush (&b->prims, &q);
}
// an oval tunnel with a flat floor at floor_rel, its axis 40 above the floor
static void RTube (groomb_t *b, double u0, double v0, double u1, double v1, double floor_rel, double rw, double rh)
{
	double a[3], c[3];
	RxPt (&b->x, u0, v0, &a[0], &a[1]);
	RxPt (&b->x, u1, v1, &c[0], &c[1]);
	a[2] = c[2] = b->x.z0 + floor_rel + 40;
	gprim_t *q = OTubeF (&b->prims, a, c, b->x.z0 + floor_rel, b->x.z0 + floor_rel, rw, rh);
	Noisy (q, 8 * b->rough, 4, 24, 1, 1);
}
static void RPocket (groomb_t *b, double u, double v, double floor_rel, double r, double rz)
{
	double X, Y;
	RxPt (&b->x, u, v, &X, &Y);
	gprim_t *q = Ell (&b->prims, 0, X, Y, b->x.z0 + floor_rel + 30, r, r, rz, 0);
	RAir (b, q, floor_rel, 4, 40);
}

static void BuildFoundry (groomb_t *b)
{
	const double R = 640, drill_v = -40, z0 = b->x.z0;
	gprims_t	*P = &b->prims;
	terrain_room_t *out = b->out;
	// the hall: a drum under a dome, so the shelf and the mouths keep headroom near the wall
	gprim_t *q = Cyl (P, 0, b->x.ox, b->x.oy, z0 + 160, R, 170);
	RAir (b, q, 0, 5, 48);
	q = Ell (P, 0, b->x.ox, b->x.oy, z0 + 120, 590, 590, 480, 0);
	RAir (b, q, 0, 5, 64);

	// two entry mouths about 120 degrees apart, each bending 65 degrees toward the exit side behind a long leg
	static const double mouth_deg[2] = {150, 30}, bend_deg[2] = {-65, 65};
	for (int m = 0; m < 2; ++m)
	{
		const double th = RM_DEG (mouth_deg[m]), th2 = th + RM_DEG (bend_deg[m]);
		const double d1[2] = {GCos (th), GSin (th)}, d2[2] = {GCos (th2), GSin (th2)};
		const double s0[2] = {520 * d1[0], 520 * d1[1]}, s1[2] = {920 * d1[0], 920 * d1[1]};
		const double s2[2] = {s1[0] + 300 * d2[0], s1[1] + 300 * d2[1]};
		RTube (b, s0[0], s0[1], s1[0], s1[1], 0, 88, 120);
		RTube (b, s1[0], s1[1], s2[0], s2[1], 0, 88, 120);
		RPocket (b, s1[0], s1[1], 0, 108, 120);
		RPocket (b, s2[0], s2[1], 0, 150, 130);
		RPoint (b, ROOM_PT_FRONT0 + m, s2[0], s2[1], 0);
		RPoint (b, ROOM_PT_MOUTH0 + m, 600 * d1[0], 600 * d1[1], 0);
		// two icicle sites over each run-in, either side of the mouth axis
		for (int i = 0; i < 2; ++i)
		{
			const double r = i ? 500 : 430, lat = i ? -58 : 58;
			const double u = r * d1[0] - lat * d1[1], v = r * d1[1] + lat * d1[0];
			double		 X, Y;
			RxPt (&b->x, u, v, &X, &Y);
			out->trap[out->num_traps][0] = X, out->trap[out->num_traps][1] = Y, out->trap[out->num_traps][2] = z0;
			out->num_traps++;
		}
	}

	// the exit, north past the drill, with a frozen waterfall beside its mouth
	RTube (b, 0, 520, 0, 900, 0, 88, 120);
	RPocket (b, 0, 960, 0, 150, 130);
	RPoint (b, ROOM_PT_EXIT, 0, 960, 0);
	{
		const double side = Rsign (&b->R), lm[2] = {side * 235, 548};
		double		 X, Y, pos[3];
		RxPt (&b->x, lm[0], lm[1], &X, &Y);
		const double p[2] = {X, Y};
		BuildLandmark (NULL, LM_ICEFALL, &b->R, p, P, z0, z0 + 330, pos);
	}

	// the rear shelf at +96: the way in is a tunnel through its back; two ramps leave its ends
	{
		const double span = RM_DEG (76);
		Arc (P, 2, b->x.ox, b->x.oy, 400, 700, RxAng (&b->x, RM_DEG (270)) - span / 2, span, z0 + 96, z0 + 96, z0 - 60, z0 - 60);
		RTube (b, 0, -520, 0, -900, 96, 88, 120);
		RPocket (b, 0, -960, 96, 150, 130);
		RPoint (b, ROOM_PT_PARTY, 0, -960, 96);
		RPoint (b, ROOM_PT_SHELF, 0, -510, 96);
		static const double ends[2] = {232, 308};
		for (int e = 0; e < 2; ++e)
		{
			const double a = RM_DEG (ends[e]), eu = 470 * GCos (a), ev = 470 * GSin (a);
			// toward the shelf: counter-clockwise at the west end, clockwise at the east end
			const double sg = e ? -1 : 1, du = -GSin (a) * sg, dv = GCos (a) * sg, L = 240;
			RWedge (b, eu - L * du, ev - L * dv, 0, du, dv, L, 96, 64, 30);
			RPoint (b, ROOM_PT_SHELF_EXIT0 + e, eu - (L + 10) * du, ev - (L + 10) * dv, 0);
		}
	}

	// the drill's clear core is the open floor itself; two cover islands sit outside it, offset from each other,
	// each drawn inside its own reserved pocket (an arc and a radius band round the drill)
	out->clear_radius = 200;
	RPoint (b, ROOM_PT_OBJECTIVE, 0, drill_v, 0);
	static const double pocket[2][4] = {{190, 215, 320, 380}, {325, 355, 350, 430}}; // degrees from, to; radius from, to
	const int			type = Ri (&b->R, 0, 1);
	for (int i = 0; i < 2; ++i)
	{
		const double th = RM_DEG (Rr (&b->R, pocket[i][0], pocket[i][1])), rho = Rr (&b->R, pocket[i][2], pocket[i][3]);
		const double u = rho * GCos (th), v = drill_v + rho * GSin (th), yaw = RxAng (&b->x, th + G_PI / 2);
		double		 X, Y;
		RxPt (&b->x, u, v, &X, &Y);
		if ((type + i) & 1)
		{
			const double tu = -GSin (th), tv = GCos (th);
			for (int k = -1; k <= 1; k += 2)
			{
				double cx, cy;
				RxPt (&b->x, u + k * 80 * tu, v + k * 80 * tv, &cx, &cy);
				Cyl (P, 2, cx, cy, z0 + 45, 52, 75)->mat = M_BLOCK;
			}
		}
		else
		{
			gprim_t *c = Box (P, 2, X, Y, z0 + 45, 120, 55, 75, yaw, 0, 0);
			c->mat = M_BLOCK, c->r = 16, c->structural = true;
		}
		RPoint (b, ROOM_PT_COVER0 + i, u, v, 0);
	}
}

static void BuildViaduct (groomb_t *b)
{
	gprims_t		*P = &b->prims;
	terrain_room_t *out = b->out;
	const double	 rail = 128, pit = -130;
	out->rail_z = rail, out->trench_z = 0, out->pit_z = pit;
	// one tall hall; every walkable level is solid raised into it
	gprim_t *q = Box (P, 0, b->x.ox, b->x.oy, b->x.z0 + 200, 660, 356, 290, RxAng (&b->x, 0), 0, 0); // rounding 40 makes it 1400 x 792 x 660
	q->r = 40;
	RAir (b, q, pit, 0, 40);
	const double L_rail = rail / TAN27;
	RSlab (b, -720, -440, -420, 420, 0, -300, M_GRAVEL); // west landing
	RSlab (b, 440, 720, -420, 420, 0, -300, M_GRAVEL);	 // common landing
	RSlab (b, -440, 440, -420, -200, 0, -300, M_GRAVEL); // the lower route
	RSlab (b, -300, 300, 250, 420, rail, -300, M_ICE);	 // the rail's level run
	// the rail leaves each landing diagonally, the straight and shorter way; a wall and a low door make the lower route start in the far corner
	RWedge (b, -520, 120, 0, 0.8660254037844386, 0.5, L_rail, rail, 72, 60);
	RWedge (b, 520, 120, 0, -0.8660254037844386, 0.5, L_rail, rail, 72, 60);
	RSlab (b, -452, -436, -292, -196, 200, -300, M_BLOCK);
	RSlab (b, 436, 452, -292, -196, 200, -300, M_BLOCK);
	// two crossovers over the void, and a recovery ramp from its floor to the lower route
	for (int k = -1; k <= 1; k += 2)
		RWedge (b, 130 * k, -200, 0, 0, 1, 450, rail, 64, 10);
	RWedge (b, 0, 60, pit, 0, -1, 260, -pit, 52, 10);
	// the lower route is protected: a parapet on the void side, two baffles forcing a chicane, a roof over its middle
	RSlab (b, -436, -210, -212, -196, 100, -20, M_BLOCK);
	RSlab (b, 210, 436, -212, -196, 100, -20, M_BLOCK);
	RSlab (b, -310, -270, -420, -330, 200, -20, M_BLOCK);
	RSlab (b, 270, 310, -306, -196, 200, -20, M_BLOCK);
	RSlab (b, -340, 340, -420, -232, 250, 150, M_BLOCK);
	// west way in and east way out
	RTube (b, -640, 0, -940, 0, 0, 88, 120);
	RPocket (b, -1000, 0, 0, 150, 130);
	RTube (b, 640, 0, 940, 0, 0, 88, 120);
	RPocket (b, 1000, 0, 0, 150, 130);
	RPoint (b, ROOM_PT_PARTY, -1000, 0, 0);
	RPoint (b, ROOM_PT_OBJECTIVE, 570, 0, 0);
	RPoint (b, ROOM_PT_EXIT, 1000, 0, 0);
	RPoint (b, ROOM_PT_MOUTH0, -520, 120, 0);
	RPoint (b, ROOM_PT_MOUTH1, -440, -356, 0);
	RPoint (b, ROOM_PT_SHELF, 0, 322, rail);
	RPoint (b, ROOM_PT_SHELF_EXIT0, -130, -240, 0);
	RPoint (b, ROOM_PT_SHELF_EXIT1, 130, -240, 0);
	// cover in four reserved pockets: nothing, a low block, or a pair of pillars, each shifted inside its pocket
	static const double pockets[4][4] = {{-610, -510, -310, -170}, {-610, -510, 170, 310}, {510, 610, -310, -170}, {510, 610, 170, 310}};
	for (int i = 0; i < 4; ++i)
	{
		const int	 kind = Ri (&b->R, 0, 2);
		const double u = Rr (&b->R, pockets[i][0], pockets[i][1]), v = Rr (&b->R, pockets[i][2], pockets[i][3]);
		const double turn = Rr (&b->R, -0.4, 0.4);
		double		 X, Y;
		RxPt (&b->x, u, v, &X, &Y);
		if (kind == 1)
		{
			gprim_t *c = Box (P, 2, X, Y, b->x.z0 + 40, 36, 90, 80, RxAng (&b->x, turn), 0, 0);
			c->mat = M_BLOCK, c->r = 14, c->structural = true;
		}
		else if (kind == 2)
			for (int k = -1; k <= 1; k += 2)
			{
				double cx, cy;
				RxPt (&b->x, u, v + k * 60, &cx, &cy);
				Cyl (P, 2, cx, cy, b->x.z0 + 40, 40, 80)->mat = M_BLOCK;
			}
		RPoint (b, ROOM_PT_COVER0 + i, u, v, 0);
	}
}

// Builds the room's primitives and named points; no field is touched. Returns whether the footprint fits t's region
// with its outer samples left solid. b->prims is left for the caller to evaluate or free.
static bool RoomBuild (const terrain_t *t, int kind, unsigned variant, const double at[3], const int relief[RELIEF_PARAM_COUNT],
					   terrain_room_t *out, groomb_t *b, gparams_t *P, double bb[6])
{
	memset (out, 0, sizeof (*out));
	out->kind = kind, out->variant = variant;
	memcpy (out->at, at, sizeof (out->at));
	Params (t, relief, 0, P);
	P->seed = Hash32 (t->seed ^ (variant << 8), (uint32_t)kind);

	static const int rc[4] = {1, 0, -1, 0}, rs[4] = {0, 1, 0, -1};
	memset (b, 0, sizeof (*b));
	b->x.ox = at[0], b->x.oy = at[1], b->x.z0 = at[2];
	b->x.rc = rc[variant & 3], b->x.rs = rs[variant & 3];
	b->x.mu = (variant & 4) ? -1 : 1, b->x.mv = (variant & 8) ? -1 : 1;
	b->R = Rng (Hash32 (variant >> 4, 0x5200u + (uint32_t)kind));
	b->rough = P->rough;
	b->out = out;
	if (kind == TERRAIN_ROOM_FOUNDRY)
		BuildFoundry (b);
	else
		BuildViaduct (b);

	for (int a = 0; a < 3; ++a)
		bb[a] = 1e18, bb[a + 3] = -1e18;
	for (int i = 0; i < b->prims.n; ++i)
		for (int a = 0; a < 3; ++a)
			bb[a] = Mind (bb[a], b->prims.v[i].bb[a]), bb[a + 3] = Maxd (bb[a + 3], b->prims.v[i].bb[a + 3]);
	for (int a = 0; a < 3; ++a)
	{
		bb[a] -= 64, bb[a + 3] += 64;
		out->bounds[a] = bb[a], out->bounds[a + 3] = bb[a + 3];
	}
	out->radius = Maxd (Maxd (fabs (bb[0] - at[0]), fabs (bb[3] - at[0])), Maxd (fabs (bb[1] - at[1]), fabs (bb[4] - at[1])));
	// reject the site when it does not sit inside the region with its outer samples left solid
	bool fits = true;
	for (int a = 0; a < 3; ++a)
	{
		const double half = t->size[a] * TERRAIN_CHUNK_UNITS / 2.0;
		fits = fits && bb[a] > -half + 3 * GCELL && bb[a + 3] < half - 3 * GCELL;
	}
	return fits;
}

// The hall's own floor plan, region-centred: inside it the room replaces the cave outright (no pits through its
// floor, no cave rock in its clear core); outside it the room only adds air to the cave, so cave galleries and
// tunnels that reach the hall open into its wall.
static bool RoomCore (const terrain_room_t *r, double x, double y)
{
	const double dx = x - r->at[0], dy = y - r->at[1];
	if (r->kind == TERRAIN_ROOM_FOUNDRY)
		return dx * dx + dy * dy < 600.0 * 600.0;
	// the viaduct's hall is 1400 x 792 along u; turned an odd number of quarters, u runs along y
	const bool across = (r->variant & 1) != 0;
	const double u = across ? dy : dx, v = across ? dx : dy;
	return fabs (u) < 660 && fabs (v) < 356;
}

// The room's end pockets (arrival, exit, the Foundry's two fronts) keep their own floor too: a cave room under one
// would otherwise eat it.
static bool RoomPocketCore (const terrain_room_t *r, double x, double y)
{
	for (int k = ROOM_PT_PARTY; k <= ROOM_PT_FRONT1; ++k)
		if (k != ROOM_PT_OBJECTIVE && r->have_point[k] && Sq (x - r->point[k][0]) + Sq (y - r->point[k][1]) < 128.0 * 128.0)
			return true;
	return false;
}

// mode 0: the template overwrites every sample it reaches (Terrain_GenerateGlacierRoom). mode 1: the crew stitch,
// replacing inside RoomCore and taking the union of air outside it.
static void RoomStamp (terrain_t *t, const ggrid_t *G, const terrain_room_t *r, int mode)
{
	if (!mode)
	{
		Stamp (t, G, 0);
		return;
	}
	for (int k = 0; k < G->nz; ++k)
		for (int j = 0; j < G->ny; ++j)
			for (int i = 0; i < G->nx; ++i)
			{
				const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
				const double v = G->f[idx], x = G->ox + i * GCELL, y = G->oy + j * GCELL;
				int			 l[3];
				LatticeOf (t, 0, x, y, G->oz + k * GCELL, l);
				const int sdf = (int)Clampd (GRound (2 * v), -TERRAIN_SDF_MAX, TERRAIN_SDF_MAX);
				// the room's floors hold everywhere: three samples of solid under any of its air, so a cave room
				// beneath a walkway or tunnel cannot hole it
				bool floor = false;
				if (v < 0)
					for (int d = 1; d <= 3 && k + d < G->nz && !floor; ++d)
						floor = G->f[idx + (size_t)d * G->nx * G->ny] > 0;
				if (!floor && (mode == 2 || !(RoomCore (r, x, y) || RoomPocketCore (r, x, y))))
				{
					if (v <= -63.25 || sdf <= Terrain_Sample (t, l[0], l[1], l[2], NULL))
						continue;
				}
				Terrain_SetSample (t, l[0], l[1], l[2], sdf, glacier_material[G->mat[idx]]);
			}
}

static void RoomTraps (const terrain_t *t, terrain_room_t *out)
{
	// the ceiling over each icicle site, read back from the written field
	const double centre[3] = {t->origin[0] + t->size[0] * TERRAIN_CHUNK_UNITS / 2.0, t->origin[1] + t->size[1] * TERRAIN_CHUNK_UNITS / 2.0,
							  t->origin[2] + t->size[2] * TERRAIN_CHUNK_UNITS / 2.0};
	for (int i = 0; i < out->num_traps; ++i)
	{
		float p[3] = {(float)(centre[0] + out->trap[i][0]), (float)(centre[1] + out->trap[i][1]), (float)(centre[2] + out->at[2] + 60)};
		while (p[2] < centre[2] + out->at[2] + 900 && Terrain_SampleWorld (t, p) > 0)
			p[2] += 8;
		out->trap[i][2] = p[2] - centre[2];
	}
}

static void RoomEval (terrain_t *t, groomb_t *b, const gparams_t *P, const double bb[6], const terrain_room_t *r, int mode)
{
	StagesSort (&b->prims);
	ggrid_t G;
	G.ox = floor (bb[0] / GCELL) * GCELL, G.oy = floor (bb[1] / GCELL) * GCELL, G.oz = floor (bb[2] / GCELL) * GCELL;
	G.nx = (int)Maxd (2, floor ((bb[3] - G.ox) / GCELL) + 1);
	G.ny = (int)Maxd (2, floor ((bb[4] - G.oy) / GCELL) + 1);
	G.nz = (int)Maxd (2, floor ((bb[5] - G.oz) / GCELL) + 1);
	G.bx = (G.nx + GBS - 1) / GBS, G.by = (G.ny + GBS - 1) / GBS, G.bz = (G.nz + GBS - 1) / GBS;
	const size_t N = (size_t)G.nx * G.ny * G.nz;
	G.f = (float *)malloc (N * sizeof (float));
	G.mat = (uint8_t *)malloc (N);
	gnoise_t g = {Hash32 (P->seed, 77)};
	EvalField (&G, &b->prims, P, &g);
	RoomStamp (t, &G, r, mode);
	free (G.f);
	free (G.mat);
}

int Terrain_GenerateGlacierRoom (terrain_t *t, int kind, unsigned variant, const double at[3], const int relief[RELIEF_PARAM_COUNT], terrain_room_t *out)
{
	if (kind != TERRAIN_ROOM_FOUNDRY && kind != TERRAIN_ROOM_VIADUCT)
		return 0;
	terrain_room_t local;
	if (!out)
		out = &local;
	groomb_t  b;
	gparams_t P;
	double	  bb[6];
	if (!RoomBuild (t, kind, variant, at, relief, out, &b, &P, bb))
	{
		free (b.prims.v);
		return 0;
	}
	RoomEval (t, &b, &P, bb, out, 0);
	free (b.prims.v);
	RoomTraps (t, out);
	return 1;
}

/* ---------------- the crew layout: one authored room stitched into recipe 7 ----------------
 *
 * The room goes where the mission's focal gallery was (the holdout's drill gallery, KARST_UPPER; the survey's
 * junction), pulled toward the region's centre until it fits. Its turn and mirrors are the ones that point its
 * arrival pocket at the cave's start and its exit pocket at the cave's extraction. Everything here is derived from
 * the seed and the region, so every peer that builds the same recipe builds the same plan.
 */
typedef struct
{
	int		 kind;
	unsigned variant;
	double	 at[3];
} gcrew_t;

static int CrewKind (unsigned features)
{
	return (features & KARST_GLACIER_FOUNDRY) ? TERRAIN_ROOM_FOUNDRY : (features & KARST_GLACIER_VIADUCT) ? TERRAIN_ROOM_VIADUCT : TERRAIN_ROOM_NONE;
}

// cave frame (anchors, before the seed's quarter turn) to region frame, and back
static void TurnXY (int turn, double x, double y, double out[2])
{
	switch (turn & 3)
	{
	case 0:
		out[0] = x, out[1] = y;
		break;
	case 1:
		out[0] = -y, out[1] = x;
		break;
	case 2:
		out[0] = -x, out[1] = -y;
		break;
	default:
		out[0] = y, out[1] = -x;
		break;
	}
}

static double Dist2 (const double *a, const double *b)
{
	return Sq (a[0] - b[0]) + Sq (a[1] - b[1]) + Sq (a[2] - b[2]);
}

static bool CrewPlan (const terrain_t *t, const gcave_t *c, unsigned features, const int relief[RELIEF_PARAM_COUNT], gcrew_t *plan, terrain_room_t *room)
{
	const int kind = CrewKind (features);
	if (kind == TERRAIN_ROOM_NONE)
		return false;
	const int turn = c->P.turn;
	const int site = kind == TERRAIN_ROOM_FOUNDRY ? KARST_UPPER : KARST_JUNCTION;
	double	  focal[3], start[3], exit[3];
	TurnXY (turn, c->anchors[site][0], c->anchors[site][1], focal);
	TurnXY (turn, c->anchors[KARST_START][0], c->anchors[KARST_START][1], start);
	TurnXY (turn, c->anchors[KARST_EXIT][0], c->anchors[KARST_EXIT][1], exit);
	focal[2] = c->anchors[site][2], start[2] = c->anchors[KARST_START][2], exit[2] = c->anchors[KARST_EXIT][2];
	// the floor height that keeps the room's vertical extent inside the region (the same for every turn)
	const double half_z = t->size[2] * TERRAIN_CHUNK_UNITS / 2.0;
	double		 zlo, zhi;
	{
		const double   at0[3] = {0, 0, 0};
		terrain_room_t r;
		groomb_t	   b;
		gparams_t	   P;
		double		   bb[6];
		RoomBuild (t, kind, 0, at0, relief, &r, &b, &P, bb);
		free (b.prims.v);
		zlo = ceil ((-half_z + 4 * GCELL - bb[2]) / GCELL) * GCELL, zhi = floor ((half_z - 4 * GCELL - bb[5]) / GCELL) * GCELL;
		if (zlo > zhi)
			return false;
	}
	for (int step = 0; step <= 8; ++step)
	{
		const double s = 1 - step / 8.0;
		const double at[3] = {GRound (focal[0] * s / GCELL) * GCELL, GRound (focal[1] * s / GCELL) * GCELL,
							  Clampd (GRound (focal[2] / GCELL) * GCELL, zlo, zhi)};
		double best = 1e30;
		for (unsigned o = 0; o < 16; ++o)
		{
			const unsigned variant = TERRAIN_ROOM_VARIANT (o & 3, (o >> 2) & 1, (o >> 3) & 1, t->seed & 0xffff);
			terrain_room_t r;
			groomb_t	   b;
			gparams_t	   P;
			double		   bb[6];
			const bool	   fits = RoomBuild (t, kind, variant, at, relief, &r, &b, &P, bb);
			free (b.prims.v);
			if (!fits)
				continue;
			const double score = Dist2 (r.point[ROOM_PT_PARTY], start) + Dist2 (r.point[ROOM_PT_EXIT], exit);
			if (score < best)
			{
				best = score;
				plan->kind = kind, plan->variant = variant;
				memcpy (plan->at, at, sizeof (at));
				*room = r;
			}
		}
		if (best < 1e30)
			return true;
	}
	return false;
}

// Anchors the room took over move to its named points (cave frame); the rest of the cave keeps its own.
static void CrewAnchors (gcave_t *c, const terrain_room_t *r)
{
	const int turn = c->P.turn, inv = (4 - turn) & 3;
	const int site = r->kind == TERRAIN_ROOM_FOUNDRY ? KARST_UPPER : KARST_JUNCTION;
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		double xy[2];
		TurnXY (turn, c->anchors[i][0], c->anchors[i][1], xy);
		const bool inside = RoomCore (r, xy[0], xy[1]) && c->anchors[i][2] > r->bounds[2] && c->anchors[i][2] < r->bounds[5];
		const bool focal = i == site || (site == KARST_UPPER && i == KARST_RIM) || c->anchor_node[i] == c->anchor_node[site];
		// an anchor in one of the room's end pockets would lose its floor to the pocket: it takes the pocket
		int pocket = -1;
		for (int k = ROOM_PT_PARTY; k <= ROOM_PT_FRONT1 && pocket < 0; ++k)
			if (k != ROOM_PT_OBJECTIVE && r->have_point[k] && Sq (xy[0] - r->point[k][0]) + Sq (xy[1] - r->point[k][1]) < 220.0 * 220.0 &&
				fabs (c->anchors[i][2] - r->point[k][2]) < 260)
				pocket = k;
		if (!inside && !focal && pocket < 0)
			continue;
		int pt = ROOM_PT_OBJECTIVE;
		if (!focal && !inside)
			pt = pocket;
		else if (!focal)
			pt = i == KARST_START ? ROOM_PT_PARTY : i == KARST_EXIT ? ROOM_PT_EXIT : i == KARST_APPROACH ? ROOM_PT_SHELF : (i & 1) ? ROOM_PT_COVER0 : ROOM_PT_COVER1;
		TurnXY (inv, r->point[pt][0], r->point[pt][1], c->anchors[i]);
		c->anchors[i][2] = r->point[pt][2];
	}
}

// Tunnels from the room's pockets into the cave: the arrival pocket to the cave's start, the exit pocket to its
// extraction, and every pocket to the nearest anchor the room did not take, so the room joins the cave graph whatever
// the cave did around the hall. A nearest-anchor tunnel that would cross the hall is not dug.
static void CrewTube (groomb_t *b, const double *p, const double *to)
{
	if (b->trace)
		LabLine (b->trace, 0, p, to, 0xffff78ffu, 1);
	const double A[3] = {p[0], p[1], p[2] + 40}, B[3] = {to[0], to[1], to[2] + 40};
	gprim_t		*q = OTubeF (&b->prims, A, B, p[2], to[2], 84, 116);
	Noisy (q, 8 * b->rough, 4, 24, 1, 1);
}

// Keep emergency repairs straight. Bend planned links away from the map edge.
static void CrewApproach (const gcave_t *c, groomb_t *b, const double *p, const double *to)
{
	if (b->trace)
		LabChord (b->trace, 0, p, to);
	const double dx = to[0]-p[0], dy = to[1]-p[1], d = Hyp2 (dx, dy);
	if (!c->P.doglegs || d < 650)
	{
		CrewTube (b, p, to);
		return;
	}
	const double side = (dx*p[1] - dy*p[0] > 0 ? -1 : 1) * Mind (.34, 380/d);
	const double crest = fabs (p[2]-to[2]) < 80 ? Mind (160, .16*d) : 0;
	double knots[2][3];
	for (int i = 0; i < 2; ++i)
	{
		const double f = i ? .65 : .35;
		knots[i][0] = p[0] + f*dx - side*dy;
		knots[i][1] = p[1] + f*dy + side*dx;
		knots[i][2] = p[2] + f*(to[2]-p[2]) + crest;
		for (int k = 0; k < 3; ++k)
			if (fabs (knots[i][k]) + 192 > c->P.half[k])
			{
				CrewTube (b, p, to);
				return;
			}
	}
	CrewTube (b, p, knots[0]);
	CrewTube (b, knots[0], knots[1]);
	CrewTube (b, knots[1], to);
}

static void CrewConnectors (const gcave_t *c, const terrain_room_t *r, groomb_t *b)
{
	static const int pockets[] = {ROOM_PT_PARTY, ROOM_PT_EXIT, ROOM_PT_FRONT0, ROOM_PT_FRONT1};
	const int		 turn = c->P.turn;
	double			 anchor[KARST_CAMPAIGN_ANCHORS][3];
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		TurnXY (turn, c->anchors[i][0], c->anchors[i][1], anchor[i]);
		anchor[i][2] = c->anchors[i][2];
	}
	for (int k = 0; k < 4; ++k)
	{
		const int pt = pockets[k];
		if (!r->have_point[pt])
			continue;
		const double *p = r->point[pt];
		const int	  own = pt == ROOM_PT_PARTY ? KARST_START : pt == ROOM_PT_EXIT ? KARST_EXIT : -1;
		int			  near = -1;
		double		  best = 1e30;
		for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
		{
			const double *a = anchor[i];
			if (i == KARST_RIM || i == own || RoomCore (r, a[0], a[1]))
				continue;
			bool crosses = false;
			for (int s = 1; s < 16 && !crosses; ++s)
				crosses = RoomCore (r, p[0] + (a[0] - p[0]) * s / 16.0, p[1] + (a[1] - p[1]) * s / 16.0);
			const double d = Dist2 (a, p);
			if (crosses || d < 64.0 * 64.0 || d >= best)
				continue;
			best = d, near = i;
		}
		if (own >= 0 && Dist2 (anchor[own], p) >= 64.0 * 64.0)
			CrewApproach (c, b, p, anchor[own]);
		if (near >= 0)
			CrewApproach (c, b, p, anchor[near]);
	}
}

// Anchors the stitch left cut off from the start get a tunnel to the nearest place that is reached (another anchor
// or one of the room's points), up to three rounds. Anchors with no floor are left to the retry.
static void CrewRepair (terrain_t *t, const gcave_t *c, const terrain_room_t *r, const int relief[RELIEF_PARAM_COUNT])
{
	enum { NPTS = KARST_CAMPAIGN_ANCHORS + ROOM_PT_COUNT };
	const double centre[3] = {t->origin[0] + t->size[0] * TERRAIN_CHUNK_UNITS / 2.0, t->origin[1] + t->size[1] * TERRAIN_CHUNK_UNITS / 2.0,
							  t->origin[2] + t->size[2] * TERRAIN_CHUNK_UNITS / 2.0};
	double		 pts[NPTS][3];
	bool		 use[NPTS];
	for (int i = 0; i < NPTS; ++i)
	{
		if (i < KARST_CAMPAIGN_ANCHORS)
		{
			TurnXY (c->P.turn, c->anchors[i][0], c->anchors[i][1], pts[i]);
			pts[i][2] = c->anchors[i][2];
			use[i] = i != KARST_RIM;
		}
		else
		{
			memcpy (pts[i], r->point[i - KARST_CAMPAIGN_ANCHORS], sizeof (pts[i]));
			use[i] = i - KARST_CAMPAIGN_ANCHORS < ROOM_PT_COVER0 && r->have_point[i - KARST_CAMPAIGN_ANCHORS] != 0; // not the cover tops
		}
	}
	for (int round = 0; round < 3; ++round)
	{
		terrain_nav_t nav;
		int			  stand[NPTS];
		Terrain_NavInit (&nav, t);
		Terrain_NavRefreshAll (&nav, t);
		uint16_t *dist = (uint16_t *)malloc ((size_t)nav.count * sizeof (*dist));
		for (int i = 0; i < NPTS; ++i)
		{
			const float feet[3] = {(float)(centre[0] + pts[i][0]), (float)(centre[1] + pts[i][1]), (float)(centre[2] + pts[i][2] + 16)};
			stand[i] = use[i] ? Terrain_NavFindStand (&nav, 0, feet, 1, 1) : -1;
		}
		int cut = 0;
		groomb_t b;
		memset (&b, 0, sizeof (b));
		b.trace = t->plan ? t : NULL;
		if (stand[KARST_START] >= 0)
		{
			Terrain_NavFlood (&nav, 0, &stand[KARST_START], 1, dist);
			for (int i = 0; i < NPTS; ++i)
			{
				if (stand[i] < 0 || dist[stand[i]] != TERRAIN_NAV_FAR)
					continue;
				int	   near = -1;
				double best = 1e30;
				for (int j = 0; j < NPTS; ++j)
					if (stand[j] >= 0 && dist[stand[j]] != TERRAIN_NAV_FAR && Dist2 (pts[i], pts[j]) < best)
						best = Dist2 (pts[i], pts[j]), near = j;
				if (near < 0)
					continue;
				CrewTube (&b, pts[i], pts[near]);
				++cut;
			}
		}
		free (dist);
		Terrain_NavFree (&nav);
		if (cut)
		{
			gparams_t P;
			Params (t, relief, 0, &P);
			P.seed = Hash32 (t->seed ^ 0x7e9a1u, (uint32_t)round);
			double bb[6] = {1e18, 1e18, 1e18, -1e18, -1e18, -1e18};
			for (int i = 0; i < b.prims.n; ++i)
				for (int a = 0; a < 3; ++a)
					bb[a] = Mind (bb[a], b.prims.v[i].bb[a] - 64), bb[a + 3] = Maxd (bb[a + 3], b.prims.v[i].bb[a + 3] + 64);
			for (int a = 0; a < 3; ++a)
			{
				const double half = t->size[a] * TERRAIN_CHUNK_UNITS / 2.0;
				bb[a] = Maxd (bb[a], -half + 2 * GCELL), bb[a + 3] = Mind (bb[a + 3], half - 3 * GCELL);
			}
			RoomEval (t, &b, &P, bb, r, 2);
		}
		free (b.prims.v);
		if (!cut)
			break;
	}
}

static void CrewStamp (terrain_t *t, const gcave_t *c, const gcrew_t *plan, const int relief[RELIEF_PARAM_COUNT])
{
	terrain_room_t r;
	groomb_t	   b;
	gparams_t	   P;
	double		   bb[6];
	RoomBuild (t, plan->kind, plan->variant, plan->at, relief, &r, &b, &P, bb); // the plan already checked the fit
	{
		if (t->plan)
		{
			const double *d = r.bounds;
			LabBounds (t, 0, (d[0]+d[3])/2, (d[1]+d[4])/2, d[2], (d[3]-d[0])/2, (d[4]-d[1])/2, d[5]-d[2], 0, 0xff79d9ffu);
			b.trace = t;
		}
		CrewConnectors (c, &r, &b);
		for (int i = 0; i < b.prims.n; ++i)
			for (int a = 0; a < 3; ++a)
				bb[a] = Mind (bb[a], b.prims.v[i].bb[a] - 64), bb[a + 3] = Maxd (bb[a + 3], b.prims.v[i].bb[a + 3] + 64);
		// the connectors end at anchors inside the region; keep the outer samples solid all the same
		for (int a = 0; a < 3; ++a)
		{
			const double half = t->size[a] * TERRAIN_CHUNK_UNITS / 2.0;
			bb[a] = Maxd (bb[a], -half + 2 * GCELL), bb[a + 3] = Mind (bb[a + 3], half - 3 * GCELL);
		}
		RoomEval (t, &b, &P, bb, &r, 1);
	}
	free (b.prims.v);
	CrewRepair (t, c, &r, relief);
}

static gcave_t *CrewCave (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features, gcrew_t *plan, terrain_room_t *room, bool *crew)
{
	gcave_t *c = CaveLayout (t, relief, features & (KARST_FULL_ALL | KARST_GLACIER_ATRIUM | KARST_LAB_MASK));
	*crew = CrewPlan (t, c, features, NULL, plan, room); // the plan reads default relief on every path
	if (*crew)
		CrewAnchors (c, room);
	return c;
}

int Terrain_KarstGlacierRoom (const terrain_t *t, unsigned features, terrain_room_t *out)
{
	gcrew_t plan;
	bool	crew;
	gcave_t *c = CrewCave (t, NULL, features, &plan, out, &crew);
	CaveFree (c);
	if (!crew)
		return 0;
	RoomTraps (t, out);
	return 1;
}

// the crew hooks the recipe 7 entry points above reach through (they come before the room code)
typedef struct
{
	gcrew_t plan;
	int		relief[RELIEF_PARAM_COUNT];
} gcrewrun_t;

static void CrewRun (terrain_t *t, const gcave_t *c, const void *arg)
{
	const gcrewrun_t *run = (const gcrewrun_t *)arg;
	CrewStamp (t, c, &run->plan, run->relief);
}

static gcave_t *CrewLayout (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features, void (**stamp) (terrain_t *, const gcave_t *, const void *), void **plan)
{
	gcrewrun_t	  *run = (gcrewrun_t *)calloc (1, sizeof (gcrewrun_t));
	terrain_room_t room;
	bool		   crew;
	memcpy (run->relief, relief ? relief : terrain_relief_defaults, sizeof (run->relief));
	gcave_t *c = CrewCave (t, run->relief, features, &run->plan, &room, &crew);
	if (crew && stamp && plan)
	{
		*stamp = CrewRun;
		*plan = run;
	}
	else
		free (run);
	return c;
}
