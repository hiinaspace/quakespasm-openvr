/*
 * Client-side clutter for the terrain styles: alias-model props (trees, presents, relics), strings
 * of lights drawn through the terrain pipeline, and the dynamic lights that go with them.
 * GPL-2.0-or-later, as the rest of the engine.
 *
 * Everything is placed from the terrain seed when the region or the style changes, so the same
 * seed always dresses the same cave. Nothing here collides or is networked; props stay where they
 * were placed when the cave is dug away under them. Models are optional: a prop whose .mdl is not
 * in the game path is skipped (tests/link-tcj-props.sh links the Twisted Christmas ones into run/).
 */
#include "quakedef.h"
#include "r_terrain_style.h"
#include "objective.h"

entity_t *CL_NewTempEntity (void); // cl_tent.c

#define MAX_TERRAIN_PROPS	 160
#define MAX_TERRAIN_STRINGS	 40
#define MAX_STRING_BULBS	 28
#define MAX_TERRAIN_GLOWS	 96
#define MAX_TERRAIN_DLIGHTS	 20 // keep CPU per-chunk relighting fast and leave ample MAX_DLIGHTS (64) headroom for flares and combat
#define MAX_TERRAIN_CRYSTALS 192
#define MAX_TERRAIN_CABLES	 24
#define MAX_CABLE_PTS		 9
#define MAX_CABLE_BULBS		 16
#define MAX_NAV_STRINGS		 TERRAIN_PLAN_EDGES
#define MAX_NAV_BULBS		 48
#define CRYSTAL_SHARDS		 5
#define CRYSTAL_SHARD_VERTS	 54
#define TERRAIN_LIGHT_KEY	 0x7e770000

typedef struct
{
	qmodel_t *model;
	vec3_t	  origin;
	float	  yaw;
	int		  skin;
	int		  frame;
	byte	  scale; // ENTSCALE_ENCODE: 16 is the model's own size
	// macro caves: the solid point 8 units inside the surface that carries it. Once that point is dug to air the prop is dropped,
	// unless a kit piece (indestructible .bsp) carries it.
	vec3_t	 anchor;
	qboolean has_anchor, kit_anchored, active;
} terrain_prop_t;

typedef struct
{
	vec3_t a, b; // anchors
	float  sag;
	int	   num_bulbs;
	vec3_t bulbs[MAX_STRING_BULBS];
	byte   colors[MAX_STRING_BULBS];
	vec3_t	 anchor_a, anchor_b; // macro caves: solid points behind each end; a kit end never goes away
	qboolean has_anchors, a_kit, b_kit, active;
	qboolean flags; // Seal Cult prayer flags: cloth pennants on the cord instead of fairy bulbs (colors[] indexes prayer_flag_colors)
} terrain_string_t;

typedef struct
{
	vec3_t origin;
	float  radius;
	vec3_t color;
	float  flicker;
	vec3_t	 anchor;
	qboolean has_anchor, kit_anchored, active;
	int		 room;	   // -1 always on, >= 0 only when room is cleared/holding (mission_rooms)
	int		 priority; // higher gets a distance bonus when capping active dlights
} terrain_glow_t;

// A cluster of faceted shards jutting from a surface (macro caves): cold ice crystals, subtle roof crystals, or dark volcanic talus.
typedef struct
{
	vec3_t	 origin, normal;
	float	 size;
	uint32_t seed;
	qboolean dark, ceiling;
	vec3_t	 anchor;
	qboolean kit_anchored, active;
} terrain_crystal_t;

// Hallway connector Christmas lights between two macro rooms (emissive only, zero dlights).
typedef struct
{
	int		 a, b; // rooms[] indices
	int		 npts, nbulbs;
	vec3_t	 pts[TERRAIN_PLAN_EDGE_PTS];
	vec3_t	 anchors[TERRAIN_PLAN_EDGE_PTS];
	qboolean anchored[TERRAIN_PLAN_EDGE_PTS];
	qboolean alive[TERRAIN_PLAN_EDGE_PTS];
	vec3_t	 bulbs[MAX_NAV_BULBS];
	byte	 colors[MAX_NAV_BULBS];
	byte	 seg[MAX_NAV_BULBS];
	qboolean active;
} terrain_nav_string_t;

// A dark conduit run along a ceiling or wall to a doorway frame, with an amber marker bulb every ~96 units.
typedef struct
{
	int		 n;
	vec3_t	 pts[MAX_CABLE_PTS], anchors[MAX_CABLE_PTS];
	qboolean kit[MAX_CABLE_PTS], alive[MAX_CABLE_PTS], active;
} terrain_cable_t;

static terrain_prop_t	terrain_props[MAX_TERRAIN_PROPS];
static int				terrain_num_props;
static terrain_string_t terrain_strings[MAX_TERRAIN_STRINGS];
static int				terrain_num_strings;
static terrain_glow_t	terrain_glows[MAX_TERRAIN_GLOWS];
static int				terrain_num_glows;
static terrain_crystal_t terrain_crystals[MAX_TERRAIN_CRYSTALS];
static int				 terrain_num_crystals;
static terrain_cable_t	 terrain_cables[MAX_TERRAIN_CABLES];
static int				 terrain_num_cables;
static terrain_nav_string_t terrain_nav_strings[MAX_NAV_STRINGS];
static int				 terrain_num_nav_strings;
static const terrain_t *terrain_props_for;

// Prayer-flag cloth (monastery crimson, ochre gold, glacier cyan, weathered cream), as 0..255 colour; the terrain pass halves light, so 0.5 is full
static const byte prayer_flag_colors[4][3] = {{148, 28, 24}, {172, 126, 32}, {44, 128, 152}, {152, 144, 122}};
static const float bulb_colors[5][3] = {{1.0f, 0.12f, 0.08f}, {0.15f, 1.0f, 0.2f}, {1.0f, 0.78f, 0.15f}, {0.2f, 0.45f, 1.0f}, {1.0f, 0.95f, 0.85f}};

