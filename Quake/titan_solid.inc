// The duel's mechs as solid bodies for players: convex hulls baked per casting (tools/giant/duel_solids.py),
// moved with the same blend the models are drawn with. Shots and monsters pass; the sockets stay easy to hit.
#define SOLID_SHALLOW 8.f // deeper than this, a player is let through until Solid_Eject has him out

typedef struct
{
	int	   part, numverts, numplanes;
	float *verts, *planes;		 // rest pose; a plane is its normal and the index of a vertex on it
	float *world, *world_planes; // now; a plane is its normal and distance
	vec3_t lo, hi;
} solid_hull_t;

typedef struct
{
	byte		 *file;
	int			  numparts, numposes, numhulls;
	float		 *poses;	  // numposes * numparts * 3x4
	float		 *now, *was; // numparts * 3x4, model to world
	solid_hull_t *hulls;
	qboolean	  live;
	vec3_t		  lo, hi;
} solid_body_t;

static solid_body_t solid_bodies[2]; // the Titan, Santa
static qboolean		solid_off;		 // while a carried player is tested against the arena alone

static void Solid_Free (void)
{
	for (int b = 0; b < 2; ++b)
	{
		solid_body_t *s = &solid_bodies[b];
		for (int i = 0; s->hulls && i < s->numhulls; ++i)
		{
			free (s->hulls[i].world);
			free (s->hulls[i].world_planes);
		}
		free (s->hulls);
		free (s->now);
		free (s->was);
		free (s->file);
		memset (s, 0, sizeof (*s));
	}
}

static void Solid_Load (solid_body_t *s, const char *name, int parts, int poses)
{
	int				  handle;
	const qfilesize_t len = COM_OpenFile (name, &handle, NULL);
	if (handle < 0 || len < 16 || len > 16 << 20)
		Host_Error ("%s is missing. Run tests/play-duel.sh", name);
	s->file = malloc ((size_t)len);
	const int got = Sys_FileRead (handle, s->file, (int)len);
	COM_CloseFile (handle);
	if (got != len || memcmp (s->file, "DHUL", 4) || Giant_ReadInt (s->file + 4) != parts || Giant_ReadInt (s->file + 8) != poses)
		goto bad;
	s->numparts = parts;
	s->numposes = poses;
	const int count = Giant_ReadInt (s->file + 12);
	size_t	  pos = 16 + (size_t)parts * poses * 48;
	if (count < 1 || count > 1024 || pos > (size_t)len)
		goto bad;
	s->poses = (float *)(s->file + 16);
	s->now = calloc (parts, 48);
	s->was = calloc (parts, 48);
	s->hulls = calloc (count, sizeof (*s->hulls));
	s->numhulls = count;
	for (int i = 0; i < count; ++i)
	{
		solid_hull_t *h = &s->hulls[i];
		if (pos + 12 > (size_t)len)
			goto bad;
		h->part = Giant_ReadInt (s->file + pos);
		h->numverts = Giant_ReadInt (s->file + pos + 4);
		h->numplanes = Giant_ReadInt (s->file + pos + 8);
		pos += 12;
		if (h->part < 0 || h->part >= parts || h->numverts < 4 || h->numverts > 256 || h->numplanes < 4 || h->numplanes > 512 ||
			pos + h->numverts * 12 + h->numplanes * 16 > (size_t)len)
			goto bad;
		h->verts = (float *)(s->file + pos);
		pos += h->numverts * 12;
		h->planes = (float *)(s->file + pos);
		pos += h->numplanes * 16;
		for (int p = 0; p < h->numplanes; ++p)
		{
			const int v = Giant_ReadInt ((const byte *)(h->planes + p * 4 + 3));
			if (v < 0 || v >= h->numverts)
				goto bad;
		}
		h->world = malloc (h->numverts * 12);
		h->world_planes = malloc (h->numplanes * 16);
	}
	return;
bad:
	Host_Error ("%s does not match its model. Run tests/play-duel.sh", name);
}

static void Solid_Apply (const float *m, const float *p, float *out)
{
	for (int i = 0; i < 3; ++i)
		out[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2] + m[i * 4 + 3];
}

