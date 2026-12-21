/*
 * Lab macro caverns: connectivity, determinism, sightlines and connector counts.
 *
 * Includes the generator so it can read the room graph. Build (the shim stands in for the engine types terrain.h
 * names but this program never touches):
 *   cc -O2 -std=gnu11 -include tests/rooms/offline_shim.h -IQuake tests/terrain_karst_macro_fixture.c Quake/terrain.c Quake/terrain_ice.c -lm
 * Run: terrain_karst_macro_fixture [--preset f1|f2|f3|f4|sv] [--tall] <macro 0..6> <seed...>
 * Every room's core and every doorway landing must be standable and reachable from the entrance anchor. Each run also
 * reports the vertical floor span (highest minus lowest reached standing cell), the sub-biome mix and the basalt
 * count, and digs next to solid basalt: the basalt must survive, its diggable neighbour must open, and the dig must
 * detach nothing. Debug switches: DEBUG_NODES, DEBUG_MAP=z, DEBUG_LINE=a,b, DEBUG_COL=node, DEBUG_PRIMS=node[,portal,dz].
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <time.h>
#include "../Quake/terrain_glacier.c"
#include <inttypes.h>
#include <time.h>

static double Now (void)
{
	struct timespec ts;
	clock_gettime (CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static unsigned PresetFeatures (const char *preset, int macro, bool tall, int32_t size[3])
{
	int tube = 7, hall = 8, entry = 6, extra = 2, arrival = 1, bends = 1;
	if (!strcmp (preset, "f1"))
		tube = 3, hall = 3, entry = 3, extra = 0, arrival = 0, bends = 0;
	else if (!strcmp (preset, "f3"))
		arrival = 2;
	else if (!strcmp (preset, "sv")) // what the dedicated server asks for (sv_terrain.c, terrain_macro 1): default scales, cistern arrival, bends
		tube = hall = entry = extra = 0;
	else if (!strcmp (preset, "f4"))
		tube = 12, hall = 15, entry = 12, extra = 4, arrival = 0, bends = 0;
	const int growth = (hall > 3 ? hall - 3 : 0) + extra * 2 + (entry > 3 ? entry - 3 : 0) / 3;
	size[0] = size[1] = 10 + (growth + 1) / 2 > KARST_LAB_CHUNKS ? KARST_LAB_CHUNKS : 10 + (growth + 1) / 2;
	size[2] = (hall > 7 || entry > 6 || arrival || macro) ? 6 : 5;
	if (tall && macro) // lab_vertical 1: the 1:1 cube (sv_terrain.c)
		size[0] = size[1] = !strcmp (preset, "sv") ? 11 : size[0] > 11 ? 11 : size[0], size[2] = 11; // the drgtall shell is 11 x 11 x 11
	return KARST_FULL_ALL | KARST_GLACIER_ATRIUM | ((unsigned)tube << KARST_LAB_TUBE) | ((unsigned)hall << KARST_LAB_HALL) | ((unsigned)entry << KARST_LAB_ENTRY) |
		   ((unsigned)extra << KARST_LAB_EXTRA) | ((unsigned)arrival << KARST_LAB_ARRIVAL) | ((unsigned)bends << KARST_LAB_BENDS) | ((unsigned)macro << KARST_LAB_MACRO);
}

typedef struct
{
	int	   connected, attempts, rank, points, reached, mpoints, mreached, blocked, tested, helix, drop, throat, merged, weave, nook, temple;
	int	   rooms[MK_COUNT];
	int	   sub[SB_COUNT];
	long   basalt;				// solid basalt samples in the finished field
	double zspan;				// highest minus lowest reached standing cell among room cores and doorway landings
	double xyspan;				// wider horizontal extent of the room footprints
	int	   sockets;				// kit mount points emitted
	int	   dig_found, dig_ok;	// basalt dig-immunity check: a case was found / every assertion held
	double ms;
	uint64_t hash;
} result_t;

static void ToStand (const terrain_t *t, const gcave_t *c, const double *p, double lift, int out[3])
{
	const int off[3] = {(int)GRound (p[0]), (int)GRound (p[1]), (int)GRound (p[2]) + (int)lift};
	Terrain_KarstSlicesPoint (t, off, out);
}

static int Run (unsigned seed, unsigned features, const int32_t size[3], result_t *out, bool verbose)
{
	memset (out, 0, sizeof (*out));
	const int32_t origin[3] = {-size[0] * 256, -size[1] * 256, -size[2] * 256};
	terrain_t	 *t = Terrain_Create (origin, size, seed);
	t->plan = (terrain_plan_t *)calloc (1, sizeof (terrain_plan_t));
	const double t0 = Now ();
	gcave_t		*c = CaveLayout (t, terrain_relief_defaults, features);
	const int only = getenv ("ATTEMPT") ? atoi (getenv ("ATTEMPT")) : -1;
	// as Terrain_GenerateKarstGlacier: three retries, then (tall caves) the next best layout arrangement, up to three more
	for (int rank = 0; rank < (only >= 0 ? 1 : 4) && !out->connected; ++rank)
	{
		if (rank)
		{
			CaveFree (c);
			c = CaveLayoutRank (t, terrain_relief_defaults, features, rank);
		}
		for (uint32_t attempt = only >= 0 ? (uint32_t)only : 0; attempt < (only >= 0 ? (uint32_t)only + 1 : 3); ++attempt)
		{
			if (attempt || rank)
				ResetTerrain (t);
			c->P.attempt = attempt;
			BuildAttempt (t, c);
			out->attempts = (int)attempt + 1;
			out->rank = rank;
			if ((out->connected = AnchorsConnected (t, c)))
				break;
		}
		if (!c->P.tall_vertical)
			break;
	}
	out->ms = Now () - t0;
	if (getenv ("DEBUG_NODES"))
		for (int i = 0; i < c->m.nnodes; ++i)
		{
			const gnode_t *n = &c->m.nodes[i];
			fprintf (stderr, "  node %2d role %d macro %d sub %d tier %d z0 %7.1f H %5.0f balc %5.0f at (%6.0f,%6.0f) R %5.0f; region half z %.0f\n", i, n->role, n->macro_kind, n->subbiome, n->tier, n->z0, n->H,
					 n->balc, n->x, n->y, n->R, c->P.half[2]);
		}
	out->hash = Terrain_Hash (t);
	// every room core and doorway landing must be standable and reachable from the entrance
	terrain_nav_t nav;
	Terrain_NavInit (&nav, t);
	Terrain_NavRefreshAll (&nav, t);
	uint16_t *dist = (uint16_t *)malloc ((size_t)nav.count * sizeof (*dist));
	int		  stands[GMAX_NODES * (GMAX_PORTALS + 1)];
	const char *what[GMAX_NODES * (GMAX_PORTALS + 1)];
	int		  who[GMAX_NODES * (GMAX_PORTALS + 1)], pid[GMAX_NODES * (GMAX_PORTALS + 1)];
	int		  np = 0;
	for (int i = 0; i < c->m.nnodes; ++i)
	{
		const gnode_t *n = &c->m.nodes[i];
		double		   pts[GMAX_PORTALS + 1][3];
		int			   k = 0;
		memcpy (pts[k++], c->rooms[i].anchor, sizeof (pts[0]));
		for (int j = 0; j < n->nportals; ++j)
		{
			const gportal_t *p = &n->portals[j];
			double			 s[3];
			PortalStand (n, p, s);
			memcpy (pts[k++], s, sizeof (s));
		}
		for (int j = 0; j < k; ++j)
		{
			int local[3];
			ToStand (t, c, pts[j], 8, local);
			const float feet[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2] + 8)};
			stands[np] = Terrain_NavFindStand (&nav, 0, feet, 1, 1);
			what[np] = j ? "portal" : "core";
			who[np] = i;
			pid[np] = j - 1;
			if (n->macro_kind && c->P.macro_mode)
				out->rooms[n->macro_kind] += !j && n->role == R_GALLERY;
			if (!j && n->macro_kind && c->P.macro_mode && n->role == R_GALLERY)
				out->sub[n->subbiome]++;
			np++;
		}
	}
	int entry = -1;
	for (int i = 0, k = 0; i < c->m.nnodes; ++i)
	{
		if (c->m.nodes[i].role == R_ENTRANCE && entry < 0)
			entry = k;
		k += 1 + c->m.nodes[i].nportals;
	}
	if (getenv ("DEBUG_FROM")) // flood from another room's core, to check a connector is walkable both ways
		for (int i = 0, k = 0; i < c->m.nnodes; k += 1 + c->m.nodes[i].nportals, ++i)
			if (i == atoi (getenv ("DEBUG_FROM")))
				entry = k;
	out->points = np;
	float zmin_seen = 1e9f, zmax_seen = -1e9f;
	if (entry >= 0 && stands[entry] >= 0)
	{
		Terrain_NavFlood (&nav, 0, &stands[entry], 1, dist);
		for (int i = 0; i < np; ++i)
		{
			const bool ok = stands[i] >= 0 && dist[stands[i]] != TERRAIN_NAV_FAR;
			const bool macro = c->m.nodes[who[i]].macro_kind != 0;
			out->reached += ok;
			if (ok)
			{
				float cc[3];
				Terrain_NavCellCenter (&nav, stands[i], cc);
				if (zmin_seen > zmax_seen)
					zmin_seen = zmax_seen = cc[2];
				zmin_seen = cc[2] < zmin_seen ? cc[2] : zmin_seen, zmax_seen = cc[2] > zmax_seen ? cc[2] : zmax_seen;
			}
			out->mpoints += macro, out->mreached += macro && ok;
			if (!ok && verbose)
			{
				const gnode_t *n = &c->m.nodes[who[i]];
				double		   u = 0, v = 0;
				int			   lvl = 0, arr = 0;
				if (pid[i] >= 0)
				{
					ToLocal (n, n->portals[pid[i]].inner[0], n->portals[pid[i]].inner[1], &u, &v);
					lvl = (int)n->portals[pid[i]].lvl, arr = n->portals[pid[i]].arrival;
					fprintf (stderr, "  [portal edge %d kind %d to node %d (macro %d, role %d) pos z %.0f room z0 %.0f]\n", n->portals[pid[i]].edge, n->portals[pid[i]].kind,
							 n->portals[pid[i]].other, c->m.nodes[n->portals[pid[i]].other].macro_kind, c->m.nodes[n->portals[pid[i]].other].role, n->portals[pid[i]].pos[2], n->z0);
				}
				if (getenv ("DEBUG_COLUMN") && pid[i] >= 0)
				{
					int local[3];
					double s[3];
					PortalStand (n, &n->portals[pid[i]], s);
					ToStand (t, c, s, 0, local);
					for (int dz = getenv ("DEBUG_DZ0") ? atoi (getenv ("DEBUG_DZ0")) : -48; dz <= (getenv ("DEBUG_DZ1") ? atoi (getenv ("DEBUG_DZ1")) : 120); dz += (getenv ("DEBUG_DZS") ? atoi (getenv ("DEBUG_DZS")) : 8))
					{
						const float p[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2] + dz)};
						fprintf (stderr, "    dz %4d sample %7.1f\n", dz, Terrain_SampleWorld (t, p));
					}
				}
				if (pid[i] >= 0)
				{
					double s[3];
					PortalStand (n, &n->portals[pid[i]], s);
					fprintf (stderr, "  stand at %.0f,%.0f,%.0f\n", s[0], s[1], s[2]);
				}
				fprintf (stderr, "  seed %u: node %d (%s, macro %d) %s %d unreachable (stand %d) u/rx %.2f v/ry %.2f lvl %d arrival %d\n", seed, who[i],
						 n->role == R_GALLERY ? "gallery" : "other", n->macro_kind, what[i], pid[i], stands[i], u / (n->R * n->ax), v / (n->R * n->ay), lvl, arr);
			}
		}
	}
	if (getenv ("DEBUG_EDGES") && entry >= 0 && stands[entry] >= 0)
	{
		// per edge: is each side's doorway landing reached from the entrance? (a side reached but not the other = a broken connector)
		for (int ei = 0; ei < c->m.nedges; ++ei)
		{
			int side[2] = {-2, -2};
			for (int i = 0, k = 0; i < c->m.nnodes; ++i)
			{
				const gnode_t *n = &c->m.nodes[i];
				for (int j = 0; j < n->nportals; ++j)
					if (n->portals[j].edge == ei)
					{
						const int idx = k + 1 + j;
						side[i == c->m.edges[ei].a ? 0 : 1] = stands[idx] >= 0 && dist[stands[idx]] != TERRAIN_NAV_FAR ? 1 : stands[idx] >= 0 ? 0 : -1;
					}
				k += 1 + n->nportals;
			}
			fprintf (stderr, "  edge %2d %d->%d kind %d: from-side %d to-side %d (1 reached, 0 cut off, -1 no stand)\n", ei, c->m.edges[ei].a, c->m.edges[ei].b, c->m.edges[ei].kind, side[0], side[1]);
		}
	}
	if (getenv ("DEBUG_MAP") && entry >= 0 && stands[entry] >= 0)
	{
		// DEBUG_MAP=z: whole-region plan at that height; '.' open, '#' solid, digits mark room centres
		const double zz = atof (getenv ("DEBUG_MAP"));
		for (double y = c->P.half[1] - 40; y > -c->P.half[1]; y -= 80)
		{
			for (double x = -c->P.half[0] + 40; x < c->P.half[0]; x += 40)
			{
				int local[3];
				const double pt[3] = {x, y, zz};
				ToStand (t, c, pt, 0, local);
				const float q[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2])};
				char ch = Terrain_SampleWorld (t, q) > 0 ? '.' : '#';
				if (ch == '.')
				{
					const float feet[3] = {q[0], q[1], q[2] + 8};
					const int st = Terrain_NavFindStand (&nav, 0, feet, 1, 3);
					if (st >= 0 && dist[st] != TERRAIN_NAV_FAR)
						ch = 'R';
				}
				for (int i = 0; i < c->m.nnodes; ++i)
					if (Hyp2 (x - c->m.nodes[i].x, y - c->m.nodes[i].y) < 60)
						ch = (char)('0' + i);
				putchar (ch);
			}
			putchar ('\n');
		}
	}
	if (getenv ("DEBUG_LINE") && entry >= 0 && stands[entry] >= 0)
	{
		// DEBUG_LINE=nodeA,nodeB: stand reachability along the straight line between two rooms' centres
		int na = 0, nb = 0;
		sscanf (getenv ("DEBUG_LINE"), "%d,%d", &na, &nb);
		const gnode_t *A = &c->m.nodes[na], *B = &c->m.nodes[nb];
		for (int i = 0; i <= 80; ++i)
		{
			double pt[3];
			for (int a = 0; a < 3; ++a)
				pt[a] = (a == 0 ? A->x : a == 1 ? A->y : A->z0) + ((a == 0 ? B->x - A->x : a == 1 ? B->y - A->y : B->z0 - A->z0)) * i / 80.0;
			int local[3];
			ToStand (t, c, pt, 8, local);
			const float feet[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2] + 8)};
			const int st = Terrain_NavFindStand (&nav, 0, feet, 1, 1);
			putchar (st < 0 ? '?' : dist[st] == TERRAIN_NAV_FAR ? 'x' : '.');
		}
		putchar ('\n');
	}
	if (getenv ("DEBUG_SPINES") && entry >= 0 && stands[entry] >= 0)
	{
		const int node = atoi (getenv ("DEBUG_SPINES"));
		const groom_t *b = &c->rooms[node];
		for (int k = 0; k < b->spines.n; ++k)
		{
			printf ("spine %2d (%5.0f %5.0f %5.0f)->(%5.0f %5.0f %5.0f): ", k, b->spines.s[k][0], b->spines.s[k][1], b->spines.s[k][2], b->spines.s[k][3],
					b->spines.s[k][4], b->spines.s[k][5]);
			for (int i = 0; i <= 12; ++i)
			{
				double pt[3];
				for (int a = 0; a < 3; ++a)
					pt[a] = b->spines.s[k][a] + (b->spines.s[k][a + 3] - b->spines.s[k][a]) * i / 12.0;
				int local[3];
				ToStand (t, c, pt, 8, local);
				const float feet[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2] + 8)};
				const int st = Terrain_NavFindStand (&nav, 0, feet, 1, 1);
				putchar (st < 0 ? '?' : dist[st] == TERRAIN_NAV_FAR ? 'x' : '.');
				if (getenv ("DEBUG_NAV") && st >= 0)
				{
					float cc[3];
					Terrain_NavCellCenter (&nav, st, cc);
					printf ("[z%.0f f%02x d%d]", cc[2], nav.flags[st], dist[st]);
				}
			}
			putchar ('\n');
		}
	}
#ifdef DEBUG_TUNNEL
	if (getenv ("DEBUG_PROFILE") && entry >= 0)
	{
		// vertical section along a leg: rows z (top down), columns distance along, at lateral offset DEBUG_LAT
		const int ei = atoi (getenv ("DEBUG_EDGE")), leg = atoi (getenv ("DEBUG_PROFILE"));
		const double lat = getenv ("DEBUG_LAT") ? atof (getenv ("DEBUG_LAT")) : 0;
		const double *a = g_dbg_path[ei][leg], *b = g_dbg_path[ei][leg + 1], L = Hyp2 (b[0] - a[0], b[1] - a[1]), ux = (b[0] - a[0]) / L, uy = (b[1] - a[1]) / L;
		for (double z = 80; z >= -80; z -= 8)
		{
			printf ("z %+4.0f ", z);
			for (double d = -100; d <= L + 100; d += 6)
			{
				const double zf = a[2] + (b[2] - a[2]) * Clampd (d / L, 0, 1);
				const double pt[3] = {a[0] + ux * d - uy * lat, a[1] + uy * d + ux * lat, zf + z};
				int local[3];
				ToStand (t, c, pt, 0, local);
				const float q[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2])};
				putchar (Terrain_SampleWorld (t, q) > 0 ? '.' : '#');
			}
			putchar ('\n');
		}
	}
	if (getenv ("DEBUG_EDGE") && entry >= 0 && stands[entry] >= 0)
	{
		const int ei = atoi (getenv ("DEBUG_EDGE"));
		for (int i = 0; i + 1 < g_dbg_n[ei]; ++i)
		{
			const double *a = g_dbg_path[ei][i], *b = g_dbg_path[ei][i + 1];
			printf ("leg %2d (%5.0f %5.0f %5.0f)->(%5.0f %5.0f %5.0f): ", i, a[0], a[1], a[2], b[0], b[1], b[2]);
			for (int k = 0; k <= 12; ++k)
			{
				double pt[3];
				for (int q = 0; q < 3; ++q)
					pt[q] = a[q] + (b[q] - a[q]) * k / 12.0;
				int local[3];
				ToStand (t, c, pt, 8, local);
				const float feet[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2] + 8)};
				const int st = Terrain_NavFindStand (&nav, 0, feet, 1, 1);
				putchar (st < 0 ? '?' : dist[st] == TERRAIN_NAV_FAR ? 'x' : '.');
				if (getenv ("DEBUG_NAV") && st >= 0)
				{
					float cc[3];
					Terrain_NavCellCenter (&nav, st, cc);
					printf ("[%.0f,%.0f,%.0f f%02x d%d]", cc[0], cc[1], cc[2], nav.flags[st], dist[st]);
				}
				
			}
			putchar ('\n');
		}
	}
#endif
	if (getenv ("DEBUG_COL"))
	{
		const int node = atoi (getenv ("DEBUG_COL"));
		const gnode_t *n = &c->m.nodes[node];
		for (int dzz = -120; dzz <= 40; dzz += 160)
			for (int dir = 0; dir < 8; ++dir)
			{
				double dd = 0;
				for (; dd < 3000; dd += 32)
				{
					int local[3];
					const double pt[3] = {n->x + GCos (dir * G_TAU / 8) * dd, n->y + GSin (dir * G_TAU / 8) * dd, n->z0 + dzz};
					ToStand (t, c, pt, 0, local);
					const float q[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2])};
					if (Terrain_SampleWorld (t, q) < 0)
						break;
				}
				fprintf (stderr, "  node %d dz %d dir %d open for %.0f\n", node, dzz, dir, dd);
			}
		for (int dz = -300; dz <= 400; dz += 20)
		{
			int local[3];
			const double pt[3] = {n->x, n->y, n->z0 + dz};
			ToStand (t, c, pt, 0, local);
			const float q[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2])};
			fprintf (stderr, "  col node %d dz %4d sample %7.1f\n", node, dz, Terrain_SampleWorld (t, q));
		}
	}
	if (getenv ("DEBUG_PRIMS"))
	{
		int node = 0, pk = -1, pdz = 40;
		sscanf (getenv ("DEBUG_PRIMS"), "%d,%d,%d", &node, &pk, &pdz);
		const gnode_t *n = &c->m.nodes[node];
		gnoise_t gg = {Hash32 (c->P.seed, 77)};
		double pt[3] = {n->x, n->y, n->z0 + pdz};
		if (pk >= 0)
		{
			double s[3];
			PortalStand (n, &n->portals[pk], s);
			pt[0] = s[0], pt[1] = s[1], pt[2] = s[2] + pdz;
		}
		for (int i = 0; i < c->room_prims.n; ++i)
		{
			const gprim_t *q = &c->room_prims.v[i];
			const double d = PrimSd (&gg, pt, q);
			if (d < 0)
				fprintf (stderr, "  prim %d type %d stage %d mat %d d %.0f floor %d %.0f\n", i, q->type, q->stage, q->mat, d, q->has_floor, q->floor);
		}
	}
	if (getenv ("DEBUG_SLICE"))
	{
		const int node = atoi (getenv ("DEBUG_SLICE"));
		const gnode_t *n = &c->m.nodes[node];
		const double zs = n->z0 + atof (getenv ("DEBUG_SLICE_DZ") ? getenv ("DEBUG_SLICE_DZ") : "24");
		const int	 pk = getenv ("DEBUG_PORTAL") ? atoi (getenv ("DEBUG_PORTAL")) : -1;
		const double ext = pk >= 0 ? 360 : Maxd (n->R * n->ax, n->R * n->ay) * 1.1, step = pk >= 0 ? 16 : ext / 40;
		const double cx = pk >= 0 ? n->portals[pk].inner[0] : n->x, cy = pk >= 0 ? n->portals[pk].inner[1] : n->y;
		for (double v = ext; v >= -ext; v -= step)
		{
			for (double u = -ext; u <= ext; u += step * 0.5)
			{
				double w[2] = {cx + u, cy + v};
				if (pk < 0)
					ToWorld (n, u, v, w);
				int local[3];
				const double pt[3] = {w[0], w[1], zs};
				ToStand (t, c, pt, 0, local);
				const float p[3] = {(float)(t->origin[0] + local[0]), (float)(t->origin[1] + local[1]), (float)(t->origin[2] + local[2])};
				char ch = Terrain_SampleWorld (t, p) > 0 ? '.' : '#';
				for (int k = 0; k < n->nportals; ++k)
					if (Hyp2 (w[0] - n->portals[k].inner[0], w[1] - n->portals[k].inner[1]) < step)
						ch = (char)('0' + k);
				if (Hyp2 (w[0] - n->x, w[1] - n->y) < step)
					ch = '@';
				putchar (ch);
			}
			putchar ('\n');
		}
	}
	free (dist);
	Terrain_NavFree (&nav);
	// direct portal-to-portal shots at eye height, as the lab counts them
	const float zero[3] = {0};
	for (int i = 0; i < t->plan->num_chords; ++i)
	{
		const float *a = t->plan->chords[i][0], *b = t->plan->chords[i][1];
		if (Terrain_SampleWorld (t, a) <= 0 || Terrain_SampleWorld (t, b) <= 0)
			continue;
		terrain_hit_t hit;
		out->tested++;
		out->blocked += Terrain_TraceBox (t, a, zero, zero, b, &hit);
	}
	out->zspan = zmax_seen >= zmin_seen ? zmax_seen - zmin_seen : 0;
	{
		double lo[2] = {1e18, 1e18}, hi[2] = {-1e18, -1e18};
		for (int i = 0; i < c->m.nnodes; ++i)
		{
			const gnode_t *n = &c->m.nodes[i];
			lo[0] = Mind (lo[0], n->x - n->reff), hi[0] = Maxd (hi[0], n->x + n->reff);
			lo[1] = Mind (lo[1], n->y - n->reff), hi[1] = Maxd (hi[1], n->y + n->reff);
		}
		out->xyspan = Maxd (hi[0] - lo[0], hi[1] - lo[1]);
		out->sockets = t->num_sockets;
		if (getenv ("DEBUG_SOCKETS"))
			for (int i = 0; i < t->num_sockets; ++i)
				fprintf (stderr, "  socket %2d kind %d room %2d at %7.1f %7.1f %7.1f yaw %6.1f\n", i, t->sockets[i].kind, t->sockets[i].room, t->sockets[i].pos[0], t->sockets[i].pos[1], t->sockets[i].pos[2], t->sockets[i].yaw);
	}
	// Basalt: count it, then dig where it touches diggable ground and check it survives.
	{
		const int n[3] = {t->size[0] * TERRAIN_CHUNK, t->size[1] * TERRAIN_CHUNK, t->size[2] * TERRAIN_CHUNK};
		static const int nb[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
		int				 found[2][3] = {{0}}, have = 0;
		for (int z = 1; z < n[2] - 1; ++z)
			for (int y = 1; y < n[1] - 1; ++y)
				for (int x = 1; x < n[0] - 1; ++x)
				{
					uint8_t m;
					if (Terrain_Sample (t, x, y, z, &m) >= 0 || m != TERRAIN_MAT_BASALT)
						continue;
					out->basalt++;
					for (int k = 0; k < 6 && !have; ++k)
					{
						uint8_t m2;
						const int sx = x + nb[k][0], sy = y + nb[k][1], sz = z + nb[k][2];
						if (sx < 2 || sy < 2 || sz < 2 || sx > n[0] - 3 || sy > n[1] - 3 || sz > n[2] - 3)
							continue;
						if (Terrain_Sample (t, sx, sy, sz, &m2) < 0 &&
							(m2 == TERRAIN_MAT_ROCK || m2 == TERRAIN_MAT_DIRT || m2 == TERRAIN_MAT_SCARRED || m2 == TERRAIN_MAT_CREVASSE))
						{
							const int a[3] = {x, y, z}, b[3] = {sx, sy, sz};
							memcpy (found[0], a, sizeof (a)), memcpy (found[1], b, sizeof (b));
							have = 1;
						}
					}
				}
		if (have)
		{
			uint8_t			mb0, mn0, mb1, mn1;
			const int		sb0 = Terrain_Sample (t, found[0][0], found[0][1], found[0][2], &mb0), sn0 = Terrain_Sample (t, found[1][0], found[1][1], found[1][2], &mn0);
			terrain_op_t	dig = {TERRAIN_OP_DIG, 0, 4 * TERRAIN_SUB, {found[1][0] * TERRAIN_SUB, found[1][1] * TERRAIN_SUB, found[1][2] * TERRAIN_SUB}, {0, 0, 0}, 0, 0};
			terrain_op_t	det[8];
			Terrain_ApplyOp (t, &dig);
			const int sb1 = Terrain_Sample (t, found[0][0], found[0][1], found[0][2], &mb1), sn1 = Terrain_Sample (t, found[1][0], found[1][1], found[1][2], &mn1);
			const int islands = Terrain_IceFindIslands (t, &dig, det, 8);
			// 1. the targeted basalt sample stays solid and unchanged; 2. its diggable neighbour opened;
			// 3. a detach may take a thin non-basalt splinter, but never a basalt seed or any basalt voxel
			bool det_ok = true;
			for (int k = 0; k < islands; ++k)
			{
				uint8_t ms = 0;
				if (det[k].kind != TERRAIN_OP_DETACH || Terrain_Sample (t, det[k].center[0], det[k].center[1], det[k].center[2], &ms) >= 0 || ms == TERRAIN_MAT_BASALT)
					det_ok = false;
			}
			if (islands)
				for (int k = 0; k < islands; ++k)
					Terrain_ApplyOp (t, &det[k]);
			long basalt_after = 0;
			for (int z = 1; z < n[2] - 1; ++z)
				for (int y = 1; y < n[1] - 1; ++y)
					for (int x = 1; x < n[0] - 1; ++x)
					{
						uint8_t m;
						basalt_after += Terrain_Sample (t, x, y, z, &m) < 0 && m == TERRAIN_MAT_BASALT;
					}
			const int sb2 = Terrain_Sample (t, found[0][0], found[0][1], found[0][2], &mb1);
			out->dig_found = 1;
			out->dig_ok = sb0 < 0 && sb1 < 0 && sb1 == sb0 && mb0 == TERRAIN_MAT_BASALT && sb2 < 0 && mb1 == TERRAIN_MAT_BASALT && (sn1 >= 0 || sn1 > sn0) && det_ok &&
						  basalt_after == out->basalt;
			(void)mn0, (void)mn1;
			if (!out->dig_ok)
				fprintf (stderr, "  dig-immunity: basalt %d->%d (mat %d->%d), neighbour %d->%d, %d detach ops (seeds %s), basalt voxels %ld->%ld\n", sb0, sb1, mb0, mb1, sn0, sn1, islands, det_ok ? "ok" : "BASALT", out->basalt, basalt_after);
		}
	}
	out->helix = t->plan->macro_tunnels[0], out->drop = t->plan->macro_tunnels[1], out->throat = t->plan->macro_tunnels[2], out->merged = t->plan->macro_merged, out->weave = t->plan->macro_weaves, out->nook = t->plan->macro_nooks, out->temple = t->plan->macro_temples;
	CaveFree (c);
	Terrain_Free (t);
	return 0;
}

int main (int argc, char **argv)
{
	const char *preset = "f2";
	int			i = 1;
	bool		tall = false;
	for (; i + 1 < argc; )
	{
		if (!strcmp (argv[i], "--preset"))
			preset = argv[i + 1], i += 2;
		else if (!strcmp (argv[i], "--tall"))
			tall = true, ++i;
		else
			break;
	}
	if (i < argc && !strcmp (argv[i], "--tall"))
		tall = true, ++i;
	if (i >= argc)
	{
		fprintf (stderr, "usage: %s [--preset f1|f2|f3|f4|sv] [--tall] <macro 0..6> <seed...>\n", argv[0]);
		return 2;
	}
	const int macro = atoi (argv[i++]);
	int32_t	  size[3];
	const unsigned features = PresetFeatures (preset, macro, tall, size);
	int		  bad = 0;
	for (; i < argc; ++i)
	{
		const unsigned seed = (unsigned)strtoul (argv[i], NULL, 10);
		result_t a, b;
		Run (seed, features, size, &a, true);
		if (getenv ("NODET")) b = a; else Run (seed, features, size, &b, false);
		const bool det = a.hash == b.hash, ok = a.connected && (macro == 0 || (a.merged >= 1 && a.weave >= 1 && a.nook >= 4 && a.temple >= 1)) && a.mreached == a.mpoints && det && (!a.basalt || (a.dig_found && a.dig_ok));
		printf ("%s%s macro %d seed %2u: anchors %s (attempt %d rank %d), macro-room points %d/%d (all rooms %d/%d), sightlines %d/%d blocked, rooms T%d C%d W%d X%d S%d, connectors helix %d drop %d "
				"throat %d merged %d weave %d nook %d temple %d, zspan %.0f, xyspan %.0f, aspect %.2f, sockets %d, subbiomes W%d C%d B%d A%d, basalt %ld vox, dig-immunity %s, %.0f ms, hash %016" PRIx64 " %s\n",
				preset, tall ? " tall" : "", macro, seed, a.connected ? "ok" : "FAIL", a.attempts, a.rank, a.mreached, a.mpoints, a.reached, a.points, a.blocked, a.tested, a.rooms[1], a.rooms[2], a.rooms[3],
				a.rooms[4], a.rooms[5], a.helix, a.drop, a.throat, a.merged, a.weave, a.nook, a.temple, a.zspan, a.xyspan, a.xyspan > 0 ? a.zspan / a.xyspan : 0, a.sockets, a.sub[SB_WORKSHOP], a.sub[SB_CREVASSE], a.sub[SB_BASALT], a.sub[SB_AGARTHA], a.basalt,
				!a.basalt ? "n/a" : a.dig_found && a.dig_ok ? "ok" : a.dig_found ? "FAIL" : "NO-CASE", a.ms, a.hash, det ? "deterministic" : "NONDETERMINISTIC");
		bad += !ok;
	}
	return bad != 0;
}