static uint32_t PropRandom (uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

static float PropFrac (uint32_t *s)
{
	return (float)(PropRandom (s) & 0xffff) / 65535.0f;
}

// Sphere-traces the field along dir; true with the first surface point within max_dist.
static qboolean PropMarch (const terrain_t *t, const vec3_t start, const vec3_t dir, float max_dist, vec3_t hit)
{
	float travelled = 0.0f;
	while (travelled < max_dist)
	{
		VectorMA (start, travelled, dir, hit);
		const float d = Terrain_SampleWorld (t, hit);
		if (d <= 0.5f)
			return true;
		travelled += q_max (d * 0.8f, 1.0f);
	}
	return false;
}

static void PropNormal (const terrain_t *t, const vec3_t p, vec3_t n)
{
	for (int a = 0; a < 3; ++a)
	{
		vec3_t lo, hi;
		VectorCopy (p, lo);
		VectorCopy (p, hi);
		lo[a] -= 6.0f;
		hi[a] += 6.0f;
		n[a] = Terrain_SampleWorld (t, hi) - Terrain_SampleWorld (t, lo);
	}
	VectorNormalize (n);
}

// A random open point with this much clearance, at least min_dist from the region centre.
static qboolean PropOpenPoint (const terrain_t *t, uint32_t *rng, float clearance, vec3_t out)
{
	for (int attempt = 0; attempt < 400; ++attempt)
	{
		for (int a = 0; a < 3; ++a)
		{
			const float extent = (float)(t->size[a] * TERRAIN_CHUNK_UNITS);
			out[a] = (float)t->origin[a] + 96.0f + PropFrac (rng) * (extent - 192.0f);
		}
		if (Terrain_SampleWorld (t, out) > clearance)
			return true;
	}
	return false;
}

// A floor spot: an open point dropped onto a surface that faces up.
static qboolean PropFloor (const terrain_t *t, uint32_t *rng, float clearance, vec3_t out)
{
	static const vec3_t down = {0, 0, -1};
	for (int attempt = 0; attempt < 60; ++attempt)
	{
		vec3_t p, n;
		if (!PropOpenPoint (t, rng, clearance, p) || !PropMarch (t, p, down, 900.0f, out))
			continue;
		PropNormal (t, out, n);
		if (n[2] < 0.85f)
			continue;
		out[2] -= 2.0f; // sink the base a little so it does not float on bumps
		return true;
	}
	return false;
}

static qmodel_t *PropModel (const char *name)
{
	char path[MAX_QPATH];
	q_snprintf (path, sizeof (path), "%s", name);
	if (!COM_FileExists (path, NULL))
		return NULL;
	return Mod_ForName (path, false);
}

static terrain_prop_t *AddProp (qmodel_t *model, const vec3_t origin, float yaw, int skin)
{
	if (!model || terrain_num_props == MAX_TERRAIN_PROPS)
		return NULL;
	terrain_prop_t *p = &terrain_props[terrain_num_props++];
	p->model = model;
	VectorCopy (origin, p->origin);
	p->yaw = yaw;
	p->skin = skin;
	p->frame = 0;
	p->scale = ENTSCALE_DEFAULT;
	p->has_anchor = p->kit_anchored = false;
	p->active = true;
	return p;
}

static void AddGlow (const vec3_t origin, float radius, float r, float g, float b, float flicker)
{
	if (terrain_num_glows == MAX_TERRAIN_GLOWS)
		return;
	terrain_glow_t *gl = &terrain_glows[terrain_num_glows++];
	VectorCopy (origin, gl->origin);
	gl->radius = radius;
	gl->color[0] = r;
	gl->color[1] = g;
	gl->color[2] = b;
	gl->flicker = flicker;
	gl->has_anchor = gl->kit_anchored = false;
	gl->active = true;
	gl->room = -1;
	gl->priority = 0;
}

static void BuildStrings (const terrain_t *t, uint32_t *rng)
{
	static const vec3_t up = {0, 0, 1};
	for (int attempt = 0; attempt < 400 && terrain_num_strings < MAX_TERRAIN_STRINGS; ++attempt)
	{
		vec3_t floor_a, pa, ca, pb, cb;
		if (!PropFloor (t, rng, 40.0f, floor_a))
			continue;
		VectorCopy (floor_a, pa);
		pa[2] += 72.0f;
		if (Terrain_SampleWorld (t, pa) < 24.0f || !PropMarch (t, pa, up, 520.0f, ca) || ca[2] - floor_a[2] < 130.0f)
			continue;
		const float ang = PropFrac (rng) * 2.0f * (float)M_PI, span = 170.0f + PropFrac (rng) * 170.0f;
		VectorCopy (pa, pb);
		pb[0] += cosf (ang) * span;
		pb[1] += sinf (ang) * span;
		qboolean clear = true;
		for (int s = 1; s <= 16 && clear; ++s)
		{
			vec3_t q;
			for (int a = 0; a < 3; ++a)
				q[a] = pa[a] + (pb[a] - pa[a]) * (float)s / 16.0f;
			clear = Terrain_SampleWorld (t, q) > 12.0f;
		}
		if (!clear || !PropMarch (t, pb, up, 520.0f, cb) || fabsf (cb[2] - ca[2]) > 200.0f)
			continue;
		terrain_string_t *str = &terrain_strings[terrain_num_strings];
		VectorCopy (ca, str->a);
		VectorCopy (cb, str->b);
		str->a[2] -= 3.0f;
		str->b[2] -= 3.0f;
		const float len = sqrtf ((cb[0] - ca[0]) * (cb[0] - ca[0]) + (cb[1] - ca[1]) * (cb[1] - ca[1]) + (cb[2] - ca[2]) * (cb[2] - ca[2]));
		str->sag = 24.0f + len * 0.22f;
		str->num_bulbs = CLAMP (6, (int)(len / 14.0f), MAX_STRING_BULBS);
		int ok = 1;
		for (int i = 0; i < str->num_bulbs && ok; ++i)
		{
			const float f = ((float)i + 0.5f) / (float)str->num_bulbs;
			for (int a = 0; a < 3; ++a)
				str->bulbs[i][a] = str->a[a] + (str->b[a] - str->a[a]) * f;
			str->bulbs[i][2] -= str->sag * 4.0f * f * (1.0f - f) + 4.0f;
			str->colors[i] = (byte)((i + attempt) % 5);
			ok = Terrain_SampleWorld (t, str->bulbs[i]) > 3.0f;
		}
		if (!ok)
			continue;
		str->has_anchors = str->a_kit = str->b_kit = false;
		str->active = true;
		++terrain_num_strings;
		vec3_t mid;
		VectorCopy (str->bulbs[str->num_bulbs / 2], mid);
		const float *c = bulb_colors[terrain_num_strings % 4];
		AddGlow (mid, 240.0f, 0.55f + 0.45f * c[0], 0.55f + 0.45f * c[1], 0.55f + 0.45f * c[2], 0.15f);
	}
}

/*
One statue, on the open floor with room for it whole at its size: its box's corners in the open (a
few tries). NULL when there was no room.
*/
static terrain_prop_t *PlaceStatue (const terrain_t *t, uint32_t *rng, qmodel_t *model, float scale, vec3_t spot)
{
	const float reach = scale * 0.6f * q_max (q_max (fabsf (model->mins[0]), fabsf (model->maxs[0])), q_max (fabsf (model->mins[1]), fabsf (model->maxs[1])));
	qboolean	room = false;
	for (int attempt = 0; attempt < 12 && !room; ++attempt)
	{
		if (!PropFloor (t, rng, 48.0f, spot)) // (the field saturates near 63 units)
			break;
		spot[2] -= model->mins[2] * scale + 4.0f; // its base on the floor, a little sunk
		room = true;
		for (int k = 0; k < 8 && room; ++k)
		{
			const vec3_t q = {spot[0] + ((k & 1) ? reach : -reach), spot[1] + ((k & 2) ? reach : -reach),
							  spot[2] + ((k & 4) ? model->maxs[2] : model->mins[2] + 24.0f) * scale};
			room = Terrain_SampleWorld (t, q) > 0.0f;
		}
	}
	terrain_prop_t *p = room ? AddProp (model, spot, PropFrac (rng) * 360.0f, 0) : NULL;
	if (p)
		p->scale = (byte)ENTSCALE_ENCODE (scale);
	return p;
}

/*
Viking statues from Mjolnir (progs/hyperborea in the engine pak), a few to a cave whatever its look:
a kneeling horned warrior on his axe and a stone raven, made larger than life. They have their own
random stream, so the style's own props stay where they were.
*/
static void AddStatues (const terrain_t *t)
{
	static const struct
	{
		const char *model;
		float		scale;
	} statues[] = {{"progs/hyperborea/statue_axeman.mdl", 2.4f}, {"progs/hyperborea/statue_raven.mdl", 1.25f}};
	uint32_t rng = t->seed * 0x9e3779b1u + 0x7f4a7c15u;
	if (!rng)
		rng = 1;
	const qboolean glacier = R_TerrainStyle_Get ()->props == TERRAIN_PROPS_GLACIER;
	const int	   count = (int)(PropRandom (&rng) % 3) + (glacier ? 1 : 0); // 0 to 2, the glacier's 1 to 3
	for (int i = 0; i < count; ++i)
	{
		const int kind = (int)(PropRandom (&rng) % 2);
		qmodel_t *model = PropModel (statues[kind].model);
		vec3_t	  spot;
		if (!model || !PlaceStatue (t, &rng, model, statues[kind].scale, spot))
			continue;
		if (glacier)
		{
			spot[2] += model->maxs[2] * statues[kind].scale * 0.5f;
			AddGlow (spot, 260.0f, 0.35f, 0.6f, 1.0f, 0.04f); // a cold light on the stone
		}
	}
}

/*
The festive caves' seals (terrain_festive, festive.c): a carved stone seal on its plinth, a glowing
ice seal on a pedestal of runes, and a stele carved with a mural of seals firing beams from their
eyes; up to two to a cave, three in the glacier. Their own random stream too.
*/
static void AddSeals (const terrain_t *t)
{
	static const char *const seals[] = {"progs/hyperborea/statue_seal.mdl", "progs/hyperborea/statue_iceseal.mdl", "progs/hyperborea/mural_seal.mdl"};
	if (!terrain_festive.value)
		return;
	uint32_t rng = t->seed * 0x85ebca6bu + 0x1b873593u;
	if (!rng)
		rng = 1;
	const qboolean glacier = R_TerrainStyle_Get ()->props == TERRAIN_PROPS_GLACIER;
	const int	   count = 1 + (int)(PropRandom (&rng) % 2) + (glacier ? 1 : 0); // 1 or 2, the glacier's 2 or 3
	for (int i = 0; i < count; ++i)
	{
		const int kind = (int)(PropRandom (&rng) % 3);
		qmodel_t *model = PropModel (seals[kind]);
		vec3_t	  spot;
		if (!model || !PlaceStatue (t, &rng, model, 1.0f, spot))
			continue;
		Con_DPrintf ("terrain: %s at %.0f %.0f %.0f\n", seals[kind], spot[0], spot[1], spot[2]);
		if (kind == 1)
		{
			spot[2] += model->maxs[2] * 0.6f;
			AddGlow (spot, 220.0f, 0.4f, 0.75f, 1.0f, 0.0f); // the ice seal's own glow
		}
	}
}

/* ---------------- macro caves: zone-aware clutter ----------------
 *
 * Macro caves (lab_macro) carry kit sockets, and their rooms carry a sub-biome. The props follow that: festive
 * camps and strings only in the Workshop cut (arrival, hub, extraction, Workshop galleries), cold crystals in the
 * Crevasse, Viking statues and dark talus on the Basalt seam, Agartha relics flanking the plinths and shrines.
 * Each prop remembers the solid point under it (anchor), so a dug-away surface takes its clutter with it.
 */
enum
{
	ZONE_NONE,
	ZONE_WORKSHOP,
	ZONE_CREVASSE,
	ZONE_BASALT,
	ZONE_AGARTHA
};

static qboolean IsMacro (const terrain_t *t)
{
	return t->sockets && t->num_sockets > 0;
}

static int RoomZone (const terrain_t *t, int room)
{
	if (t->plan && room >= 0 && room < t->plan->num_rooms)
	{
		const terrain_plan_room_t *r = &t->plan->rooms[room];
		if (r->role == 2) // gallery
			switch (r->subbiome)
			{
			case 1:
				return ZONE_CREVASSE;
			case 2:
				return ZONE_BASALT;
			case 3:
				return ZONE_AGARTHA;
			default:
				return ZONE_WORKSHOP;
			}
		return r->role == 4 ? ZONE_NONE : ZONE_WORKSHOP;
	}
	for (int i = 0; i < t->num_sockets; ++i) // no plan (a client that only has the seed): the kit says what the room is
		if (t->sockets[i].room == room && (t->sockets[i].kind == TERRAIN_KIT_AGARTHA_PLINTH || t->sockets[i].kind == TERRAIN_KIT_AGARTHA_SHRINE ||
										   t->sockets[i].kind == TERRAIN_KIT_AGARTHA_GATE))
			return ZONE_AGARTHA;
	return ZONE_WORKSHOP;
}

static qboolean NearKit (const terrain_t *t, const vec3_t p, float radius)
{
	for (int i = 0; i < t->num_sockets; ++i)
	{
		const float dx = p[0] - t->sockets[i].pos[0], dy = p[1] - t->sockets[i].pos[1], dz = p[2] - t->sockets[i].pos[2];
		if (dx * dx + dy * dy < radius * radius && fabsf (dz) < 220.0f)
			return true;
	}
	return false;
}

static void SocketFrame (const terrain_socket_t *so, vec3_t fwd, vec3_t side)
{
	const float a = so->yaw * (float)(M_PI / 180.0);
	fwd[0] = cosf (a), fwd[1] = sinf (a), fwd[2] = 0.0f;
	side[0] = -sinf (a), side[1] = cosf (a), side[2] = 0.0f;
}

// A floor point inside a room's ellipse (fractions lo..hi of its radii) with headroom, away from the kit pieces.
static qboolean RoomFloor (const terrain_t *t, uint32_t *rng, const terrain_plan_room_t *r, float lo, float hi, float headroom, vec3_t out)
{
	static const vec3_t down = {0, 0, -1};
	for (int attempt = 0; attempt < 36; ++attempt)
	{
		const float f = lo + (hi - lo) * PropFrac (rng), ang = PropFrac (rng) * 6.2832f;
		const float u = cosf (ang) * r->rx * f, v = sinf (ang) * r->ry * f, c = cosf (r->theta), sn = sinf (r->theta);
		vec3_t		p = {r->center[0] + u * c - v * sn, r->center[1] + u * sn + v * c, r->center[2] + (attempt % 3 == 0 ? 56.0f : attempt % 3 == 1 ? 150.0f : 260.0f)}, n;
		if (Terrain_SampleWorld (t, p) < 40.0f || !PropMarch (t, p, down, 700.0f, out))
			continue;
		PropNormal (t, out, n);
		if (n[2] < 0.85f || NearKit (t, out, 190.0f))
			continue;
		const vec3_t head = {out[0], out[1], out[2] + headroom};
		if (Terrain_SampleWorld (t, head) < 24.0f)
			continue;
		return true;
	}
	return false;
}

static void SetAnchorBelow (terrain_prop_t *p, const vec3_t floor_pt)
{
	if (!p)
		return;
	VectorCopy (floor_pt, p->anchor);
	p->anchor[2] -= 8.0f;
	p->has_anchor = true;
}

static terrain_glow_t *AddAnchoredGlow (const vec3_t origin, float radius, const float rgb[3], float flicker, const vec3_t anchor, qboolean kit)
{
	if (terrain_num_glows == MAX_TERRAIN_GLOWS)
		return NULL;
	AddGlow (origin, radius, rgb[0], rgb[1], rgb[2], flicker);
	terrain_glow_t *g = &terrain_glows[terrain_num_glows - 1];
	if (anchor)
		VectorCopy (anchor, g->anchor);
	g->has_anchor = anchor != NULL;
	g->kit_anchored = kit;
	return g;
}

// A statue on a given floor point, with room for its box whole (as PlaceStatue); NULL when it does not fit.
static terrain_prop_t *StatueOn (const terrain_t *t, qmodel_t *model, float scale, const vec3_t floor_pt, float yaw)
{
	if (!model)
		return NULL;
	const float reach = scale * 0.6f * q_max (q_max (fabsf (model->mins[0]), fabsf (model->maxs[0])), q_max (fabsf (model->mins[1]), fabsf (model->maxs[1])));
	vec3_t		spot;
	VectorCopy (floor_pt, spot);
	spot[2] -= model->mins[2] * scale + 4.0f;
	for (int k = 0; k < 8; ++k)
	{
		const vec3_t q = {spot[0] + ((k & 1) ? reach : -reach), spot[1] + ((k & 2) ? reach : -reach), spot[2] + ((k & 4) ? model->maxs[2] : model->mins[2] + 24.0f) * scale};
		if (Terrain_SampleWorld (t, q) <= 0.0f)
			return NULL;
	}
	terrain_prop_t *p = AddProp (model, spot, yaw, 0);
	if (p)
	{
		p->scale = (byte)ENTSCALE_ENCODE (scale);
		SetAnchorBelow (p, floor_pt);
	}
	return p;
}

static terrain_crystal_t *AddCrystal (const vec3_t origin, const vec3_t normal, float size, uint32_t seed, qboolean dark)
{
	if (terrain_num_crystals == MAX_TERRAIN_CRYSTALS)
		return NULL;
	terrain_crystal_t *c = &terrain_crystals[terrain_num_crystals++];
	memset (c, 0, sizeof (*c));
	VectorCopy (origin, c->origin);
	VectorCopy (normal, c->normal);
	VectorMA (origin, -8.0f, normal, c->anchor);
	c->size = size;
	c->seed = seed | 1u;
	c->dark = dark;
	c->active = true;
	return c;
}

// A wall, pillar or ledge surface seen from the open air inside a room: origin, outward normal.
static qboolean RoomSurface (const terrain_t *t, uint32_t *rng, const terrain_plan_room_t *r, vec3_t hit, vec3_t n)
{
	for (int attempt = 0; attempt < 40; ++attempt)
	{
		vec3_t		p, dir;
		const float f = 0.15f + 0.65f * PropFrac (rng), ang = PropFrac (rng) * 6.2832f, a2 = PropFrac (rng) * 6.2832f;
		const float u = cosf (ang) * r->rx * f, v = sinf (ang) * r->ry * f, c = cosf (r->theta), sn = sinf (r->theta);
		p[0] = r->center[0] + u * c - v * sn;
		p[1] = r->center[1] + u * sn + v * c;
		p[2] = r->center[2] + 40.0f + PropFrac (rng) * q_max (r->h * 0.6f, 120.0f);
		if (Terrain_SampleWorld (t, p) < 30.0f)
			continue;
		dir[0] = cosf (a2), dir[1] = sinf (a2), dir[2] = (PropFrac (rng) - 0.55f) * 0.5f;
		VectorNormalize (dir);
		if (!PropMarch (t, p, dir, 520.0f, hit))
			continue;
		PropNormal (t, hit, n);
		if (n[2] < -0.5f || NearKit (t, hit, 150.0f)) // not hanging from the ceiling
			continue;
		const vec3_t out = {hit[0] + n[0] * 24.0f, hit[1] + n[1] * 24.0f, hit[2] + n[2] * 24.0f};
		if (Terrain_SampleWorld (t, out) < 12.0f)
			continue;
		return true;
	}
	return false;
}

static void MacroRoofCrystals (const terrain_t *t, uint32_t *rng, const terrain_plan_room_t *r)
{
	const int want = r->role == 2 ? 7 : 3;
	int		  placed = 0;
	for (int attempt = 0; attempt < want * 10 && placed < want && terrain_num_crystals < MAX_TERRAIN_CRYSTALS; ++attempt)
	{
		const float f = 0.12f + 0.72f * PropFrac (rng), ang = PropFrac (rng) * 6.2832f;
		const float u = cosf (ang) * r->rx * f, v = sinf (ang) * r->ry * f, c = cosf (r->theta), sn = sinf (r->theta);
		vec3_t		p = {r->center[0] + u * c - v * sn, r->center[1] + u * sn + v * c, r->center[2] + q_max (96.0f, r->h * (0.35f + 0.35f * PropFrac (rng)))};
		if (Terrain_SampleWorld (t, p) < 28.0f)
			continue;
		const float a2 = PropFrac (rng) * 6.2832f;
		vec3_t		dir = {cosf (a2) * 0.28f, sinf (a2) * 0.28f, 0.96f}, hit, n;
		VectorNormalize (dir);
		if (!PropMarch (t, p, dir, q_max (420.0f, r->h * 1.1f), hit))
			continue;
		PropNormal (t, hit, n);
		if (n[2] > -0.45f || NearKit (t, hit, 140.0f))
			continue;
		const vec3_t out = {hit[0] + n[0] * 24.0f, hit[1] + n[1] * 24.0f, hit[2] + n[2] * 24.0f};
		if (Terrain_SampleWorld (t, out) < 12.0f)
			continue;
		terrain_crystal_t *cr = AddCrystal (hit, n, 14.0f + 13.0f * PropFrac (rng), PropRandom (rng), false);
		if (!cr)
			break;
		cr->ceiling = true;
		++placed;
	}
}

static void MacroRoomClearLights (const terrain_t *t)
{
	if (!t->plan)
		return;
	static const float warm[3] = {0.90f, 0.72f, 0.42f};
	for (int i = 0; i < t->plan->num_rooms; ++i)
	{
		const terrain_plan_room_t *r = &t->plan->rooms[i];
		const float				   c = cosf (r->theta), sn = sinf (r->theta);
		const int				   nlights = (r->role == 2 && r->rx > 340.0f) ? 2 : 1;
		for (int k = 0; k < nlights; ++k)
		{
			if (terrain_num_glows >= MAX_TERRAIN_GLOWS)
				return;
			const float off = nlights == 2 ? (k ? 0.34f : -0.34f) * r->rx : 0.0f;
			vec3_t		p = {r->center[0] + off * c, r->center[1] + off * sn, r->center[2] + CLAMP (110.0f, r->h * 0.42f, 240.0f)};
			if (Terrain_SampleWorld (t, p) < 18.0f)
			{
				VectorCopy (r->center, p);
				p[2] += 110.0f;
				if (Terrain_SampleWorld (t, p) < 8.0f)
					VectorCopy (r->view, p);
			}
			// flicker = 0.0f so cleared-room dlights never invalidate Terrain_LitFresh chunk caches
			AddGlow (p, r->role == 2 ? 460.0f : 360.0f, warm[0], warm[1], warm[2], 0.0f);
			terrain_glow_t *g = &terrain_glows[terrain_num_glows - 1];
			g->room = i;
			g->priority = 1;
			g->kit_anchored = true;
		}
	}
}

static void MacroNavStrings (const terrain_t *t)
{
	if (!t->plan || t->plan->num_edges <= 0)
		return;
	static const vec3_t up = {0, 0, 1};
	for (int ei = 0; ei < t->plan->num_edges && terrain_num_nav_strings < MAX_NAV_STRINGS; ++ei)
	{
		const terrain_plan_edge_t *pe = &t->plan->edges[ei];
		if (pe->npts < 2)
			continue;
		terrain_nav_string_t ns;
		memset (&ns, 0, sizeof (ns));
		ns.a = pe->a;
		ns.b = pe->b;
		ns.npts = pe->npts;
		for (int k = 0; k < pe->npts; ++k)
		{
			vec3_t base, hit;
			VectorCopy (pe->pts[k], base);
			// Lift off floor centerline into open air, then hang from ceiling or side wall along the connector
			if (Terrain_SampleWorld (t, base) < 16.0f)
				base[2] += 48.0f;
			if (PropMarch (t, base, up, 220.0f, hit))
			{
				VectorCopy (hit, ns.pts[k]);
				ns.pts[k][2] -= 8.0f;
				VectorCopy (hit, ns.anchors[k]);
				ns.anchors[k][2] += 8.0f;
				ns.anchored[k] = true;
			}
			else
			{
				// High vault/archway: string along upper-mid height across the breach
				VectorCopy (base, ns.pts[k]);
				ns.pts[k][2] += 108.0f;
				ns.anchored[k] = false;
			}
			ns.alive[k] = true;
		}
		// Compute total length and place evenly spaced festive bulbs along a -> b
		float total_len = 0.0f;
		for (int k = 0; k + 1 < ns.npts; ++k)
		{
			vec3_t segd;
			VectorSubtract (ns.pts[k + 1], ns.pts[k], segd);
			total_len += VectorLength (segd);
		}
		if (total_len < 32.0f)
			continue;
		const float step = q_max (44.0f, total_len / (float)(MAX_NAV_BULBS - 1));
		float		next_d = step * 0.5f, travelled = 0.0f;
		for (int k = 0; k + 1 < ns.npts && ns.nbulbs < MAX_NAV_BULBS; ++k)
		{
			vec3_t d;
			VectorSubtract (ns.pts[k + 1], ns.pts[k], d);
			const float len = VectorLength (d);
			if (len > 1.0f)
			{
				for (; next_d < travelled + len && ns.nbulbs < MAX_NAV_BULBS; next_d += step)
				{
					const float frac = (next_d - travelled) / len;
					vec3_t		pt;
					VectorMA (ns.pts[k], frac, d, pt);
					pt[2] -= 5.0f;
					VectorCopy (pt, ns.bulbs[ns.nbulbs]);
					ns.colors[ns.nbulbs] = (byte)((ns.nbulbs + ei) % 5);
					ns.seg[ns.nbulbs] = (byte)k;
					++ns.nbulbs;
				}
			}
			travelled += len;
		}
		if (ns.nbulbs > 0)
		{
			ns.active = true;
			terrain_nav_strings[terrain_num_nav_strings++] = ns;
		}
	}
}

static void MacroWorkshopRoom (const terrain_t *t, uint32_t *rng, const terrain_plan_room_t *r, qmodel_t *xmas, qmodel_t *tree, qmodel_t *baubles, qmodel_t *gift)
{
	const int camps = r->role <= 1 ? 2 : 1;
	for (int i = 0; i < camps; ++i)
	{
		vec3_t spot;
		if (!RoomFloor (t, rng, r, 0.25f, 0.7f, 120.0f, spot))
			continue;
		const float yaw = PropFrac (rng) * 360.0f;
		const qboolean use_tree = (i & 1) && tree;
		terrain_prop_t *p = use_tree ? AddProp (tree, spot, yaw, 0) : AddProp (xmas ? xmas : tree, spot, yaw, 0);
		SetAnchorBelow (p, spot);
		if (use_tree && baubles)
			SetAnchorBelow (AddProp (baubles, spot, yaw, 0), spot);
		for (int g = 0; g < 3 && gift; ++g)
		{
			vec3_t		gp, down = {0, 0, -1}, hit;
			const float a = PropFrac (rng) * 6.283f, d = 34.0f + PropFrac (rng) * 20.0f;
			VectorCopy (spot, gp);
			gp[0] += cosf (a) * d;
			gp[1] += sinf (a) * d;
			gp[2] += 40.0f;
			if (Terrain_SampleWorld (t, gp) > 8.0f && PropMarch (t, gp, down, 120.0f, hit) && !NearKit (t, hit, 150.0f))
			{
				hit[2] -= 1.0f;
				SetAnchorBelow (AddProp (gift, hit, PropFrac (rng) * 360.0f, (int)(PropRandom (rng) % 4)), hit);
			}
		}
	}
}

static void MacroCrevasseRoom (const terrain_t *t, uint32_t *rng, const terrain_plan_room_t *r)
{
	static const float rim[3] = {0.22f, 0.72f, 0.95f};
	const int		   clusters = 8 + (int)(PropRandom (rng) % 5);
	for (int i = 0; i < clusters; ++i)
	{
		vec3_t hit, n;
		if (!RoomSurface (t, rng, r, hit, n))
			continue;
		terrain_crystal_t *c = AddCrystal (hit, n, 16.0f + 20.0f * PropFrac (rng), PropRandom (rng), false);
		if (!c)
			break;
		if (i % 4 == 1) // restrained cold rim light off every fourth cluster
		{
			vec3_t lp;
			VectorMA (hit, 36.0f, n, lp);
			AddAnchoredGlow (lp, 160.0f + 40.0f * PropFrac (rng), rim, 0.1f, c->anchor, false);
		}
	}
}

static void MacroBasaltRoom (const terrain_t *t, uint32_t *rng, const terrain_plan_room_t *r, qmodel_t *axeman, qmodel_t *raven)
{
	const int statues = 1 + (int)(PropRandom (rng) % 2);
	for (int i = 0; i < statues; ++i)
	{
		vec3_t spot;
		if (!RoomFloor (t, rng, r, 0.55f, 0.85f, 150.0f, spot)) // out on the flanks, in the alcoves
			continue;
		if (i & 1)
			StatueOn (t, raven, 1.25f, spot, PropFrac (rng) * 360.0f);
		else
			StatueOn (t, axeman, 2.4f, spot, PropFrac (rng) * 360.0f);
	}
	for (int i = 0; i < 4; ++i) // dark talus shards where the seam sheds
	{
		vec3_t spot, up = {0, 0, 1};
		if (!RoomFloor (t, rng, r, 0.5f, 0.9f, 40.0f, spot))
			continue;
		if (!AddCrystal (spot, up, 9.0f + 9.0f * PropFrac (rng), PropRandom (rng), true))
			break;
	}
}

static void MacroAgarthaSocket (const terrain_t *t, uint32_t *rng, const terrain_socket_t *so, qmodel_t *const relics[3], qmodel_t *plinth[2], qmodel_t *rune[4])
{
	vec3_t fwd, side;
	SocketFrame (so, fwd, side);
	// the kit's own footing reaches 128 (plinth) or 112 (shrine) from the socket: the flanks stand just outside it
	const float reach = so->kind == TERRAIN_KIT_AGARTHA_PLINTH ? 150.0f : 136.0f;
	for (int sd = 0; sd < 2; ++sd)
	{
		const float sign = sd ? 1.0f : -1.0f, off = reach + 28.0f * PropFrac (rng);
		vec3_t		from = {so->pos[0] + side[0] * sign * off, so->pos[1] + side[1] * sign * off, so->pos[2] + 48.0f}, spot;
		static const vec3_t down = {0, 0, -1};
		if (Terrain_SampleWorld (t, from) < 30.0f || !PropMarch (t, from, down, 120.0f, spot) || fabsf (spot[2] - so->pos[2]) > 40.0f)
			continue;
		vec3_t n;
		PropNormal (t, spot, n);
		if (n[2] < 0.85f)
			continue;
		const float yaw = so->yaw - 90.0f * sign; // facing the footing
		const int	pick = (int)(PropRandom (rng) % 3);
		if (sd && plinth[0] && rune[0])
		{
			terrain_prop_t *p = AddProp (plinth[pick & 1], spot, yaw, 0);
			SetAnchorBelow (p, spot);
			vec3_t top;
			VectorCopy (spot, top);
			top[2] += 30.0f;
			SetAnchorBelow (AddProp (rune[pick & 3], top, yaw, 0), spot);
		}
		else
		{
			StatueOn (t, relics[pick], 1.0f, spot, yaw);
			if (pick == 1)
			{
				const float ice[3] = {0.4f, 0.75f, 1.0f};
				vec3_t		gp = {spot[0], spot[1], spot[2] + 60.0f}, an = {spot[0], spot[1], spot[2] - 8.0f};
				AddAnchoredGlow (gp, 190.0f, ice, 0.0f, an, false);
			}
		}
	}
}

static void KitGlow (const terrain_socket_t *so, float dz, float radius, const float rgb[3])
{
	vec3_t o = {so->pos[0], so->pos[1], so->pos[2] + dz};
	AddAnchoredGlow (o, radius, rgb, 0.06f, NULL, true);
}

static void KitGlowAt (const terrain_socket_t *so, float lx, float ly, float dz, float radius, const float rgb[3])
{
	vec3_t fwd, side;
	SocketFrame (so, fwd, side);
	vec3_t o = {so->pos[0] + fwd[0] * lx + side[0] * ly, so->pos[1] + fwd[1] * lx + side[1] * ly, so->pos[2] + dz};
	AddAnchoredGlow (o, radius, rgb, 0.06f, NULL, true);
}

// A point in a kit piece's own frame (local x forward, y to the left, z up from its origin).
static void KitPoint (const terrain_socket_t *so, float lx, float ly, float lz, vec3_t out)
{
	vec3_t fwd, side;
	SocketFrame (so, fwd, side);
	out[0] = so->pos[0] + fwd[0] * lx + side[0] * ly;
	out[1] = so->pos[1] + fwd[1] * lx + side[1] * ly;
	out[2] = so->pos[2] + lz;
}

// A prop the kit carries: it stands on brushwork that digging cannot remove, so it never needs a terrain anchor and is drawn inside the piece.
static terrain_prop_t *KitProp (qmodel_t *model, const vec3_t origin, float yaw, float scale)
{
	terrain_prop_t *p = AddProp (model, origin, yaw, 0);
	if (!p)
		return NULL;
	p->scale = (byte)ENTSCALE_ENCODE (scale);
	p->kit_anchored = true;
	return p;
}

static float Dist3 (const vec3_t a, const vec3_t b)
{
	vec3_t d;
	VectorSubtract (a, b, d);
	return VectorLength (d);
}

static qboolean LineClear (const terrain_t *t, const vec3_t a, const vec3_t b, float margin)
{
	for (int s = 1; s <= 16; ++s)
	{
		vec3_t q;
		for (int i = 0; i < 3; ++i)
			q[i] = a[i] + (b[i] - a[i]) * (float)s / 16.0f;
		if (Terrain_SampleWorld (t, q) < margin)
			return false;
	}
	return true;
}

// A catenary of festive bulbs from a kit piece's upper corner to a wall or a sister piece.
static qboolean MacroString (const terrain_t *t, uint32_t *rng, const vec3_t a, const vec3_t b, const vec3_t anchor_b, qboolean b_kit)
{
	if (terrain_num_strings == MAX_TERRAIN_STRINGS)
		return false;
	terrain_string_t *str = &terrain_strings[terrain_num_strings];
	memset (str, 0, sizeof (*str));
	VectorCopy (a, str->a);
	VectorCopy (b, str->b);
	const float len = Dist3 (a, b);
	str->sag = q_min (18.0f + len * 0.16f, 88.0f);
	str->num_bulbs = CLAMP (6, (int)(len / 14.0f), MAX_STRING_BULBS);
	for (int i = 0; i < str->num_bulbs; ++i)
	{
		const float f = ((float)i + 0.5f) / (float)str->num_bulbs;
		for (int k = 0; k < 3; ++k)
			str->bulbs[i][k] = a[k] + (b[k] - a[k]) * f;
		str->bulbs[i][2] -= str->sag * 4.0f * f * (1.0f - f) + 4.0f;
		str->colors[i] = (byte)((i + terrain_num_strings) % 5);
		if (Terrain_SampleWorld (t, str->bulbs[i]) <= 3.0f)
			return false;
	}
	VectorCopy (a, str->anchor_a);
	VectorCopy (anchor_b, str->anchor_b);
	str->has_anchors = true;
	str->a_kit = true;
	str->b_kit = b_kit;
	str->active = true;
	(void)rng;
	++terrain_num_strings;
	const float *c = bulb_colors[terrain_num_strings % 4];
	const float	 warm[3] = {0.55f + 0.45f * c[0], 0.55f + 0.45f * c[1], 0.55f + 0.45f * c[2]};
	AddAnchoredGlow (str->bulbs[str->num_bulbs / 2], 190.0f, warm, 0.14f, b_kit ? NULL : anchor_b, b_kit);
	return true;
}

static void MacroStrings (const terrain_t *t, uint32_t *rng)
{
	static const struct
	{
		int	  kind;
		float dz, lat, fwd; // fwd: the corner stands this far into the room (a doorway frame's posts are buried in the wall)
	} frames[] = {{TERRAIN_KIT_HEADFRAME, 164.0f, 82.0f, 0.0f},
				  {TERRAIN_KIT_PIER_COLLAR, 108.0f, 138.0f, 0.0f},
				  {TERRAIN_KIT_GANTRY_DECK, 88.0f, 124.0f, 0.0f},
				  {TERRAIN_KIT_BULKHEAD_ARCH, 148.0f, 82.0f, 44.0f},
				  {TERRAIN_KIT_SCAFFOLD_TOWER, 172.0f, 72.0f, 0.0f},
				  {TERRAIN_KIT_RIM_WALKWAY, 88.0f, 60.0f, 110.0f}};
	const int nframes = (int)(sizeof (frames) / sizeof (frames[0]));
	int		  count[TERRAIN_MAX_SOCKETS] = {0};
	for (int i = 0; i < t->num_sockets && terrain_num_strings < MAX_TERRAIN_STRINGS; ++i)
	{
		const terrain_socket_t *so = &t->sockets[i];
		int						f = -1;
		for (int k = 0; k < nframes; ++k)
			if (frames[k].kind == so->kind)
				f = k;
		const int cap = (so->kind == TERRAIN_KIT_HEADFRAME || so->kind == TERRAIN_KIT_PIER_COLLAR) ? 2 : 1;
		if (f < 0 || count[i] >= cap || RoomZone (t, so->room) != ZONE_WORKSHOP)
			continue;
		vec3_t fwd, side;
		SocketFrame (so, fwd, side);
		for (int sd = 0; sd < 2 && count[i] < cap && terrain_num_strings < MAX_TERRAIN_STRINGS; ++sd)
		{
			const float sign = (sd ^ (int)(PropRandom (rng) & 1)) ? 1.0f : -1.0f;
			vec3_t		a = {so->pos[0] + side[0] * sign * frames[f].lat + fwd[0] * frames[f].fwd, so->pos[1] + side[1] * sign * frames[f].lat + fwd[1] * frames[f].fwd,
							 so->pos[2] + frames[f].dz};
			if (Terrain_SampleWorld (t, a) < 6.0f)
				continue;
			// a sister piece (the nearest other frame in reach, upper corner facing us)
			int	  best = -1;
			float bd = 760.0f;
			for (int j = 0; j < t->num_sockets; ++j)
			{
				if (j == i || count[j] >= 2)
					continue;
				for (int k = 0; k < nframes; ++k)
					if (frames[k].kind == t->sockets[j].kind)
					{
						const float d = Dist3 (so->pos, t->sockets[j].pos);
						if (d > 180.0f && d < bd && fabsf (t->sockets[j].pos[2] - so->pos[2]) < 260.0f)
							bd = d, best = j;
					}
			}
			if (best >= 0)
			{
				const terrain_socket_t *o = &t->sockets[best];
				int						g = 0;
				for (int k = 0; k < nframes; ++k)
					if (frames[k].kind == o->kind)
						g = k;
				vec3_t ofwd, oside, b;
				SocketFrame (o, ofwd, oside);
				float bestd = 1e9f;
				for (int os = -1; os <= 1; os += 2)
				{
					const vec3_t c = {o->pos[0] + oside[0] * os * frames[g].lat + ofwd[0] * frames[g].fwd, o->pos[1] + oside[1] * os * frames[g].lat + ofwd[1] * frames[g].fwd,
									  o->pos[2] + frames[g].dz};
					if (Dist3 (a, c) < bestd)
					{
						bestd = Dist3 (a, c);
						VectorCopy (c, b);
					}
				}
				if (Terrain_SampleWorld (t, b) > 6.0f && LineClear (t, a, b, 10.0f) && MacroString (t, rng, a, b, b, true))
				{
					++count[i];
					++count[best];
					continue;
				}
			}
			// otherwise out to the nearest wall
			const vec3_t dirs[4] = {{side[0] * sign, side[1] * sign, 0.12f},
									{fwd[0] * 0.7f + side[0] * sign * 0.7f, fwd[1] * 0.7f + side[1] * sign * 0.7f, 0.14f},
									{fwd[0], fwd[1], 0.2f},
									{-side[0] * sign, -side[1] * sign, 0.12f}};
			for (int d = 0; d < 4; ++d)
			{
				vec3_t hit, dir;
				VectorCopy (dirs[d], dir);
				VectorNormalize (dir);
				if (!PropMarch (t, a, dir, 720.0f, hit) || Dist3 (a, hit) < 130.0f)
					continue;
				vec3_t e, an;
				VectorMA (hit, -3.0f, dir, e);
				VectorMA (hit, 8.0f, dir, an);
				if (LineClear (t, a, e, 10.0f) && MacroString (t, rng, a, e, an, false))
				{
					++count[i];
					break;
				}
			}
		}
	}
}

// A prayer-flag cord between two kit-carried points: cloth pennants hang from a catenary (the fairy-light strings stay in the Workshop).
static void FlagString (const vec3_t a, const vec3_t b)
{
	if (terrain_num_strings == MAX_TERRAIN_STRINGS)
		return;
	terrain_string_t *str = &terrain_strings[terrain_num_strings];
	memset (str, 0, sizeof (*str));
	VectorCopy (a, str->a);
	VectorCopy (b, str->b);
	const float len = Dist3 (a, b);
	str->sag = q_min (14.0f + len * 0.12f, 56.0f);
	str->num_bulbs = CLAMP (6, (int)(len / 11.0f), MAX_STRING_BULBS);
	for (int i = 0; i < str->num_bulbs; ++i)
	{
		const float f = ((float)i + 0.5f) / (float)str->num_bulbs;
		for (int k = 0; k < 3; ++k)
			str->bulbs[i][k] = a[k] + (b[k] - a[k]) * f;
		str->bulbs[i][2] -= str->sag * 4.0f * f * (1.0f - f) + 2.0f;
		str->colors[i] = (byte)((i + terrain_num_strings) & 3);
	}
	str->flags = true;
	str->a_kit = str->b_kit = true; // both ends are brushwork: no terrain anchor, the flags never go away
	str->active = true;
	++terrain_num_strings;
}

static void FlagStringLocal (const terrain_socket_t *so, float ax, float ay, float az, float bx, float by, float bz)
{
	vec3_t a, b;
	KitPoint (so, ax, ay, az, a);
	KitPoint (so, bx, by, bz, b);
	FlagString (a, b);
}

// Seal Cult temple dressing: seated seal statues in the candle niches, warm niche glows, a cyan rune glow, prayer flags across the nave.
static void MacroTempleSocket (const terrain_socket_t *so, qmodel_t *seal, qmodel_t *iceseal)
{
	static const float warm[3] = {1.0f, 0.58f, 0.22f}, cyan[3] = {0.25f, 0.82f, 0.95f};
	float			   yaw_in[2]; // statue headings for the +side and -side niche: facing the nave
	yaw_in[0] = so->yaw - 90.0f;
	yaw_in[1] = so->yaw + 90.0f;
	vec3_t p;
	switch (so->kind)
	{
	case TERRAIN_KIT_TEMPLE_CLOISTER:
		for (int sd = 0; sd < 2; ++sd)
		{
			const float sy = sd ? -1.0f : 1.0f;
			KitPoint (so, 0.0f, sy * 150.0f, 16.0f, p);
			KitProp (seal, p, yaw_in[sd], 0.75f);
			KitGlowAt (so, 0.0f, sy * 140.0f, 70.0f, 170.0f, warm);
		}
		KitGlowAt (so, 232.0f, 0.0f, 150.0f, 130.0f, cyan);
		FlagStringLocal (so, -128, -96, 156, 128, 96, 156);
		FlagStringLocal (so, -128, 96, 150, 128, -96, 150);
		break;
	case TERRAIN_KIT_TEMPLE_VAULT:
		for (int sd = 0; sd < 2; ++sd)
		{
			const float sy = sd ? -1.0f : 1.0f;
			KitPoint (so, 0.0f, sy * 166.0f, 16.0f, p);
			KitProp (seal, p, yaw_in[sd], 0.75f);
			KitGlowAt (so, 0.0f, sy * 156.0f, 70.0f, 170.0f, warm);
		}
		KitPoint (so, 0.0f, 0.0f, 48.0f, p);
		KitProp (iceseal, p, so->yaw + 180.0f, 1.0f);
		KitGlowAt (so, 0.0f, 0.0f, 96.0f, 190.0f, cyan);
		FlagStringLocal (so, -70, -156, 152, -70, 156, 152);
		FlagStringLocal (so, 70, 156, 152, 70, -156, 152);
		break;
	default: // the stair hall: a niche over each perch ledge, the rune lintel at the top
		for (int sd = 0; sd < 2; ++sd)
		{
			const float sy = sd ? -1.0f : 1.0f;
			KitPoint (so, 32.0f, sy * 160.0f, 88.0f, p);
			KitProp (seal, p, yaw_in[sd], 0.5f);
			KitGlowAt (so, 32.0f, sy * 146.0f, 130.0f, 170.0f, warm);
		}
		KitGlowAt (so, 226.0f, 0.0f, 296.0f, 190.0f, cyan);
		FlagStringLocal (so, 40, -158, 226, 40, 158, 226);
		FlagStringLocal (so, -110, 158, 192, -110, -158, 192);
		break;
	}
}

// Prayer flags over the Agartha gates and shrines of the rooms (no fairy bulbs here).
static void MacroAgarthaFlags (const terrain_socket_t *so)
{
	if (so->kind == TERRAIN_KIT_AGARTHA_GATE)
		FlagStringLocal (so, 46, -124, 222, 46, 124, 222);
	else if (so->kind == TERRAIN_KIT_AGARTHA_SHRINE)
		FlagStringLocal (so, 0, -58, 156, 0, 58, 156);
}

static qboolean MacroCableTry (const terrain_t *t, const terrain_socket_t *so, int variant, float sign, float run)
{
	static const vec3_t up = {0, 0, 1};
	vec3_t				fwd, side;
	SocketFrame (so, fwd, side);
	terrain_cable_t c;
	memset (&c, 0, sizeof (c));
	c.n = MAX_CABLE_PTS;
	// the arch's room-side knee gusset, then back into the room along the ceiling (variant 0) or around the wall (1)
	const vec3_t end = {so->pos[0] + side[0] * sign * 82.0f + fwd[0] * 42.0f, so->pos[1] + side[1] * sign * 82.0f + fwd[1] * 42.0f, so->pos[2] + 138.0f};
	vec3_t		 centre = {0, 0, 0};
	float		 rad = 0.0f, phi0 = 0.0f;
	if (variant)
	{
		if (!t->plan || so->room < 0 || so->room >= t->plan->num_rooms)
			return false;
		VectorCopy (t->plan->rooms[so->room].center, centre);
		rad = sqrtf ((so->pos[0] - centre[0]) * (so->pos[0] - centre[0]) + (so->pos[1] - centre[1]) * (so->pos[1] - centre[1]));
		if (rad < 100.0f)
			return false;
		static const float zoffs[3] = {120.0f, 180.0f, 70.0f};
		qboolean		   ok_centre = false;
		for (int zi = 0; zi < 3 && !ok_centre; ++zi)
		{
			centre[2] = so->pos[2] + zoffs[zi];
			ok_centre = Terrain_SampleWorld (t, centre) >= 20.0f;
		}
		if (!ok_centre)
			return false;
		phi0 = atan2f (so->pos[1] - centre[1], so->pos[0] - centre[0]);
	}
	for (int i = 0; i < c.n; ++i)
	{
		const float f = (float)i / (float)(c.n - 1); // 0 at the far end
		if (i == c.n - 1)
		{
			VectorCopy (end, c.pts[i]);
			VectorCopy (end, c.anchors[i]);
			c.kit[i] = true;
			continue;
		}
		vec3_t hit;
		if (variant == 0)
		{
			const vec3_t p0 = {end[0] + fwd[0] * run * (1.0f - f), end[1] + fwd[1] * run * (1.0f - f), so->pos[2] + 76.0f};
			if (Terrain_SampleWorld (t, p0) < 18.0f || !PropMarch (t, p0, up, 680.0f, hit))
				return false;
			VectorCopy (hit, c.pts[i]);
			c.pts[i][2] -= 5.0f;
			VectorCopy (hit, c.anchors[i]);
			c.anchors[i][2] += 8.0f;
		}
		else
		{
			// from the room's middle out to the wall, at angles stepping away from the doorway along the wall
			const float phi = phi0 + sign * (run / rad) * (1.0f - f);
			vec3_t		w = {cosf (phi), sinf (phi), 0.0f}, from;
			VectorCopy (centre, from);
			from[2] = centre[2] + 24.0f * f;
			if (Terrain_SampleWorld (t, from) < 18.0f || !PropMarch (t, from, w, rad * 2.4f + 240.0f, hit))
				return false;
			VectorMA (hit, -14.0f, w, c.pts[i]);
			VectorMA (hit, 8.0f, w, c.anchors[i]);
		}
		if (Terrain_SampleWorld (t, c.pts[i]) <= 1.0f)
			return false;
	}
	for (int i = 0; i + 1 < c.n; ++i)
		if (!LineClear (t, c.pts[i], c.pts[i + 1], -14.0f)) // a rough fracture wall may graze the chord
			return false;
	for (int i = 0; i < c.n; ++i)
		c.alive[i] = true;
	c.active = true;
	terrain_cables[terrain_num_cables++] = c;
	return true;
}

static qboolean MacroCable (const terrain_t *t, uint32_t *rng, const terrain_socket_t *so, int variant, float sign)
{
	const float r0 = 440.0f + 90.0f * PropFrac (rng);
	const float r1 = 260.0f + 70.0f * PropFrac (rng);
	return MacroCableTry (t, so, variant, sign, r0) || MacroCableTry (t, so, variant, sign, r1);
}

static void MacroCables (const terrain_t *t, uint32_t *rng)
{
	for (int i = 0; i < t->num_sockets && terrain_num_cables < MAX_TERRAIN_CABLES; ++i)
	{
		const terrain_socket_t *so = &t->sockets[i];
		if (so->kind != TERRAIN_KIT_BULKHEAD_ARCH)
			continue;
		const float sign = (PropRandom (rng) & 1) ? 1.0f : -1.0f;
		int			made = 0;
		// a ceiling run where the ceiling is in reach, then a run around the wall (either way round)
		if (MacroCable (t, rng, so, 0, sign))
			++made;
		for (int k = 0; k < 2 && made < 2 && terrain_num_cables < MAX_TERRAIN_CABLES; ++k)
			if (MacroCable (t, rng, so, 1, k ? sign : -sign))
				++made;
	}
}

static void BuildMacro (const terrain_t *t, uint32_t *rng)
{
	qmodel_t *xmas = PropModel ("progs/misc_xmastree.mdl");
	qmodel_t *tree = PropModel ("progs/kebby/balxj_tree_a.mdl"), *baubles = PropModel ("progs/kebby/balxj_tree_baubles.mdl");
	qmodel_t *gift = PropModel ("progs/kebby/kebby_xjgift.mdl");
	qmodel_t *axeman = PropModel ("progs/hyperborea/statue_axeman.mdl"), *raven = PropModel ("progs/hyperborea/statue_raven.mdl");
	qmodel_t *relics[3] = {PropModel ("progs/hyperborea/statue_seal.mdl"), PropModel ("progs/hyperborea/statue_iceseal.mdl"), PropModel ("progs/hyperborea/mural_seal.mdl")};
	qmodel_t *plinth[2] = {PropModel ("progs/misc_plinth1.mdl"), PropModel ("progs/misc_plinth2.mdl")};
	qmodel_t *rune[4] = {PropModel ("progs/key_rune1.mdl"), PropModel ("progs/key_rune2.mdl"), PropModel ("progs/key_rune3.mdl"), PropModel ("progs/key_rune4.mdl")};
	const qboolean festive = xmas || tree;

	// the landmarks first, so their lights survive the glow budget
	static const float amber[3] = {1.0f, 0.68f, 0.28f}, teal[3] = {0.25f, 0.78f, 0.75f}, gold[3] = {0.95f, 0.70f, 0.25f};
	for (int pass = 0; pass < 2; ++pass)
		for (int i = 0; i < t->num_sockets; ++i)
		{
			const terrain_socket_t *so = &t->sockets[i];
			const int				zone = RoomZone (t, so->room);
			if (pass == 0)
			{
				if (so->kind == TERRAIN_KIT_HEADFRAME)
					KitGlow (so, 160.0f, 210.0f, amber);
				else if (so->kind == TERRAIN_KIT_BULKHEAD_ARCH)
					KitGlow (so, 150.0f, 190.0f, amber);
				else if (so->kind == TERRAIN_KIT_AGARTHA_GATE)
					KitGlow (so, 196.0f, 170.0f, teal);
				else if (so->kind == TERRAIN_KIT_SCAFFOLD_TOWER)
					KitGlow (so, 224.0f, 220.0f, amber);
				else if (so->kind == TERRAIN_KIT_RIM_WALKWAY)
					KitGlow (so, 88.0f, 190.0f, amber);
				else if (so->kind == TERRAIN_KIT_STAIR_FLIGHT)
					KitGlow (so, 148.0f, 180.0f, amber);
			}
			else if (so->kind == TERRAIN_KIT_AGARTHA_SHRINE)
				KitGlow (so, 72.0f, 170.0f, gold);
			else if (so->kind == TERRAIN_KIT_PIER_COLLAR)
				KitGlow (so, 56.0f, 180.0f, amber);
			else if (so->kind == TERRAIN_KIT_BRIDGE_SPAN && zone == ZONE_BASALT)
				KitGlow (so, 70.0f, 180.0f, amber);
		}
	for (int i = 0; i < t->num_sockets; ++i)
		if (t->sockets[i].kind == TERRAIN_KIT_AGARTHA_PLINTH || t->sockets[i].kind == TERRAIN_KIT_AGARTHA_SHRINE)
			MacroAgarthaSocket (t, rng, &t->sockets[i], relics, plinth, rune);
	// the temples' lights and the Agartha flags before the rooms' dressing, so the glow and string budgets cannot starve them
	for (int i = 0; i < t->num_sockets; ++i)
		if (t->sockets[i].kind >= TERRAIN_KIT_TEMPLE_CLOISTER && t->sockets[i].kind <= TERRAIN_KIT_TEMPLE_VAULT)
			MacroTempleSocket (&t->sockets[i], relics[0], relics[1]);
		else
			MacroAgarthaFlags (&t->sockets[i]);
	if (t->plan)
		for (int i = 0; i < t->plan->num_rooms; ++i)
		{
			const terrain_plan_room_t *r = &t->plan->rooms[i];
			switch (RoomZone (t, i))
			{
			case ZONE_WORKSHOP:
				if (festive)
					MacroWorkshopRoom (t, rng, r, xmas, tree, baubles, gift);
				break;
			case ZONE_CREVASSE:
				MacroCrevasseRoom (t, rng, r);
				break;
			case ZONE_BASALT:
				MacroBasaltRoom (t, rng, r, axeman, raven);
				break;
			default:
				break;
			}
			MacroRoofCrystals (t, rng, r);
		}
	MacroRoomClearLights (t);
	MacroNavStrings (t);
	if (festive)
		MacroStrings (t, rng);
	MacroCables (t, rng);
}


void R_TerrainProps_Rebuild (const terrain_t *t)
{
	terrain_num_props = terrain_num_strings = terrain_num_glows = 0;
	terrain_num_crystals = terrain_num_cables = terrain_num_nav_strings = 0;
	terrain_props_for = t;
	if (!t)
		return;
	const int set = R_TerrainStyle_Get ()->props;
	uint32_t  rng = t->seed * 0x2545f491u + 0x6d2b79f5u;
	if (!rng)
		rng = 1;
	vec3_t spot;
	if (IsMacro (t) && set != TERRAIN_PROPS_NONE) // macro caves dress by zone and kit socket instead of at random
	{
		BuildMacro (t, &rng);
		Con_DPrintf ("terrain: macro style %d props %d crystals %d strings %d cables %d lights %d\n", R_TerrainStyle_Current (), terrain_num_props,
					 terrain_num_crystals, terrain_num_strings, terrain_num_cables, terrain_num_glows);
		return;
	}
	if (set == TERRAIN_PROPS_WORKSHOP)
	{
		qmodel_t *xmas = PropModel ("progs/misc_xmastree.mdl");
		qmodel_t *tree = PropModel ("progs/kebby/balxj_tree_a.mdl"), *baubles = PropModel ("progs/kebby/balxj_tree_baubles.mdl");
		qmodel_t *gift = PropModel ("progs/kebby/kebby_xjgift.mdl");
		for (int i = 0; i < 7; ++i)
			if (PropFloor (t, &rng, 48.0f, spot))
			{
				const float yaw = PropFrac (&rng) * 360.0f;
				if ((i & 1) && tree)
				{
					AddProp (tree, spot, yaw, 0);
					AddProp (baubles, spot, yaw, 0);
				}
				else
					AddProp (xmas ? xmas : tree, spot, yaw, 0);
				// presents round the foot of each tree
				for (int g = 0; g < 3; ++g)
				{
					vec3_t gp, down = {0, 0, -1}, hit;
					const float ang = PropFrac (&rng) * 6.283f, r = 34.0f + PropFrac (&rng) * 20.0f;
					VectorCopy (spot, gp);
					gp[0] += cosf (ang) * r;
					gp[1] += sinf (ang) * r;
					gp[2] += 40.0f;
					if (Terrain_SampleWorld (t, gp) > 8.0f && PropMarch (t, gp, down, 120.0f, hit))
					{
						hit[2] -= 1.0f;
						AddProp (gift, hit, PropFrac (&rng) * 360.0f, (int)(PropRandom (&rng) % 4));
					}
				}
				vec3_t lamp;
				VectorCopy (spot, lamp);
				lamp[2] += 64.0f;
				AddGlow (lamp, 200.0f, 1.0f, 0.75f, 0.45f, 0.08f);
			}
		BuildStrings (t, &rng);
	}
	else if (set == TERRAIN_PROPS_GLACIER)
	{
		for (int i = 0; i < 5; ++i)
			if (PropOpenPoint (t, &rng, 48.0f, spot)) // the field saturates near 63 units
				AddGlow (spot, 380.0f, 0.15f, 0.55f, 0.85f, 0.0f);
	}
	else if (set == TERRAIN_PROPS_AGARTHA)
	{
		qmodel_t *plinth[2] = {PropModel ("progs/misc_plinth1.mdl"), PropModel ("progs/misc_plinth2.mdl")};
		qmodel_t *rune[4] = {PropModel ("progs/key_rune1.mdl"), PropModel ("progs/key_rune2.mdl"), PropModel ("progs/key_rune3.mdl"), PropModel ("progs/key_rune4.mdl")};
		qmodel_t *pots[3] = {PropModel ("progs/brk_pot1a.mdl"), PropModel ("progs/brk_pot2a.mdl"), PropModel ("progs/brk_vase1.mdl")};
		qmodel_t *statue[3] = {PropModel ("progs/misc_jstatue_02.mdl"), PropModel ("progs/misc_jstatue_03.mdl"), PropModel ("progs/misc_tutstatue.mdl")};
		for (int i = 0; i < 6; ++i)
			if (PropFloor (t, &rng, 48.0f, spot))
			{
				const float yaw = (float)(PropRandom (&rng) % 4) * 90.0f;
				AddProp (plinth[i & 1], spot, yaw, 0);
				vec3_t top;
				VectorCopy (spot, top);
				top[2] += 30.0f;
				AddProp (rune[i & 3], top, yaw, 0);
				AddGlow (top, 220.0f, (i & 1) ? 0.35f : 0.9f, (i & 1) ? 1.0f : 0.65f, (i & 1) ? 0.8f : 0.3f, 0.05f);
			}
		for (int i = 0; i < 5; ++i)
			if (PropFloor (t, &rng, 48.0f, spot))
				AddProp (statue[i % 3], spot, PropFrac (&rng) * 360.0f, 0);
		for (int i = 0; i < 10; ++i)
			if (PropFloor (t, &rng, 40.0f, spot))
			{
				AddProp (pots[PropRandom (&rng) % 3], spot, PropFrac (&rng) * 360.0f, 0);
				if ((i % 3) == 0) // an unseen fire nearby: warm light on the pots
				{
					spot[2] += 24.0f;
					AddGlow (spot, 170.0f, 1.0f, 0.62f, 0.3f, 0.35f);
				}
			}
	}
	if (set != TERRAIN_PROPS_NONE)
	{
		AddStatues (t);
		AddSeals (t);
	}
	Con_DPrintf ("terrain: style %d props %d strings %d lights %d\n", R_TerrainStyle_Current (), terrain_num_props, terrain_num_strings, terrain_num_glows);
}

/*
Client frame, from CL_UpdateTEnts: the props go into the visible entity list as temporary
entities and their lights into cl_dlights, so monsters and the player's weapon see them too.
*/
/*
A point inside one of the cave's buildings (sv_ruins.c: brush models from maps/hyperborea/, or the kit pieces in maps/kit/): the props
are placed from the seed alone and do not know where the server stood them, so they are left out
there when drawn.
*/
static qboolean InStructure (const vec3_t p)
{
	for (int i = 1; i < cl.num_entities; ++i)
	{
		const entity_t *e = &cl.entities[i];
		if (!e->model || e->model->type != mod_brush)
			continue;
		const qboolean kit = !strncmp (e->model->name, "maps/kit/", 9);
		if (!kit && strncmp (e->model->name, "maps/hyperborea/", 16))
			continue;
		vec3_t l;
		VectorSubtract (p, e->origin, l);
		if (kit && e->angles[1] != 0.0f) // kit pieces are yawed to their sockets: take the point into the piece's own frame
		{
			const float rad = -e->angles[1] * (float)(M_PI / 180.0), c = cosf (rad), sn = sinf (rad), x = l[0], y = l[1];
			l[0] = x * c - y * sn;
			l[1] = x * sn + y * c;
		}
		int a = 0;
		while (a < 3 && l[a] > e->model->mins[a] - 16.0f && l[a] < e->model->maxs[a] + 16.0f)
			++a;
		if (a == 3)
			return true;
	}
	return false;
}

// Dig-aware cleanup: whatever hangs on a surface that has been dug to air goes away, so nothing floats. Kit-anchored things stay.
static qboolean AnchorDug (const terrain_t *t, const vec3_t anchor)
{
	return Terrain_SampleWorld (t, anchor) > 6.0f;
}

static void RefreshActive (const terrain_t *t)
{
	for (int i = 0; i < terrain_num_props; ++i)
	{
		terrain_prop_t *p = &terrain_props[i];
		p->active = !p->has_anchor || p->kit_anchored || !AnchorDug (t, p->anchor);
	}
	for (int i = 0; i < terrain_num_glows; ++i)
	{
		terrain_glow_t *g = &terrain_glows[i];
		g->active = !g->has_anchor || g->kit_anchored || !AnchorDug (t, g->anchor);
	}
	for (int i = 0; i < terrain_num_crystals; ++i)
	{
		terrain_crystal_t *c = &terrain_crystals[i];
		c->active = c->kit_anchored || !AnchorDug (t, c->anchor);
	}
	for (int i = 0; i < terrain_num_strings; ++i)
	{
		terrain_string_t *str = &terrain_strings[i];
		str->active = !str->has_anchors || ((str->a_kit || !AnchorDug (t, str->anchor_a)) && (str->b_kit || !AnchorDug (t, str->anchor_b)));
	}
	for (int i = 0; i < terrain_num_cables; ++i)
	{
		terrain_cable_t *c = &terrain_cables[i];
		c->active = false;
		for (int k = 0; k < c->n; ++k)
			c->alive[k] = c->kit[k] || !AnchorDug (t, c->anchors[k]);
		for (int k = 0; k + 1 < c->n; ++k)
			c->active |= c->alive[k] && c->alive[k + 1];
	}
	for (int i = 0; i < terrain_num_nav_strings; ++i)
	{
		terrain_nav_string_t *ns = &terrain_nav_strings[i];
		ns->active = false;
		for (int k = 0; k < ns->npts; ++k)
			ns->alive[k] = !ns->anchored[k] || !AnchorDug (t, ns->anchors[k]);
		for (int k = 0; k + 1 < ns->npts; ++k)
			ns->active |= ns->alive[k] && ns->alive[k + 1];
	}
}

static void TerrainPropsStats_f (void)
{
	if (!terrain_props_for || terrain_props_for != terrain_client)
	{
		Con_Printf ("terrain_props: no props for the current terrain\n");
		return;
	}
	RefreshActive (terrain_props_for);
	int p = 0, c = 0, s = 0, g = 0, k = 0;
	for (int i = 0; i < terrain_num_props; ++i)
		p += terrain_props[i].active;
	for (int i = 0; i < terrain_num_crystals; ++i)
		c += terrain_crystals[i].active;
	for (int i = 0; i < terrain_num_strings; ++i)
		s += terrain_strings[i].active;
	for (int i = 0; i < terrain_num_glows; ++i)
		g += terrain_glows[i].active;
	for (int i = 0; i < terrain_num_cables; ++i)
		k += terrain_cables[i].active;
	Con_Printf ("terrain_props: props %d/%d crystals %d/%d strings %d/%d glows %d/%d cables %d/%d nav_strings %d\n", p, terrain_num_props, c, terrain_num_crystals, s,
				terrain_num_strings, g, terrain_num_glows, k, terrain_num_cables, terrain_num_nav_strings);
	if (Cmd_Argc () > 1)
	{
		for (int i = 0; i < terrain_num_props; ++i)
			if (terrain_props[i].active && terrain_props[i].has_anchor && !terrain_props[i].kit_anchored && !InStructure (terrain_props[i].origin))
			{
				Con_Printf ("terrain_props_sample: prop %.0f %.0f %.0f %s\n", terrain_props[i].origin[0], terrain_props[i].origin[1], terrain_props[i].origin[2],
							terrain_props[i].model ? terrain_props[i].model->name : "");
				break;
			}
		for (int i = 0; i < terrain_num_crystals; ++i)
			if (terrain_crystals[i].active && !terrain_crystals[i].kit_anchored && !terrain_crystals[i].dark)
			{
				Con_Printf ("terrain_props_sample: crystal %.0f %.0f %.0f %.2f %.2f %.2f\n", terrain_crystals[i].origin[0], terrain_crystals[i].origin[1],
							terrain_crystals[i].origin[2], terrain_crystals[i].normal[0], terrain_crystals[i].normal[1], terrain_crystals[i].normal[2]);
				break;
			}
	}
}

void R_TerrainProps_Init (void)
{
	Cmd_AddCommand ("terrain_props_stats", TerrainPropsStats_f);
}

void R_Terrain_AddEntities (void)
{
	if (!terrain_props_for || terrain_props_for != terrain_client || !r_terrain_props.value || R_TerrainStyle_Current () == 0)
		return;
	RefreshActive (terrain_props_for);
	for (int i = 0; i < terrain_num_props; ++i)
	{
		const terrain_prop_t *p = &terrain_props[i];
		if (!p->active || (!p->kit_anchored && InStructure (p->origin)))
			continue;
		entity_t *ent = CL_NewTempEntity ();
		if (!ent)
			break;
		ent->model = p->model;
		VectorCopy (p->origin, ent->origin);
		ent->angles[1] = p->yaw;
		ent->skinnum = p->skin;
		ent->frame = p->frame;
		ent->netstate.scale = p->scale;
	}
	const room_sync_t *rs = CL_MissionRooms_Get ();
	int				   order[MAX_TERRAIN_GLOWS];
	float			   score[MAX_TERRAIN_GLOWS];
	int				   nglows = 0;
	for (int i = 0; i < terrain_num_glows; ++i)
	{
		const terrain_glow_t *g = &terrain_glows[i];
		if (!g->active || (!g->kit_anchored && InStructure (g->origin)))
			continue;
		if (g->room >= 0)
		{
			if (!rs)
				continue;
			const qboolean lit = ((rs->cleared_mask >> g->room) & 1u) != 0 || rs->active_room == g->room || rs->extract_room == g->room;
			if (!lit)
				continue;
		}
		vec3_t d;
		VectorSubtract (g->origin, r_origin, d);
		const float dist2 = DotProduct (d, d);
		if (dist2 > 1800.0f * 1800.0f)
			continue; // cull distant room/kit glows to keep CPU chunk lighting fast
		float s = dist2;
		if (g->priority > 0)
			s *= 0.25f; // keep cleared/active room lights near the front of the dlight budget
		order[nglows] = i;
		score[nglows] = s;
		++nglows;
	}
	// Selection-sort the top MAX_TERRAIN_DLIGHTS nearest glows so MAX_DLIGHTS (64) never starves flares or the current room
	const int	emit = q_min (nglows, MAX_TERRAIN_DLIGHTS);
	const float qtime = floorf ((float)cl.time * 8.0f) * 0.125f; // 8 Hz flicker step preserves Terrain_LitFresh cache
	for (int a = 0; a < emit; ++a)
	{
		int best = a;
		for (int b = a + 1; b < nglows; ++b)
			if (score[b] < score[best])
				best = b;
		if (best != a)
		{
			const int	ti = order[a];
			const float ts = score[a];
			order[a] = order[best];
			score[a] = score[best];
			order[best] = ti;
			score[best] = ts;
		}
		const int			  idx = order[a];
		const terrain_glow_t *g = &terrain_glows[idx];
		dlight_t			 *dl = CL_AllocDlight (TERRAIN_LIGHT_KEY + a);
		VectorCopy (g->origin, dl->origin);
		vec3_t gd;
		VectorSubtract (g->origin, r_origin, gd);
		const float flick = (g->flicker > 0.0f && DotProduct (gd, gd) < 650.0f * 650.0f) ? g->flicker : 0.0f;
		const float wobble = flick > 0.0f ? (1.0f - flick * (0.5f + 0.5f * sinf (qtime * 9.0f + (float)idx * 2.3f) * sinf (qtime * 3.7f + (float)idx))) : 1.0f;
		const float style_scale = g->room >= 0 ? 1.0f : (R_TerrainStyle_Current () == 1 ? 0.85f : 1.0f);
		dl->radius = g->radius * wobble * style_scale;
		dl->die = cl.time + 0.1;
		VectorCopy (g->color, dl->color);
	}
}

static int PushBulb (terrain_gpuvert_t *out, const vec3_t c, float r, const byte rgb[3])
{
	static const float dirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
	static const int   faces[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4}, {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
	int				   n = 0;
	for (int f = 0; f < 8; ++f)
		for (int k = 0; k < 3; ++k)
		{
			terrain_gpuvert_t *v = &out[n++];
			const float		  *d = dirs[faces[f][k]];
			const float		   stretch = d[2] < 0.0f ? 1.6f : 1.0f; // bulbs hang to a point
			for (int a = 0; a < 3; ++a)
				v->pos[a] = c[a] + d[a] * r * stretch;
			v->light[0] = rgb[0];
			v->light[1] = rgb[1];
			v->light[2] = rgb[2];
			v->light[3] = 0;
			v->params[0] = 2;
			v->params[1] = 0;
			v->params[2] = TERRAIN_GPU_FULLBRIGHT;
			v->params[3] = 255;
		}
	return n;
}

// Vertices are pushed every frame with their final colour, so cloth, cord and iron take the cave's light here. glow: the share of
// the colour that shows without any light.
static void LitColor (const vec3_t at, const byte rgb[3], float glow, byte out[3])
{
	float light[3] = {1.0f, 1.0f, 1.0f};
	if (R_TerrainLightsModels ())
		R_TerrainLightAt (at, NULL, light);
	for (int c = 0; c < 3; ++c)
		out[c] = (byte)q_min (255.0f, rgb[c] * q_min (1.4f, R_TerrainLightsModels () ? glow + light[c] : 1.0f));
}

static int PushCordColor (terrain_gpuvert_t *out, const vec3_t a, const vec3_t b, const byte cord[3])
{
	const vec3_t offs[2] = {{0.8f, 0.0f, 0.0f}, {0.0f, 0.8f, 0.0f}};
	int			 n = 0;
	for (int s = 0; s < 2; ++s)
	{
		vec3_t q[4];
		VectorAdd (a, offs[s], q[0]);
		VectorSubtract (a, offs[s], q[1]);
		VectorSubtract (b, offs[s], q[2]);
		VectorAdd (b, offs[s], q[3]);
		static const int order[6] = {0, 1, 2, 0, 2, 3};
		for (int k = 0; k < 6; ++k)
		{
			terrain_gpuvert_t *v = &out[n++];
			VectorCopy (q[order[k]], v->pos);
			v->light[0] = cord[0];
			v->light[1] = cord[1];
			v->light[2] = cord[2];
			v->light[3] = 0;
			v->params[0] = 2;
			v->params[1] = 0;
			v->params[2] = TERRAIN_GPU_FULLBRIGHT;
			v->params[3] = 255;
		}
	}
	return n;
}

static int PushCord (terrain_gpuvert_t *out, const vec3_t a, const vec3_t b)
{
	static const byte cord_color[3] = {14, 30, 16};
	byte			  cord[3];
	LitColor (a, cord_color, 0.0f, cord);
	return PushCordColor (out, a, b, cord);
}

static void PushTri (terrain_gpuvert_t *v, const vec3_t a, const vec3_t b, const vec3_t c, const byte rgb[3])
{
	const float *pts[3] = {a, b, c};
	for (int k = 0; k < 3; ++k)
	{
		VectorCopy (pts[k], v[k].pos);
		v[k].light[0] = rgb[0];
		v[k].light[1] = rgb[1];
		v[k].light[2] = rgb[2];
		v[k].light[3] = 0;
		v[k].params[0] = 2;
		v[k].params[1] = 0;
		v[k].params[2] = TERRAIN_GPU_FULLBRIGHT;
		v[k].params[3] = 255;
	}
}

// Shade of one facet: a fixed key light from above and the side gives every face its own value, so the cluster reads as cut stone.
static void FacetColor (const vec3_t a, const vec3_t b, const vec3_t c, const float base[3], float lift, byte rgb[3])
{
	vec3_t e1, e2, n;
	VectorSubtract (b, a, e1);
	VectorSubtract (c, a, e2);
	CrossProduct (e1, e2, n);
	VectorNormalize (n);
	const float k = CLAMP (0.0f, 0.72f + 0.38f * (n[0] * 0.35f + n[1] * 0.25f + fabsf (n[2]) * 0.55f) + lift, 1.0f) * 0.5f * 255.0f;
	rgb[0] = (byte)(base[0] * k);
	rgb[1] = (byte)(base[1] * k);
	rgb[2] = (byte)(base[2] * k);
}

// A cluster of 3 to 5 hexagonal pointed shards leaning out of a surface along its normal. CRYSTAL_SHARD_VERTS vertices per shard.
static int PushCrystal (terrain_gpuvert_t *out, const terrain_crystal_t *cr)
{
	static const float ice[3] = {0.62f, 0.93f, 1.0f}, roof[3] = {0.42f, 0.78f, 0.96f}, rock[3] = {0.2f, 0.18f, 0.19f};
	uint32_t		   rng = cr->seed ? cr->seed : 1u;
	const int		   shards = 3 + (int)(PropRandom (&rng) % 3);
	int				   n = 0;
	vec3_t			   side0, side1;
	if (fabsf (cr->normal[2]) < 0.9f)
	{
		const vec3_t up = {0, 0, 1};
		CrossProduct (cr->normal, up, side0);
	}
	else
	{
		const vec3_t fwd = {1, 0, 0};
		CrossProduct (cr->normal, fwd, side0);
	}
	VectorNormalize (side0);
	CrossProduct (cr->normal, side0, side1);
	// Sample cave lighting ONCE per crystal cluster instead of 60x across every shard facet
	float cr_light[3] = {1.0f, 1.0f, 1.0f};
	const qboolean use_light = R_TerrainLightsModels ();
	if (use_light)
		R_TerrainLightAt (cr->origin, NULL, cr_light);
	const float *col = cr->dark ? rock : cr->ceiling ? roof : ice;
	const float	 glow = cr->dark ? 0.0f : cr->ceiling ? 0.28f : 0.35f;
	float		 lscale[3];
	for (int c = 0; c < 3; ++c)
		lscale[c] = use_light ? q_min (1.25f, glow + cr_light[c]) : 1.0f;
	for (int sh = 0; sh < shards; ++sh)
	{
		vec3_t axis, base, ring0[6], ring1[6], tip;
		const float lean = 0.15f + 0.5f * PropFrac (&rng), turn = PropFrac (&rng) * 6.283f, len = cr->size * (0.55f + 0.9f * PropFrac (&rng)) * (sh ? 1.0f : 1.35f);
		const float rad = len * (cr->dark ? 0.3f : 0.16f), spread = cr->size * 0.3f * (sh ? 1.0f : 0.0f), ang = PropFrac (&rng) * 6.283f;
		for (int a = 0; a < 3; ++a)
		{
			axis[a] = cr->normal[a] + lean * (cosf (turn) * side0[a] + sinf (turn) * side1[a]);
			base[a] = cr->origin[a] + spread * (cosf (ang) * side0[a] + sinf (ang) * side1[a]) - cr->normal[a] * 2.0f;
		}
		VectorNormalize (axis);
		vec3_t u, v;
		const vec3_t ref = {fabsf (axis[2]) < 0.9f ? 0.0f : 1.0f, 0.0f, fabsf (axis[2]) < 0.9f ? 1.0f : 0.0f};
		CrossProduct (axis, ref, u);
		VectorNormalize (u);
		CrossProduct (axis, u, v);
		for (int k = 0; k < 6; ++k)
		{
			const float c = cosf ((float)k * 1.0472f) * rad, sn = sinf ((float)k * 1.0472f) * rad;
			for (int a = 0; a < 3; ++a)
			{
				ring0[k][a] = base[a] + c * u[a] + sn * v[a];
				ring1[k][a] = base[a] + axis[a] * len * 0.68f + (c * u[a] + sn * v[a]) * (cr->dark ? 0.7f : 1.0f);
			}
		}
		VectorMA (base, len, axis, tip);
		for (int k = 0; k < 6; ++k)
		{
			const int k2 = (k + 1) % 6;
			byte	  rgb[3];
			FacetColor (ring0[k], ring0[k2], ring1[k2], col, cr->dark ? 0.0f : 0.05f, rgb);
			for (int c = 0; c < 3; ++c)
				rgb[c] = (byte)q_min (255.0f, (float)rgb[c] * lscale[c]);
			PushTri (out + n, ring0[k], ring0[k2], ring1[k2], rgb);
			PushTri (out + n + 3, ring0[k], ring1[k2], ring1[k], rgb);
			n += 6;
			FacetColor (ring1[k], ring1[k2], tip, col, cr->dark ? 0.0f : 0.22f, rgb);
			for (int c = 0; c < 3; ++c)
				rgb[c] = (byte)q_min (255.0f, (float)rgb[c] * lscale[c]);
			PushTri (out + n, ring1[k], ring1[k2], tip, rgb);
			n += 3;
		}
	}
	return n;
}

static int PushCable (terrain_gpuvert_t *out, const vec3_t a, const vec3_t b)
{
	static const byte iron_color[3] = {60, 63, 72}; // unlit it was a third of this
	byte			  iron[3];
	const vec3_t	  offs[2] = {{1.9f, 0.0f, 0.0f}, {0.0f, 1.9f, 0.0f}};
	int				  n = 0;
	LitColor (a, iron_color, 0.0f, iron);
	for (int s = 0; s < 2; ++s)
	{
		vec3_t q[4];
		VectorAdd (a, offs[s], q[0]);
		VectorSubtract (a, offs[s], q[1]);
		VectorSubtract (b, offs[s], q[2]);
		VectorAdd (b, offs[s], q[3]);
		PushTri (out + n, q[0], q[1], q[2], iron);
		PushTri (out + n + 3, q[0], q[2], q[3], iron);
		n += 6;
	}
	return n;
}

static int CableVertBound (const terrain_cable_t *c)
{
	return (c->n - 1) * 12 + MAX_CABLE_BULBS * 24;
}

static int PushCableRun (terrain_gpuvert_t *out, const terrain_cable_t *c)
{
	static const byte amber[3] = {127, 87, 36};
	int				  n = 0, bulbs = 0;
	float			  next = 48.0f, travelled = 0.0f; // a marker every 96 units along the run, the first half a spacing in
	for (int k = 0; k + 1 < c->n; ++k)
	{
		vec3_t d;
		VectorSubtract (c->pts[k + 1], c->pts[k], d);
		const float len = VectorLength (d);
		if (c->alive[k] && c->alive[k + 1])
		{
			n += PushCable (out + n, c->pts[k], c->pts[k + 1]);
			for (; next < travelled + len && bulbs < MAX_CABLE_BULBS; next += 96.0f, ++bulbs)
			{
				vec3_t pt;
				VectorMA (c->pts[k], (next - travelled) / len, d, pt);
				pt[2] -= 4.5f;
				n += PushBulb (out + n, pt, 3.2f, amber);
			}
		}
		else
			for (; next < travelled + len; next += 96.0f)
				;
		travelled += len;
	}
	return n;
}

static int NavStringVertBound (const terrain_nav_string_t *ns)
{
	return (ns->npts - 1) * 12 + ns->nbulbs * 24;
}

// Multi-source BFS hop distance to the active navigation targets over the macro room graph (<= 16 rooms):
// extraction room > active defense room > final button room > all remaining unheld holdout rooms.
static void NavTargetHops (const terrain_plan_t *plan, const room_sync_t *rs, int hop[TERRAIN_PLAN_ROOMS])
{
	for (int i = 0; i < TERRAIN_PLAN_ROOMS; ++i)
		hop[i] = 999;
	if (!plan || !rs || plan->num_rooms <= 0)
		return;
	int q[TERRAIN_PLAN_ROOMS], head = 0, tail = 0;
	if (rs->extract_room >= 0 && rs->extract_room < plan->num_rooms)
	{
		hop[rs->extract_room] = 0;
		q[tail++] = rs->extract_room;
	}
	else if (rs->active_room >= 0 && rs->active_room < plan->num_rooms)
	{
		hop[rs->active_room] = 0;
		q[tail++] = rs->active_room;
	}
	else if (rs->guide_room >= 0 && rs->guide_room < plan->num_rooms)
	{
		hop[rs->guide_room] = 0;
		q[tail++] = rs->guide_room;
	}
	else
	{
		const unsigned remain = rs->hold_mask & ~rs->cleared_mask;
		for (int r = 0; r < plan->num_rooms; ++r)
			if ((remain >> r) & 1u)
			{
				hop[r] = 0;
				q[tail++] = r;
			}
	}
	while (head < tail)
	{
		const int u = q[head++];
		for (int e = 0; e < plan->num_edges; ++e)
		{
			const int a = plan->edges[e].a, b = plan->edges[e].b;
			const int v = (a == u) ? b : (b == u) ? a : -1;
			if (v >= 0 && v < plan->num_rooms && hop[v] > hop[u] + 1)
			{
				hop[v] = hop[u] + 1;
				q[tail++] = v;
			}
		}
	}
}

// Hallway connector Christmas lights: unlit until one end clears; once either (or both!) ends clear,
// continuously chase toward the next remaining objective room(s) instead of going static, and reverse
// across the whole cave toward extraction once called.
static int PushNavString (terrain_gpuvert_t *out, const terrain_nav_string_t *ns, const room_sync_t *rs, const int hop[TERRAIN_PLAN_ROOMS], float time)
{
	static const byte nav_cord[3] = {10, 22, 12};
	int				  n = 0;
	for (int k = 0; k + 1 < ns->npts; ++k)
		if (ns->alive[k] && ns->alive[k + 1])
			n += PushCordColor (out + n, ns->pts[k], ns->pts[k + 1], nav_cord);
	// mode: 0 unlit, 1 chase a->b, -1 chase b->a, 2 gentle dim solid (equal-hop cleared tie), 3 extraction equal-hop pulse
	int mode = 0;
	const int ha = (ns->a >= 0 && ns->a < TERRAIN_PLAN_ROOMS) ? hop[ns->a] : 999;
	const int hb = (ns->b >= 0 && ns->b < TERRAIN_PLAN_ROOMS) ? hop[ns->b] : 999;
	if (rs->extract_room >= 0)
	{
		mode = ha > hb ? 1 : hb > ha ? -1 : 3;
	}
	else
	{
		const qboolean ca = ns->a >= 0 && ((rs->cleared_mask >> ns->a) & 1u) != 0;
		const qboolean cb = ns->b >= 0 && ((rs->cleared_mask >> ns->b) & 1u) != 0;
		if (ca || cb)
		{
			if (ha < 999 && hb < 999 && ha != hb)
				mode = ha > hb ? 1 : -1; // keep pointing through cleared rooms toward the next target cavern(s)
			else if (ca != cb)
				mode = ca ? 1 : -1;
			else
				mode = 2;
		}
	}
	const int phase = (int)(time * 5.0f);
	for (int i = 0; i < ns->nbulbs; ++i)
	{
		const int seg = ns->seg[i];
		if (seg + 1 >= ns->npts || !ns->alive[seg] || !ns->alive[seg + 1])
			continue;
		const float *c = bulb_colors[ns->colors[i] % 5];
		float		 level = 0.03f; // unlit glass bulb
		if (mode == 2)
			level = 0.22f; // subtle solid on equal-hop side ties so directional chases stand out
		else if (mode == 3)
			level = (phase & 1) ? 0.52f : 0.20f;
		else if (mode == 1 || mode == -1)
		{
			// Traveling chase pulse of 2 bright bulbs every 5 steps, moving toward the target room
			const int pos = mode > 0 ? (i - phase) : (i + phase);
			const int m = ((pos % 5) + 5) % 5;
			level = (m < 2) ? 0.54f : (rs->extract_room >= 0 ? 0.10f : 0.05f);
		}
		const byte rgb[3] = {(byte)q_min (255.0f, c[0] * level * 255.0f), (byte)q_min (255.0f, c[1] * level * 255.0f),
							 (byte)q_min (255.0f, c[2] * level * 255.0f)};
		n += PushBulb (out + n, ns->bulbs[i], mode == 0 ? 3.0f : 4.2f, rgb);
	}
	return n;
}

// Strings of lights, crystals and cable runs, drawn with the terrain pipeline already bound.
void R_TerrainProps_Draw (cb_context_t *cbx)
{
	const room_sync_t *rs = CL_MissionRooms_Get ();
	const qboolean	   draw_nav = rs != NULL && terrain_num_nav_strings > 0;
	if ((!terrain_num_strings && !terrain_num_crystals && !terrain_num_cables && !draw_nav) || terrain_props_for != terrain_client || !r_terrain_props.value)
		return;
	int total = 0;
	for (int s = 0; s < terrain_num_strings; ++s)
		if (terrain_strings[s].active)
			total += terrain_strings[s].num_bulbs * 24 + (terrain_strings[s].num_bulbs + 1) * 12;
	for (int c = 0; c < terrain_num_crystals; ++c)
		if (terrain_crystals[c].active)
			total += CRYSTAL_SHARDS * CRYSTAL_SHARD_VERTS;
	for (int c = 0; c < terrain_num_cables; ++c)
		if (terrain_cables[c].active)
			total += CableVertBound (&terrain_cables[c]);
	if (draw_nav)
		for (int s = 0; s < terrain_num_nav_strings; ++s)
			if (terrain_nav_strings[s].active)
				total += NavStringVertBound (&terrain_nav_strings[s]);
	if (!total)
		return;
	VkBuffer		   buffer;
	VkDeviceSize	   buffer_offset;
	terrain_gpuvert_t *out = (terrain_gpuvert_t *)R_VertexAllocate (total * sizeof (terrain_gpuvert_t), &buffer, &buffer_offset);
	int				   n = 0;
	const float		   time = (float)cl.time;
	for (int s = 0; s < terrain_num_strings; ++s)
	{
		const terrain_string_t *str = &terrain_strings[s];
		if (!str->active)
			continue;
		vec3_t					prev;
		VectorCopy (str->a, prev);
		if (str->flags)
		{
			vec3_t along = {str->b[0] - str->a[0], str->b[1] - str->a[1], 0.0f};
			VectorNormalize (along);
			for (int i = 0; i < str->num_bulbs; ++i)
			{
				vec3_t knot = {str->bulbs[i][0], str->bulbs[i][1], str->bulbs[i][2] + 1.0f};
				n += PushCord (out + n, prev, knot);
				// a pennant: 8 wide along the cord, 10 long, its tip stirring in a draught
				const float	 sway = 1.6f * sinf (time * 1.7f + (float)i * 0.9f + (float)s);
				const byte	*fc = prayer_flag_colors[str->colors[i] & 3];
				byte		 rgb[3] = {(byte)(fc[0] >> 1), (byte)(fc[1] >> 1), (byte)(fc[2] >> 1)};
				LitColor (knot, rgb, 0.0f, rgb);
				vec3_t		 l = {knot[0] - along[0] * 4.0f, knot[1] - along[1] * 4.0f, knot[2]}, r = {knot[0] + along[0] * 4.0f, knot[1] + along[1] * 4.0f, knot[2]};
				vec3_t		 tip = {knot[0] - along[1] * sway, knot[1] + along[0] * sway, knot[2] - 10.0f};
				PushTri (out + n, l, r, tip, rgb);
				PushTri (out + n + 3, r, l, tip, rgb); // cloth shows from both sides
				n += 6;
				VectorCopy (knot, prev);
			}
			n += PushCord (out + n, prev, str->b);
			continue;
		}
		for (int i = 0; i < str->num_bulbs; ++i)
		{
			vec3_t knot;
			VectorCopy (str->bulbs[i], knot);
			knot[2] += 3.0f;
			n += PushCord (out + n, prev, knot);
			// three chases running along the string, in steps like old fairy lights
			const int	 on = ((int)(time * 3.0f) + i) % 3 != 0;
			const float *c = bulb_colors[str->colors[i]];
			const float	 level = on ? 0.5f : 0.16f; // light is halved: 0.5 is full brightness
			const byte	 rgb[3] = {(byte)(c[0] * level * 255.0f), (byte)(c[1] * level * 255.0f), (byte)(c[2] * level * 255.0f)};
			n += PushBulb (out + n, str->bulbs[i], 3.5f, rgb);
			VectorCopy (knot, prev);
		}
		n += PushCord (out + n, prev, str->b);
	}
	for (int c = 0; c < terrain_num_crystals; ++c)
		if (terrain_crystals[c].active)
			n += PushCrystal (out + n, &terrain_crystals[c]);
	for (int c = 0; c < terrain_num_cables; ++c)
		if (terrain_cables[c].active)
			n += PushCableRun (out + n, &terrain_cables[c]);
	if (draw_nav)
	{
		int hop[TERRAIN_PLAN_ROOMS];
		NavTargetHops (terrain_client ? terrain_client->plan : NULL, rs, hop);
		for (int s = 0; s < terrain_num_nav_strings; ++s)
			if (terrain_nav_strings[s].active)
				n += PushNavString (out + n, &terrain_nav_strings[s], rs, hop, time);
	}
	vulkan_globals.vk_cmd_bind_vertex_buffers (cbx->cb, 0, 1, &buffer, &buffer_offset);
	vulkan_globals.vk_cmd_draw (cbx->cb, n, 1, 0, 0);
}