// Moves a body to its edict's pose now. was keeps the transforms of the frame before.
static void Solid_Pose (solid_body_t *s, const edict_t *e, int from, int to, float blend, qboolean live)
{
	float *swap = s->was;
	const qboolean first = !s->live;
	s->was = s->now;
	s->now = swap;
	s->live = live;
	if (!live)
		return;
	from = CLAMP (0, from, s->numposes - 1);
	to = CLAMP (0, to, s->numposes - 1);
	const float yaw = e->v.angles[1] * (float)(M_PI / 180), c = cosf (yaw), d = sinf (yaw);
	for (int p = 0; p < s->numparts; ++p)
	{
		const float *a = s->poses + (from * s->numparts + p) * 12, *b = s->poses + (to * s->numparts + p) * 12;
		float		*m = s->now + p * 12, l[12];
		for (int i = 0; i < 12; ++i)
			l[i] = a[i] + (b[i] - a[i]) * blend;
		for (int k = 0; k < 4; ++k)
		{
			m[k] = l[k] * c - l[4 + k] * d;
			m[4 + k] = l[k] * d + l[4 + k] * c;
			m[8 + k] = l[8 + k];
		}
		for (int k = 0; k < 3; ++k)
			m[k * 4 + 3] += e->v.origin[k];
	}
	if (first)
		memcpy (s->was, s->now, s->numparts * 48);
	for (int k = 0; k < 3; ++k)
	{
		s->lo[k] = FLT_MAX;
		s->hi[k] = -FLT_MAX;
	}
	for (int i = 0; i < s->numhulls; ++i)
	{
		solid_hull_t *h = &s->hulls[i];
		const float	 *m = s->now + h->part * 12;
		for (int k = 0; k < 3; ++k)
		{
			h->lo[k] = FLT_MAX;
			h->hi[k] = -FLT_MAX;
		}
		for (int v = 0; v < h->numverts; ++v)
		{
			float *w = h->world + v * 3;
			Solid_Apply (m, h->verts + v * 3, w);
			for (int k = 0; k < 3; ++k)
			{
				h->lo[k] = q_min (h->lo[k], w[k]);
				h->hi[k] = q_max (h->hi[k], w[k]);
			}
		}
		for (int k = 0; k < 3; ++k)
		{
			s->lo[k] = q_min (s->lo[k], h->lo[k]);
			s->hi[k] = q_max (s->hi[k], h->hi[k]);
		}
		// Normals go by the cofactors: a blend between two turned poses is not quite a rotation.
		const vec3_t r0 = {m[0], m[1], m[2]}, r1 = {m[4], m[5], m[6]}, r2 = {m[8], m[9], m[10]};
		vec3_t		 c0, c1, c2;
		CrossProduct (r1, r2, c0);
		CrossProduct (r2, r0, c1);
		CrossProduct (r0, r1, c2);
		for (int p = 0; p < h->numplanes; ++p)
		{
			const float *n = h->planes + p * 4;
			float		*w = h->world_planes + p * 4;
			w[0] = DotProduct (c0, n);
			w[1] = DotProduct (c1, n);
			w[2] = DotProduct (c2, n);
			VectorNormalize (w);
			w[3] = DotProduct (w, (h->world + Giant_ReadInt ((const byte *)(n + 3)) * 3));
		}
	}
}

// Plane i of a hull grown by a box, the six sides of its bounds after its own.
static float Solid_Plane (const solid_hull_t *h, int i, const float *mins, const float *maxs, float n[3])
{
	float dist;
	if (i < h->numplanes)
	{
		VectorCopy (h->world_planes + i * 4, n);
		dist = h->world_planes[i * 4 + 3];
	}
	else
	{
		const int axis = (i - h->numplanes) / 2;
		VectorCopy (vec3_origin, n);
		n[axis] = (i - h->numplanes) & 1 ? -1 : 1;
		dist = n[axis] > 0 ? h->hi[axis] : -h->lo[axis];
	}
	for (int k = 0; k < 3; ++k)
		dist -= n[k] * (n[k] > 0 ? mins[k] : maxs[k]);
	return dist;
}

static qboolean Solid_Apart (const float *lo, const float *hi, const float *lo2, const float *hi2)
{
	for (int k = 0; k < 3; ++k)
		if (lo[k] > hi2[k] || hi[k] < lo2[k])
			return true;
	return false;
}

static solid_hull_t *Solid_Trace (const float *start, const float *mins, const float *maxs, const float *end, terrain_hit_t *hit, int *body)
{
	solid_hull_t *found = NULL;
	vec3_t		  lo, hi, dir;
	hit->fraction = 1;
	hit->startsolid = 0;
	VectorSubtract (end, start, dir);
	for (int k = 0; k < 3; ++k)
	{
		lo[k] = q_min (start[k], end[k]) + mins[k] - 1;
		hi[k] = q_max (start[k], end[k]) + maxs[k] + 1;
	}
	for (int b = 0; b < 2; ++b)
	{
		solid_body_t *s = &solid_bodies[b];
		if (!s->live || Solid_Apart (lo, hi, s->lo, s->hi))
			continue;
		for (int i = 0; i < s->numhulls; ++i)
		{
			solid_hull_t *h = &s->hulls[i];
			if (Solid_Apart (lo, hi, h->lo, h->hi))
				continue;
			float	 enter = -1, leave = 1, nearest = -FLT_MAX;
			vec3_t	 n, normal = {0, 0, 1}, shallow = {0, 0, 1};
			qboolean outside = false, miss = false;
			for (int p = 0; p < h->numplanes + 6 && !miss; ++p)
			{
				const float dist = Solid_Plane (h, p, mins, maxs, n);
				const float d1 = DotProduct (start, n) - dist, d2 = DotProduct (end, n) - dist;
				if (d1 > nearest)
				{
					nearest = d1;
					VectorCopy (n, shallow);
				}
				if (d1 > 0)
					outside = true;
				if (d1 > 0 && d2 >= d1)
					miss = true;
				else if (d1 > d2)
				{
					const float f = (d1 - DIST_EPSILON) / (d1 - d2);
					if (d1 > 0 && f > enter)
					{
						enter = f;
						VectorCopy (n, normal);
					}
				}
				else if (d2 > d1)
					leave = q_min (leave, d1 / (d1 - d2));
				if (d1 > 0 && d2 > 0)
					miss = true;
			}
			if (miss)
				continue;
			if (!outside)
			{
				// Already in: a surface that has just moved onto the player still holds him, the way out is free.
				if (nearest < -SOLID_SHALLOW || DotProduct (dir, shallow) > -.001f * VectorLength (dir))
					continue;
				enter = 0;
				VectorCopy (shallow, normal);
			}
			else if (enter > leave)
				continue;
			enter = q_max (0.f, enter);
			if (enter >= hit->fraction)
				continue;
			hit->fraction = enter;
			VectorCopy (normal, hit->normal);
			found = h;
			if (body)
				*body = b;
		}
	}
	// Rounded shoulders and helmets are there to stand on.
	if (found && hit->normal[2] > .5f && hit->normal[2] < .72f)
	{
		const float flat = sqrtf ((1 - .72f * .72f) / (1 - hit->normal[2] * hit->normal[2]));
		hit->normal[0] *= flat;
		hit->normal[1] *= flat;
		hit->normal[2] = .72f;
	}
	return found;
}

int SV_Giant_TraceBox (const float start[3], const float mins[3], const float maxs[3], const float end[3], terrain_hit_t *hit)
{
	return !solid_off && SV_Giant_Duel () && Solid_Trace (start, mins, maxs, end, hit, NULL) != NULL;
}

// How deep a box is in the bodies, and the shortest way out of the hull it is deepest in.
static float Solid_Depth (const vec3_t at, const float *mins, const float *maxs, vec3_t out)
{
	vec3_t lo, hi, n;
	float  deepest = 0;
	VectorAdd (at, mins, lo);
	VectorAdd (at, maxs, hi);
	for (int b = 0; b < 2; ++b)
	{
		const solid_body_t *s = &solid_bodies[b];
		if (!s->live || Solid_Apart (lo, hi, s->lo, s->hi))
			continue;
		for (int i = 0; i < s->numhulls; ++i)
		{
			const solid_hull_t *h = &s->hulls[i];
			if (Solid_Apart (lo, hi, h->lo, h->hi))
				continue;
			float  depth = FLT_MAX, cost = FLT_MAX;
			vec3_t way = {0, 0, 1};
			for (int p = 0; p < h->numplanes + 6; ++p)
			{
				const float d = Solid_Plane (h, p, mins, maxs, n) - DotProduct (at, n);
				if (d <= 0)
				{
					depth = 0;
					break;
				}
				// Up onto the body beats out into the air.
				const float c = d * (1 - .5f * n[2]);
				if (c < cost)
				{
					cost = c;
					depth = d;
					VectorCopy (n, way);
				}
			}
			if (depth > deepest)
			{
				deepest = depth;
				VectorCopy (way, out);
			}
		}
	}
	return deepest;
}

int SV_Giant_Overlaps (const float at[3], const float mins[3], const float maxs[3])
{
	vec3_t way;
	return SV_Giant_Duel () && Solid_Depth (at, mins, maxs, way) > 1;
}

// Client prediction knows nothing of the bodies: the server has the last word beside them.
int SV_Giant_Near (const float at[3])
{
	vec3_t lo, hi;
	if (!SV_Giant_Duel ())
		return 0;
	for (int k = 0; k < 3; ++k)
	{
		lo[k] = at[k] - 150;
		hi[k] = at[k] + 150;
	}
	for (int b = 0; b < 2; ++b)
		if (solid_bodies[b].live && !Solid_Apart (lo, hi, solid_bodies[b].lo, solid_bodies[b].hi))
			for (int i = 0; i < solid_bodies[b].numhulls; ++i)
				if (!Solid_Apart (lo, hi, solid_bodies[b].hulls[i].lo, solid_bodies[b].hulls[i].hi))
					return 1;
	return 0;
}

// As far towards a point as the arena lets the player go.
static void Solid_Shift (edict_t *p, vec3_t to)
{
	solid_off = true;
	const trace_t tr = SV_Move (p->v.origin, p->v.mins, p->v.maxs, to, MOVE_NOMONSTERS, p);
	solid_off = false;
	if (tr.startsolid || tr.allsolid)
		return;
	VectorCopy (tr.endpos, p->v.origin);
	SV_LinkEdict (p, false);
}

typedef struct
{
	int	   body, part; // -1: not standing on a mech
	vec3_t local;
} solid_rider_t;

// Before the mechs move: who stands on which casting, and where on it.
static void Solid_Mount (solid_rider_t *riders)
{
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t		 *p = Titan_Player (i);
		terrain_hit_t hit;
		int			  b = 0;
		riders[i].body = -1;
		if (!p || p->v.movetype != MOVETYPE_WALK || p->v.velocity[2] > 120)
			continue;
		vec3_t below;
		VectorCopy (p->v.origin, below);
		below[2] -= 6;
		const solid_hull_t *h = Solid_Trace (p->v.origin, p->v.mins, p->v.maxs, below, &hit, &b);
		if (!h || hit.normal[2] < .7f)
			continue;
		const float *m = solid_bodies[b].now + h->part * 12;
		const vec3_t r0 = {m[0], m[1], m[2]}, r1 = {m[4], m[5], m[6]}, r2 = {m[8], m[9], m[10]};
		const vec3_t d = {p->v.origin[0] - m[3], p->v.origin[1] - m[7], p->v.origin[2] - m[11]};
		vec3_t		 c0, c1, c2;
		CrossProduct (r1, r2, c0);
		CrossProduct (r2, r0, c1);
		CrossProduct (r0, r1, c2);
		const float det = DotProduct (r0, c0);
		if (fabsf (det) < .1f)
			continue;
		for (int k = 0; k < 3; ++k)
			riders[i].local[k] = (c0[k] * d[0] + c1[k] * d[1] + c2[k] * d[2]) / det;
		riders[i].body = b;
		riders[i].part = h->part;
	}
}

// After they moved: carry the riders along, then push out anyone a body moved into.
static void Solid_Carry (const solid_rider_t *riders)
{
	const float dt = q_max (.001f, (float)host_frametime);
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t *p = Titan_Player (i);
		vec3_t	 to, way;
		if (!p || p->v.movetype != MOVETYPE_WALK)
			continue;
		if (riders[i].body >= 0 && solid_bodies[riders[i].body].live)
		{
			Solid_Apply (solid_bodies[riders[i].body].now + riders[i].part * 12, riders[i].local, to);
			VectorSubtract (to, p->v.origin, way);
			if (VectorLength (way) > .01f && VectorLength (way) < 200)
				Solid_Shift (p, to);
		}
		for (int k = 0; k < 6; ++k)
		{
			const float depth = Solid_Depth (p->v.origin, p->v.mins, p->v.maxs, way);
			if (depth <= .05f)
				break;
			// A few steps for someone deep inside, so that it reads as a shove and not a teleport.
			const float step = q_min (depth + .06f, 40);
			VectorMA (p->v.origin, step, way, to);
			Solid_Shift (p, to);
			const float speed = DotProduct (p->v.velocity, way), shove = way[2] > .5f ? 0 : q_min (step / dt, 450.f);
			if (speed < shove && depth > .5f)
				VectorMA (p->v.velocity, shove - speed, way, p->v.velocity);
		}
	}
}
