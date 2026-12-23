/*
 * Client side of the editable terrain prototype: meshes and draws the client's copy of the region
 * (terrain_client, see cl_terrain.c), plus the console commands for trying it.
 * GPL-2.0-or-later, as the rest of the engine.
 *
 * This file never edits the field: its commands go through SV_Terrain_Edit on the server, and the
 * edits come back like any other through the op stream.
 * Lighting is computed per vertex on the CPU (ambient occlusion, a lamp at the eye, cl_dlights).
 * r_terrain_style 0 draws it through the untextured basic shader (the original ice look); styles
 * 1-3 draw through the terrain shader with a procedural nearest-texel atlas (r_terrain_tex.c) and
 * add their own props (r_terrain_props.c).
 */
#include "quakedef.h"
#include "terrain.h"
#include "r_terrain_style.h"

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif

static void R_DrawTerrainTextured (cb_context_t *cbx);

typedef struct
{
	float pos[3];
	float normal[3];
	byte  material;
	byte  ao;
	byte  up; // how much the surface faces up, 0-255; snow settles on it in the ice look
	byte  axis; // dominant axis of the face normal: the textured styles project the atlas along it
} terrain_drawvert_t;

double r_terrain_relight_spent; // ms spent relighting and copying terrain vertices, and how many, since last read (telemetry)
int	   r_terrain_relight_verts, r_terrain_drawn_verts;

typedef struct
{
	terrain_drawvert_t *verts;
	int					num_verts, cap_verts;
	vec3_t				mins, maxs;
	// lit vertices kept from the last frame that drew this chunk (see Terrain_LitFor)
	byte			   *lit;
	size_t				lit_cap;
	int					lit_style; // -1: nothing kept
	uint32_t			lit_key;
	vec3_t				lit_eye;
} terrain_draw_t;

// One chunk meshed on a worker: the result waits here until the main thread swaps it in.
typedef struct
{
	int					chunk;
	terrain_mesh_t		mesh;
	terrain_drawvert_t *verts;
	int					num_verts, cap_verts;
} terrain_job_t;
static terrain_job_t *terrain_jobs;
static int			  terrain_num_jobs, terrain_cap_jobs;
static task_handle_t  terrain_job_task;
static qboolean		  terrain_job_running;
static double		  terrain_job_start;

static terrain_t	  *terrain; // the region the draws below were built for; equals terrain_client once R_Terrain_Update ran
static unsigned		   terrain_draw_epoch;
static int			   terrain_draw_count;
static terrain_draw_t *terrain_draws;
static terrain_mesh_t  terrain_scratch;
static double		   terrain_last_remesh_ms;
static int			   terrain_last_remesh_chunks;

static cvar_t r_terrain = {"r_terrain", "1", CVAR_NONE};
extern cvar_t r_terrain_model_light, r_fullbright, r_lightmap, r_gpulightmapupdate;
static cvar_t r_terrain_lamp = {"r_terrain_lamp", "290", CVAR_NONE};		// reach of the eye lamp in units; 0 turns it off (205 before 2026-12-22, 450 before 2026-12-12)
// the eye lamp's strength straight on (0.18 before 2026-12-22, 0.85 before 2026-12-12)
static cvar_t r_terrain_lamp_strength = {"r_terrain_lamp_strength", "0.24", CVAR_NONE};
cvar_t r_terrain_monster_glow = {"r_terrain_monster_glow", "0.15", CVAR_ARCHIVE}; // light a monster has of its own in the caves; 0 is none
// dynamic lights' falloff on the terrain: 1 DarkPlaces' (full to about 40% of the radius, then a smooth tail), 0 the old (1 - d/r)^2
static cvar_t r_terrain_dlight_falloff = {"r_terrain_dlight_falloff", "1", CVAR_NONE};
static void R_Terrain_Remesh_cb (cvar_t *var);
// 1: every triangle shaded with the field's smooth normals; 0 the old look (one flat normal per triangle but on dirt)
static cvar_t r_terrain_smooth = {"r_terrain_smooth", "1", CVAR_NONE};
// Smooth normals snap to the face normal where they bend away from it by more than this cosine (0.93 is about 21.5
// degrees), so fractured rock and ice keep crisp ridges while gentle curves stay smooth; 0 turns the snap off.
static cvar_t r_terrain_crease = {"r_terrain_crease", "0.93", CVAR_NONE};
static cvar_t r_terrain_biome = {"r_terrain_biome", "1", CVAR_NONE};		// 0 rock cave, 1 ice cave
static cvar_t r_terrain_ambient = {"r_terrain_ambient", "0.024", CVAR_NONE};
static cvar_t r_terrain_dlights = {"r_terrain_dlights", "1.4", CVAR_NONE}; // strength of rockets, explosions, flares on the terrain; 0 off
static cvar_t r_terrain_maxlight = {"r_terrain_maxlight", "1.15", CVAR_ARCHIVE}; // soft luminance ceiling so stacked flares + drill + room lights do not blow out to white
cvar_t		  r_terrain_style = {"r_terrain_style", "1", CVAR_ARCHIVE}; // 0 original untextured ice, 1 workshop, 2 glacier, 3 Agartha
cvar_t		  r_terrain_props = {"r_terrain_props", "1", CVAR_NONE};	 // 0 hides the styles' props and their lights

static const float terrain_colors[2][TERRAIN_MAT_COUNT][3] = {
	{
		{0.44f, 0.41f, 0.39f}, // rock
		{0.46f, 0.31f, 0.19f}, // dirt
		{0.95f, 0.72f, 0.18f}, // gold
		{0.62f, 0.64f, 0.60f}, // player fill
		{0.58f, 0.31f, 0.12f}, // gingerbread
		{0.14f, 0.16f, 0.19f}, // basalt
		{0.16f, 0.56f, 0.72f}, // crevasse ice
		{0.16f, 0.20f, 0.29f}, // agartha
		{0.50f, 0.68f, 0.80f}, // scarred glacier
	},
	{
		{0.50f, 0.74f, 0.93f}, // glacier ice
		{0.90f, 0.94f, 1.00f}, // packed snow
		{0.16f, 0.34f, 0.66f}, // old blue ice
		{0.80f, 0.90f, 0.98f}, // cut ice
		{0.58f, 0.31f, 0.12f}, // gingerbread
		{0.14f, 0.16f, 0.19f}, // basalt
		{0.16f, 0.56f, 0.72f}, // crevasse ice
		{0.16f, 0.20f, 0.29f}, // agartha
		{0.50f, 0.68f, 0.80f}, // scarred glacier
	},
};
static const float terrain_snow[3] = {0.94f, 0.97f, 1.0f};
static const float terrain_deep_ice[3] = {0.05f, 0.22f, 0.45f}; // what shadowed ice falls to instead of black

static void Terrain_FreeDraws (void)
{
	R_Terrain_FinishMeshing ();
	for (int i = 0; i < terrain_draw_count; ++i)
	{
		free (terrain_draws[i].verts);
		free (terrain_draws[i].lit);
	}
	free (terrain_draws);
	terrain_draws = NULL;
	terrain_draw_count = 0;
	terrain = NULL;
}

// Materials that read as fractured rock or ice: snow drifts, masonry and gingerbread stay smooth.
static qboolean Terrain_Fractured (int material)
{
	return material == TERRAIN_MAT_ROCK || material == TERRAIN_MAT_GOLD || material == TERRAIN_MAT_BASALT || material == TERRAIN_MAT_CREVASSE ||
		   material == TERRAIN_MAT_AGARTHA || material == TERRAIN_MAT_SCARRED;
}

// Expands a chunk's indexed mesh to unshared triangles. With r_terrain_smooth (the default) every vertex keeps
// the field's smooth normal, so the lamp and the dynamic lights no longer change per triangle; with 0, rock keeps
// one normal per face so it reads as facets and dirt keeps the smooth normals (the old look).
// Shared by the chunk jobs and the falling ice draws.
static void Terrain_BuildVerts (terrain_drawvert_t **verts, int *num_verts, int *cap_verts, const terrain_mesh_t *mesh)
{
	*num_verts = mesh->num_indices;
	if (*num_verts > *cap_verts)
	{
		*cap_verts = *num_verts + *num_verts / 4;
		*verts = (terrain_drawvert_t *)realloc (*verts, *cap_verts * sizeof (**verts));
	}
	for (int k = 0; k < mesh->num_indices; k += 3)
	{
		const terrain_vertex_t *v[3] = {&mesh->verts[mesh->indices[k]], &mesh->verts[mesh->indices[k + 1]], &mesh->verts[mesh->indices[k + 2]]};
		vec3_t					e1, e2, face, sum;
		VectorSubtract (v[1]->pos, v[0]->pos, e1);
		VectorSubtract (v[2]->pos, v[0]->pos, e2);
		CrossProduct (e1, e2, face);
		VectorNormalize (face);
		VectorAdd (v[0]->normal, v[1]->normal, sum);
		VectorAdd (sum, v[2]->normal, sum);
		if (DotProduct (face, sum) < 0.0f)
			VectorInverse (face);
		const qboolean smooth = r_terrain_smooth.value != 0.0f || (v[0]->material == TERRAIN_MAT_DIRT && v[1]->material == TERRAIN_MAT_DIRT && v[2]->material == TERRAIN_MAT_DIRT);
		for (int i = 0; i < 3; ++i)
		{
			terrain_drawvert_t *out = &(*verts)[k + i];
			VectorCopy (v[i]->pos, out->pos);
			VectorCopy (smooth ? v[i]->normal : face, out->normal);
			if (smooth && r_terrain_smooth.value != 0.0f && r_terrain_crease.value > 0.0f && Terrain_Fractured (v[i]->material))
			{
				// crease angle: a vertex normal far from its triangle's face is pulled onto the face
				const float d = DotProduct (v[i]->normal, face);
				if (d < r_terrain_crease.value)
				{
					const float t = CLAMP (0.0f, (r_terrain_crease.value - d) / 0.10f, 1.0f) * 0.92f;
					for (int a = 0; a < 3; ++a)
						out->normal[a] = v[i]->normal[a] + (face[a] - v[i]->normal[a]) * t;
					VectorNormalize (out->normal);
				}
			}
			out->material = v[i]->material < TERRAIN_MAT_COUNT ? v[i]->material : 0;
			out->ao = v[i]->ao;
			out->up = (byte)(CLAMP (0.0f, v[i]->normal[2], 1.0f) * 255.0f);
			out->axis = fabsf (face[0]) >= fabsf (face[1]) && fabsf (face[0]) >= fabsf (face[2]) ? 0 : (fabsf (face[1]) >= fabsf (face[2]) ? 1 : 2);
		}
	}
}

static void Terrain_BuildDraw (terrain_job_t *job, const terrain_mesh_t *mesh)
{
	Terrain_BuildVerts (&job->verts, &job->num_verts, &job->cap_verts, mesh);
}

/*
Falling ice (sv_terrain_ice.c): each live body's brick mesh, moved to its interpolated pose, drawn
like one more chunk.
*/
#define ICE_DRAWS 32
static terrain_draw_t terrain_ice_draws[ICE_DRAWS];
static int			  terrain_ice_count;

static void Terrain_IceBuild (void)
{
	terrain_ice_count = 0;
	const int n = q_min (SV_Terrain_IceDrawCount (), ICE_DRAWS);
	for (int i = 0; i < n; ++i)
	{
		const terrain_mesh_t *mesh;
		float				  pos[3], R[9], com[3];
		if (!SV_Terrain_IceDraw (i, &mesh, pos, R, com))
			continue;
		terrain_draw_t *draw = &terrain_ice_draws[terrain_ice_count++];
		Terrain_BuildVerts (&draw->verts, &draw->num_verts, &draw->cap_verts, mesh);
		draw->lit_style = -1; // it moves every frame: light it again
		for (int a = 0; a < 3; ++a)
		{
			draw->mins[a] = 1e9f;
			draw->maxs[a] = -1e9f;
		}
		for (int k = 0; k < draw->num_verts; ++k)
		{
			terrain_drawvert_t *v = &draw->verts[k];
			float				p[3] = {v->pos[0] - com[0], v->pos[1] - com[1], v->pos[2] - com[2]}, nrm[3] = {v->normal[0], v->normal[1], v->normal[2]};
			for (int a = 0; a < 3; ++a)
			{
				v->pos[a] = pos[a] + R[a * 3] * p[0] + R[a * 3 + 1] * p[1] + R[a * 3 + 2] * p[2];
				v->normal[a] = R[a * 3] * nrm[0] + R[a * 3 + 1] * nrm[1] + R[a * 3 + 2] * nrm[2];
				draw->mins[a] = q_min (draw->mins[a], v->pos[a]);
				draw->maxs[a] = q_max (draw->maxs[a], v->pos[a]);
			}
			v->up = (byte)(CLAMP (0.0f, v->normal[2], 1.0f) * 255.0f);
			const float ax = fabsf (v->normal[0]), ay = fabsf (v->normal[1]), az = fabsf (v->normal[2]);
			v->axis = ax >= ay && ax >= az ? 0 : (ay >= az ? 1 : 2);
		}
	}
}

static void Terrain_MeshTask (int index, void *data)
{
	terrain_job_t *job = &terrain_jobs[index];
	const int	   cx = job->chunk % terrain->size[0], cy = job->chunk / terrain->size[0] % terrain->size[1],
				   cz = job->chunk / (terrain->size[0] * terrain->size[1]);
	Terrain_MeshChunk (terrain, cx, cy, cz, &job->mesh);
	Terrain_BuildDraw (job, &job->mesh);
}

// Takes the finished meshes: each job's vertices change places with the chunk's old ones.
static void Terrain_TakeJobs (void)
{
	for (int i = 0; i < terrain_num_jobs; ++i)
	{
		terrain_job_t	   *job = &terrain_jobs[i];
		terrain_draw_t	   *draw = &terrain_draws[job->chunk];
		terrain_drawvert_t *verts = draw->verts;
		const int			cap = draw->cap_verts;
		draw->verts = job->verts;
		draw->num_verts = job->num_verts;
		draw->cap_verts = job->cap_verts;
		draw->lit_style = -1;
		job->verts = verts;
		job->cap_verts = cap;
	}
	terrain_last_remesh_ms = (Sys_DoubleTime () - terrain_job_start) * 1000.0;
	terrain_last_remesh_chunks = terrain_num_jobs;
	terrain_num_jobs = 0;
	terrain_job_running = false;
}

/*
Waits for chunks being meshed on the workers and takes them. Anything that changes or frees the
client's field calls this first, so a worker never reads a field while it is written.
*/
void R_Terrain_FinishMeshing (void)
{
	if (!terrain_job_running)
		return;
	Task_Join (terrain_job_task, TASK_TIMEOUT_INFINITE);
	Terrain_TakeJobs ();
}

// Hands the dirty chunks to the workers, one chunk each; the frame goes on drawing the old meshes.
static void Terrain_RemeshDirty (void)
{
	terrain_last_remesh_chunks = 0; // set again only on the frame a job is taken, for the report below
	if (terrain_job_running)
	{
		if (!Task_Join (terrain_job_task, 0))
			return;
		Terrain_TakeJobs ();
	}
	int count = 0;
	for (int i = 0; i < terrain_draw_count; ++i)
		count += terrain->chunks[i].dirty != 0;
	if (!count)
		return;
	if (count > terrain_cap_jobs)
	{
		terrain_jobs = (terrain_job_t *)realloc (terrain_jobs, count * sizeof (*terrain_jobs));
		memset (terrain_jobs + terrain_cap_jobs, 0, (count - terrain_cap_jobs) * sizeof (*terrain_jobs));
		terrain_cap_jobs = count;
	}
	terrain_num_jobs = 0;
	for (int i = 0; i < terrain_draw_count; ++i)
		if (terrain->chunks[i].dirty)
		{
			terrain->chunks[i].dirty = 0;
			terrain_jobs[terrain_num_jobs++].chunk = i;
		}
	terrain_job_start = Sys_DoubleTime ();
	terrain_job_running = true;
	terrain_job_task = Task_AllocateAssignIndexedFuncAndSubmit (Terrain_MeshTask, terrain_num_jobs, NULL, 0);
}

/*
Main thread, once per frame before drawing: follow the server's region and remesh what changed.
*/
void R_Terrain_Update (void)
{
	if (terrain_draw_epoch != terrain_client_epoch)
	{
		terrain_draw_epoch = terrain_client_epoch;
		Terrain_FreeDraws ();
		terrain = terrain_client;
		if (terrain)
		{
			terrain_draw_count = terrain->size[0] * terrain->size[1] * terrain->size[2];
			terrain_draws = (terrain_draw_t *)calloc (terrain_draw_count, sizeof (*terrain_draws));
			for (int i = 0; i < terrain_draw_count; ++i)
			{
				terrain_draws[i].lit_style = -1;
				const int cell[3] = {i % terrain->size[0], i / terrain->size[0] % terrain->size[1], i / (terrain->size[0] * terrain->size[1])};
				for (int a = 0; a < 3; ++a)
				{
					terrain_draws[i].mins[a] = (float)(terrain->origin[a] + cell[a] * TERRAIN_CHUNK_UNITS - TERRAIN_CELL);
					terrain_draws[i].maxs[a] = (float)(terrain->origin[a] + (cell[a] + 1) * TERRAIN_CHUNK_UNITS + TERRAIN_CELL);
				}
			}
		}
	}
	if (!terrain)
		return;
	Terrain_RemeshDirty ();
	Terrain_IceBuild ();
	R_TerrainStyle_Update (terrain, terrain_draw_epoch);
	if (terrain_last_remesh_chunks > 8)
	{
		int tris = 0;
		for (int i = 0; i < terrain_draw_count; ++i)
			tris += terrain_draws[i].num_verts / 3;
		Con_Printf ("terrain: meshed %d chunks in %.1f ms, %d triangles\n", terrain_last_remesh_chunks, terrain_last_remesh_ms, tris);
	}
	else if (terrain_last_remesh_chunks)
		Con_DPrintf ("terrain: remesh %.3f ms over %d chunks\n", terrain_last_remesh_ms, terrain_last_remesh_chunks);
}

/*
terrain_spawn [seed] [chunks_x chunks_y chunks_z]
Creates a cave region centred on the view position; its start room surrounds the player.
*/
static void Terrain_Spawn_f (void)
{
	if (!sv.active)
	{
		Con_Printf ("terrain_spawn: needs a local server\n");
		return;
	}
	const uint32_t seed = Cmd_Argc () > 1 ? (uint32_t)atoi (Cmd_Argv (1)) : 1;
	int32_t		   size[3] = {4, 4, 3};
	if (Cmd_Argc () > 4)
		for (int i = 0; i < 3; ++i)
			size[i] = CLAMP (1, atoi (Cmd_Argv (2 + i)), 16);
	SV_Terrain_SpawnAt (r_refdef.vieworg, seed, size);
}

/*
terrain_probe
Prints where the local player is relative to the terrain; the scripted collision check reads it.
*/
static void Terrain_Probe_f (void)
{
	if (!terrain_active || !sv.active || !sv_player)
	{
		Con_Printf ("terrain_probe: needs a terrain and a local server\n");
		return;
	}
	const terrain_op_t *ops;
	const float *o = sv_player->v.origin;
	const vec3_t center = {o[0], o[1], o[2] + 4.0f};
	Con_Printf (
		"terrain_probe: origin %.1f %.1f %.1f vel %.0f %.0f %.0f onground %d field %.1f overlap %d ops %d\n", o[0], o[1], o[2], sv_player->v.velocity[0],
		sv_player->v.velocity[1], sv_player->v.velocity[2], ((int)sv_player->v.flags & FL_ONGROUND) != 0, Terrain_SampleWorld (terrain_active, center),
		Terrain_BoxOverlaps (terrain_active, o, sv_player->v.mins, sv_player->v.maxs), SV_Terrain_OpLog (&ops));
}

// Marches the view ray through the field. Returns false when nothing is hit within range.
static qboolean Terrain_ViewTrace (vec3_t hit)
{
	vec3_t forward, right, up;
	AngleVectors (cl.viewangles, forward, right, up);
	float travelled = 0.0f;
	while (travelled < 4096.0f)
	{
		VectorMA (r_refdef.vieworg, travelled, forward, hit);
		const float d = Terrain_SampleWorld (terrain_active, hit);
		if (d <= 1.0f)
			return true; // also true at once when the eye is inside solid, so a buried player can dig out
		travelled += q_max (d * 0.8f, 2.0f);
	}
	return false;
}

/*
terrain_dig [radius]   terrain_fill [radius]
Applies one sphere op where the view ray meets the terrain. Radius is in Quake units.
*/
static void Terrain_Edit (int kind)
{
	if (!terrain_active || !sv.active)
	{
		Con_Printf ("no terrain on a local server; use terrain_spawn or a drg* map\n");
		return;
	}
	const float radius = Cmd_Argc () > 1 ? (float)atof (Cmd_Argv (1)) : 56.0f;
	vec3_t		hit;
	if (!Terrain_ViewTrace (hit))
	{
		Con_Printf ("terrain: nothing in view\n");
		return;
	}
	const int changed = SV_Terrain_Edit (kind, hit, radius);
	Con_DPrintf ("terrain: %s r=%g changed %d samples\n", kind == TERRAIN_OP_DIG ? "dig" : "fill", radius, changed);
}

static void Terrain_Dig_f (void)
{
	Terrain_Edit (TERRAIN_OP_DIG);
}

static void Terrain_Fill_f (void)
{
	Terrain_Edit (TERRAIN_OP_FILL);
}

static void Terrain_Clear_f (void)
{
	SV_Terrain_Clear ();
}

/*
terrain_bench
Remeshes every chunk a few times and reports the per-chunk cost inside the engine build.
*/
static void Terrain_Bench_f (void)
{
	if (!terrain)
	{
		Con_Printf ("no terrain; use terrain_spawn first\n");
		return;
	}
	double total = 0.0, worst = 0.0;
	int	   surface = 0;
	for (int rep = 0; rep < 4; ++rep)
		for (int cz = 0; cz < terrain->size[2]; ++cz)
			for (int cy = 0; cy < terrain->size[1]; ++cy)
				for (int cx = 0; cx < terrain->size[0]; ++cx)
				{
					const double start = Sys_DoubleTime ();
					Terrain_MeshChunk (terrain, cx, cy, cz, &terrain_scratch);
					const double ms = (Sys_DoubleTime () - start) * 1000.0;
					if (!terrain_scratch.num_indices)
						continue;
					total += ms;
					worst = q_max (worst, ms);
					++surface;
				}
	if (surface)
		Con_Printf ("terrain_bench: %d surface chunks, mean %.3f ms, worst %.3f ms per chunk remesh\n", surface / 4, total / surface, worst);
}

// The server replaces the region on map load (sv_terrain.c); R_Terrain_Update picks that up.
void R_Terrain_NewMap (void) {}

void R_Terrain_Init (void)
{
	Cvar_RegisterVariable (&r_terrain);
	Cvar_RegisterVariable (&r_terrain_lamp);
	Cvar_RegisterVariable (&r_terrain_lamp_strength);
	Cvar_RegisterVariable (&r_terrain_monster_glow);
	Cvar_RegisterVariable (&r_terrain_dlight_falloff);
	Cvar_RegisterVariable (&r_terrain_smooth);
	Cvar_SetCallback (&r_terrain_smooth, R_Terrain_Remesh_cb);
	Cvar_RegisterVariable (&r_terrain_crease);
	Cvar_SetCallback (&r_terrain_crease, R_Terrain_Remesh_cb);
	Cvar_RegisterVariable (&r_terrain_ambient);
	Cvar_RegisterVariable (&r_terrain_biome);
	Cvar_RegisterVariable (&r_terrain_dlights);
	Cvar_RegisterVariable (&r_terrain_maxlight);
	Cvar_RegisterVariable (&r_terrain_model_light);
	Cvar_RegisterVariable (&r_terrain_style);
	Cvar_RegisterVariable (&r_terrain_props);
	R_TerrainStyle_Init ();
	R_TerrainProps_Init ();
	Cmd_AddCommand ("terrain_spawn", Terrain_Spawn_f);
	Cmd_AddCommand ("terrain_dig", Terrain_Dig_f);
	Cmd_AddCommand ("terrain_fill", Terrain_Fill_f);
	Cmd_AddCommand ("terrain_clear", Terrain_Clear_f);
	Cmd_AddCommand ("terrain_bench", Terrain_Bench_f);
	Cmd_AddCommand ("terrain_probe", Terrain_Probe_f);
}

/*
Lighting cache. Lighting a chunk's vertices is the expensive part of drawing the terrain, and most
frames nothing it depends on has changed. A chunk keeps the vertices it was last drawn with, and
lights them again only when its mesh, the look, the lighting cvars, the dynamic lights that reach
it, or (while the eye lamp reaches it) the eye moved by more than a couple of units.
*/
static uint32_t Terrain_KeyMix (uint32_t h, uint32_t v)
{
	h ^= v;
	return h * 16777619u;
}

static uint32_t Terrain_KeyFloat (uint32_t h, float f, float step)
{
	return Terrain_KeyMix (h, (uint32_t)(int32_t)floorf (f / step + 0.5f));
}

/*
A dynamic light's share at distance `dist` of its radius. DarkPlaces' curve (as quakevr's vr_glsl_lighting.h
uses it): (1 - d) * 2 / (1 + d^2) for d = dist / radius, clamped to 1: 1.0, 0.8, 0.32 at a quarter, a half and
three quarters of the radius, where the old (1 - d)^2 gave 0.56, 0.25, 0.06.
*/
static float Terrain_DlightFall (float dist, float radius)
{
	const float d = dist / radius;
	if (r_terrain_dlight_falloff.value == 0.0f)
		return (1.0f - d) * (1.0f - d);
	return CLAMP (0.0f, (1.0f - d) * 2.0f / (1.0f + d * d), 1.0f);
}

// The live dynamic lights with the colour the cave shows them in. Plain white ones are warmed so fire reads against the ice.
static int Terrain_GatherLights (const dlight_t *lights[MAX_DLIGHTS], float light_rgb[MAX_DLIGHTS][3])
{
	int n = 0;
	if (r_terrain_dlights.value <= 0.0f)
		return 0;
	for (int i = 0; i < MAX_DLIGHTS; ++i)
	{
		const dlight_t *dl = &cl_dlights[i];
		if (dl->die < cl.time || dl->radius <= 0.0f)
			continue;
		const qboolean white = fabsf (dl->color[0] - dl->color[1]) < 0.05f && fabsf (dl->color[1] - dl->color[2]) < 0.05f;
		const float	   level = white ? (dl->color[0] > 0.0f ? dl->color[0] : 1.0f) : 1.0f;
		light_rgb[n][0] = (white ? level : dl->color[0]) * r_terrain_dlights.value;
		light_rgb[n][1] = (white ? level * 0.74f : dl->color[1]) * r_terrain_dlights.value;
		light_rgb[n][2] = (white ? level * 0.42f : dl->color[2]) * r_terrain_dlights.value;
		lights[n++] = dl;
	}
	return n;
}

// True when everything that is not terrain (monsters, items, kit pieces, props) takes the cave's light instead of the full
// brightness the engine falls back to in a map without baked light.
qboolean R_TerrainLightsModels (void)
{
	return terrain_client && r_terrain.value && cl.worldmodel && !cl.worldmodel->lightdata && r_terrain_model_light.value > 0.0f && !r_fullbright.value &&
		   !r_lightmap.value && r_gpulightmapupdate.value && !CL_CaveLabFullbright (); // CPU lightmap frames publish no clustered lights
}

// The ambient and eye-lamp terms of the cave for the brush shader: rgb and dynamic light strength, rgb and lamp falloff.
void R_TerrainLightTerms (float ambient[4], float lamp[4])
{
	const terrain_style_t *st = R_TerrainStyle_Current () > 0 ? R_TerrainStyle_Get () : NULL;
	const float			   reach = r_terrain_lamp.value * (st ? st->lamp_reach : 1.0f);
	for (int c = 0; c < 3; ++c)
	{
		ambient[c] = (st ? st->ambient[c] : 1.0f) * r_terrain_ambient.value;
		lamp[c] = reach > 0.0f ? (st ? st->lamp[c] : 1.0f) * r_terrain_lamp_strength.value : 0.0f;
	}
	ambient[3] = r_terrain_dlights.value;
	lamp[3] = reach > 0.0f ? 1.0f / (reach * reach * 0.08f) : 0.0f;
}

// Soft luminance-preserving shoulder capping stacked light smoothly at r_terrain_maxlight.
static inline void Terrain_ClampLight (float lit[3])
{
	const float cap = r_terrain_maxlight.value;
	if (cap <= 0.0f)
		return;
	const float peak = q_max (lit[0], q_max (lit[1], lit[2]));
	const float knee = cap * 0.65f;
	if (peak > knee)
	{
		const float excess = peak - knee;
		const float span = cap - knee;
		const float scale = (knee + span * (excess / (excess + span))) / peak;
		lit[0] *= scale;
		lit[1] *= scale;
		lit[2] *= scale;
	}
}

// The light the cave would show at a point: ambient, the eye lamp and every dynamic light, with the terrain's own curves.
// 1 is the surface's full colour. Without a normal (a whole model) the facing term is an average one.
void R_TerrainLightAt (const vec3_t pos, const float *normal, float rgb[3])
{
	static int			   cached_frame = -1;
	static const dlight_t *lights[MAX_DLIGHTS];
	static float		   light_rgb[MAX_DLIGHTS][3], ambient[4], lamp[4];
	static int			   num;
	if (cached_frame != r_framecount)
	{
		cached_frame = r_framecount;
		num = Terrain_GatherLights (lights, light_rgb);
		R_TerrainLightTerms (ambient, lamp);
	}
	vec3_t to;
	VectorSubtract (r_origin, pos, to);
	float dist2 = DotProduct (to, to);
	float facing = normal ? q_max (0.0f, DotProduct (to, normal) / sqrtf (dist2 + 1.0f)) : 0.7f;
	for (int c = 0; c < 3; ++c)
		rgb[c] = ambient[c] * (normal ? 0.75f + 0.25f * normal[2] : 0.9f) + lamp[c] * facing / (1.0f + dist2 * lamp[3]);
	for (int n = 0; n < num; ++n)
	{
		VectorSubtract (lights[n]->origin, pos, to);
		dist2 = DotProduct (to, to);
		if (dist2 >= lights[n]->radius * lights[n]->radius)
			continue;
		const float dist = sqrtf (dist2);
		facing = normal ? (DotProduct (to, normal) / (dist + 1.0f) + 0.45f) / 1.45f : 0.7f;
		if (facing > 0.0f)
			VectorMA (rgb, Terrain_DlightFall (dist, lights[n]->radius) * facing, light_rgb[n], rgb);
	}
	Terrain_ClampLight (rgb);
}

static void R_Terrain_Remesh_cb (cvar_t *var)
{
	(void)var;
	if (!terrain_client)
		return;
	R_Terrain_FinishMeshing ();
	const int n = terrain_client->size[0] * terrain_client->size[1] * terrain_client->size[2];
	for (int i = 0; i < n; ++i)
		terrain_client->chunks[i].dirty = 1;
}

// The cached vertices still hold for this frame?
static qboolean
Terrain_LitFresh (terrain_draw_t *draw, int style, float lamp, const dlight_t *const *lights, const float (*light_rgb)[3], const int *near, int num_near)
{
	uint32_t key = Terrain_KeyMix (2166136261u, (uint32_t)style);
	const qboolean polished = style == 1 && CL_CaveLabFinish () == 2;
	key = Terrain_KeyMix (key, polished);
	key = Terrain_KeyFloat (key, lamp, 1.0f);
	key = Terrain_KeyFloat (key, r_terrain_ambient.value, 0.001f);
	key = Terrain_KeyFloat (key, r_terrain_biome.value, 1.0f);
	key = Terrain_KeyFloat (key, r_terrain_lamp_strength.value, 0.001f);
	key = Terrain_KeyFloat (key, r_terrain_dlight_falloff.value, 1.0f);
	key = Terrain_KeyFloat (key, r_terrain_maxlight.value, 0.01f);
	for (int n = 0; n < num_near; ++n)
	{
		const dlight_t *dl = lights[near[n]];
		for (int a = 0; a < 3; ++a)
		{
			key = Terrain_KeyFloat (key, dl->origin[a], 2.0f);
			key = Terrain_KeyFloat (key, light_rgb[near[n]][a], 0.02f);
		}
		key = Terrain_KeyFloat (key, dl->radius, 2.0f);
	}
	// the eye lamp: within three of its reaches the eye's position matters, beyond it does not
	float gap2 = 0.0f;
	for (int a = 0; a < 3; ++a)
	{
		const float o = r_origin[a];
		const float d = o < draw->mins[a] ? draw->mins[a] - o : o > draw->maxs[a] ? o - draw->maxs[a] : 0.0f;
		gap2 += d * d;
	}
	const qboolean lamp_reaches = lamp > 0.0f && gap2 < lamp * lamp * 9.0f;
	key = Terrain_KeyMix (key, lamp_reaches);
	vec3_t moved;
	VectorSubtract (r_origin, draw->lit_eye, moved);
	const qboolean fresh = draw->lit_style == style && draw->lit_key == key && ((!lamp_reaches && !(polished && num_near)) || DotProduct (moved, moved) < 2.0f * 2.0f);
	if (!fresh)
	{
		draw->lit_style = style;
		draw->lit_key = key;
		VectorCopy (r_origin, draw->lit_eye);
	}
	return fresh;
}

static void *Terrain_LitReserve (terrain_draw_t *draw, size_t bytes)
{
	if (bytes > draw->lit_cap)
	{
		draw->lit_cap = bytes + bytes / 4;
		draw->lit = (byte *)realloc (draw->lit, draw->lit_cap);
	}
	return draw->lit;
}

// Copies a chunk's lit vertices into this frame's vertex memory and draws them.
static void Terrain_DrawLit (cb_context_t *cbx, const terrain_draw_t *draw, size_t vertex_size)
{
	VkBuffer	 buffer;
	VkDeviceSize buffer_offset;
	void		*out = R_VertexAllocate (draw->num_verts * vertex_size, &buffer, &buffer_offset);
	memcpy (out, draw->lit, draw->num_verts * vertex_size);
	vulkan_globals.vk_cmd_bind_vertex_buffers (cbx->cb, 0, 1, &buffer, &buffer_offset);
	vulkan_globals.vk_cmd_draw (cbx->cb, draw->num_verts, 1, 0, 0);
}

void R_DrawTerrain (cb_context_t *cbx)
{
	if (!terrain_draw_count || !r_terrain.value)
		return;
	if (R_TerrainStyle_Current () > 0)
	{
		R_DrawTerrainTextured (cbx);
		return;
	}

	R_BeginDebugUtilsLabel (cbx, "terrain");
	R_BindPipeline (cbx, VK_PIPELINE_BIND_POINT_GRAPHICS, vulkan_globals.terrain_pipeline[cbx->pipeline_variant]);

	const float lamp = r_terrain_lamp.value;
	const float lamp_falloff = lamp > 0.0f ? 1.0f / (lamp * lamp * 0.08f) : 0.0f; // half brightness at about 0.28 of the reach
	const float ambient = r_terrain_ambient.value;
	const int	ice = r_terrain_biome.value != 0.0f;

	// The engine's dynamic lights (rocket glow, explosions, muzzle flashes, flares).
	const dlight_t *lights[MAX_DLIGHTS];
	float			light_rgb[MAX_DLIGHTS][3];
	const int		num_lights = Terrain_GatherLights (lights, light_rgb);
	for (int i = 0; i < terrain_draw_count + terrain_ice_count; ++i)
	{
		terrain_draw_t *draw = i < terrain_draw_count ? &terrain_draws[i] : &terrain_ice_draws[i - terrain_draw_count];
		if (!draw->num_verts || R_CullBox ((float *)draw->mins, (float *)draw->maxs))
			continue;

		int near_lights[MAX_DLIGHTS], num_near = 0;
		for (int l = 0; l < num_lights; ++l)
		{
			float gap2 = 0.0f;
			for (int a = 0; a < 3; ++a)
			{
				const float o = lights[l]->origin[a];
				const float d = o < draw->mins[a] ? draw->mins[a] - o : o > draw->maxs[a] ? o - draw->maxs[a] : 0.0f;
				gap2 += d * d;
			}
			if (gap2 < lights[l]->radius * lights[l]->radius)
				near_lights[num_near++] = l;
		}

		if (Terrain_LitFresh (draw, 0, lamp, lights, (const float (*)[3])light_rgb, near_lights, num_near))
		{
			Terrain_DrawLit (cbx, draw, sizeof (basicvertex_t));
			continue;
		}
		basicvertex_t *out = (basicvertex_t *)Terrain_LitReserve (draw, draw->num_verts * sizeof (basicvertex_t));
		for (int k = 0; k < draw->num_verts; ++k)
		{
			const terrain_drawvert_t *v = &draw->verts[k];
			const float				  ao = 0.25f + 0.75f * (float)v->ao / 255.0f;
			// sky-ish hemisphere term so floors, walls and ceilings separate even without the lamp
			float light = ambient * (0.75f + 0.25f * v->normal[2]);
			float shine = 0.0f;
			if (lamp > 0.0f)
			{
				vec3_t to_eye;
				VectorSubtract (r_origin, v->pos, to_eye);
				const float dist2 = DotProduct (to_eye, to_eye);
				const float facing = DotProduct (to_eye, v->normal) / sqrtf (dist2 + 1.0f);
				if (facing > 0.0f)
				{
					const float reach = 1.0f / (1.0f + dist2 * lamp_falloff);
					light += r_terrain_lamp_strength.value * facing * reach;
					if (ice)
					{
						const float f4 = facing * facing * facing * facing;
						shine = 0.55f * f4 * f4 * f4 * reach; // tight glint where the ice faces the lamp
					}
				}
			}
			float rgb[3];
			VectorCopy (terrain_colors[ice][v->material], rgb);
			if (ice && v->material != TERRAIN_MAT_GINGER)
			{
				// snow settles on what faces up; shadowed ice goes deep blue instead of black
				const float snow = CLAMP (0.0f, ((float)v->up / 255.0f - 0.55f) * 3.0f, 1.0f);
				for (int c = 0; c < 3; ++c)
				{
					rgb[c] += (terrain_snow[c] - rgb[c]) * snow;
					rgb[c] = terrain_deep_ice[c] * (1.0f - ao) * (1.0f - snow) + rgb[c] * (snow + (1.0f - snow) * ao);
				}
				light = q_min (light, 1.0f);
			}
			else
				light = q_min (light * ao, 1.0f);
			float lit[3] = {light, light, light};
			for (int n = 0; n < num_near; ++n)
			{
				const dlight_t *dl = lights[near_lights[n]];
				vec3_t			to_light;
				VectorSubtract (dl->origin, v->pos, to_light);
				const float dist2 = DotProduct (to_light, to_light);
				if (dist2 >= dl->radius * dl->radius)
					continue;
				const float dist = sqrtf (dist2);
				float		fall = Terrain_DlightFall (dist, dl->radius);
				// ice passes some light through, so it wraps further round than rock does
				const float wrap = ice ? 0.45f : 0.1f;
				const float facing = (DotProduct (to_light, v->normal) / (dist + 1.0f) + wrap) / (1.0f + wrap);
				if (facing <= 0.0f)
					continue;
				fall *= facing * (ice ? 1.0f : ao);
				for (int c = 0; c < 3; ++c)
					lit[c] += light_rgb[near_lights[n]][c] * fall;
			}
			Terrain_ClampLight (lit);
			VectorCopy (v->pos, out[k].position);
			out[k].texcoord[0] = out[k].texcoord[1] = 0.0f;
			for (int c = 0; c < 3; ++c)
				out[k].color[c] = (byte)(q_min (rgb[c] * lit[c] + shine, 1.0f) * 255.0f);
			out[k].color[3] = 255;
		}
		Terrain_DrawLit (cbx, draw, sizeof (basicvertex_t));
	}
	R_EndDebugUtilsLabel (cbx);
}

/*
 * Textured styles. Same CPU lighting terms as above, but the vertex carries light only (the atlas
 * supplies the colour), at half scale so the shader can overbright it 2x like Quake's lightmaps.
 */
static void R_DrawTerrainTextured (cb_context_t *cbx)
{
	const terrain_style_t *st = R_TerrainStyle_Get ();
	if (!R_TerrainStyle_Bind (cbx))
		return;
	R_BeginDebugUtilsLabel (cbx, "terrain_tex");

	const qboolean polished = R_TerrainStyle_Current () == 1 && CL_CaveLabFinish () == 2;
	const float lamp = r_terrain_lamp.value * st->lamp_reach;
	const float lamp_falloff = lamp > 0.0f ? 1.0f / (lamp * lamp * 0.08f) : 0.0f;
	const float ambient = r_terrain_ambient.value;

	const dlight_t *lights[MAX_DLIGHTS];
	float			light_rgb[MAX_DLIGHTS][3];
	const int		num_lights = Terrain_GatherLights (lights, light_rgb);

	const double began = Sys_DoubleTime ();
	for (int i = 0; i < terrain_draw_count + terrain_ice_count; ++i)
	{
		terrain_draw_t *draw = i < terrain_draw_count ? &terrain_draws[i] : &terrain_ice_draws[i - terrain_draw_count];
		if (!draw->num_verts || R_CullBox ((float *)draw->mins, (float *)draw->maxs))
			continue;
		r_terrain_drawn_verts += draw->num_verts;
		int near_lights[MAX_DLIGHTS], num_near = 0;
		for (int l = 0; l < num_lights; ++l)
		{
			float gap2 = 0.0f;
			for (int a = 0; a < 3; ++a)
			{
				const float o = lights[l]->origin[a];
				const float d = o < draw->mins[a] ? draw->mins[a] - o : o > draw->maxs[a] ? o - draw->maxs[a] : 0.0f;
				gap2 += d * d;
			}
			if (gap2 < lights[l]->radius * lights[l]->radius)
				near_lights[num_near++] = l;
		}

		if (Terrain_LitFresh (draw, R_TerrainStyle_Current (), lamp, lights, (const float (*)[3])light_rgb, near_lights, num_near))
		{
			Terrain_DrawLit (cbx, draw, sizeof (terrain_gpuvert_t));
			continue;
		}
		r_terrain_relight_verts += draw->num_verts;
		terrain_gpuvert_t *out = (terrain_gpuvert_t *)Terrain_LitReserve (draw, draw->num_verts * sizeof (terrain_gpuvert_t));
		for (int k = 0; k < draw->num_verts; ++k)
		{
			const terrain_drawvert_t *v = &draw->verts[k];
			const float				  ao = (float)v->ao / 255.0f;
			const float				  hemi = ambient * (0.75f + 0.25f * v->normal[2]);
			float					  lit[3];
			for (int c = 0; c < 3; ++c)
				lit[c] = st->ambient[c] * hemi;
			float shine = 0.0f, spec = 0.0f;
			vec3_t view = {0};
			if (polished && num_near)
			{
				VectorSubtract (r_origin, v->pos, view);
				VectorScale (view, 1.f / sqrtf (DotProduct (view, view) + 1), view);
			}
			if (lamp > 0.0f)
			{
				vec3_t to_eye;
				VectorSubtract (r_origin, v->pos, to_eye);
				const float dist2 = DotProduct (to_eye, to_eye);
				const float facing = DotProduct (to_eye, v->normal) / sqrtf (dist2 + 1.0f);
				if (facing > 0.0f)
				{
					const float reach = 1.0f / (1.0f + dist2 * lamp_falloff);
					for (int c = 0; c < 3; ++c)
						lit[c] += st->lamp[c] * r_terrain_lamp_strength.value * facing * reach;
					const float f4 = facing * facing * facing * facing;
					shine = st->shine * f4 * f4 * f4 * reach;
					if (polished)
					{
						spec = shine;
						shine = 0;
					}
				}
			}
			const float occlusion = 0.3f + 0.7f * ao;
			for (int c = 0; c < 3; ++c)
				lit[c] = lit[c] * occlusion + st->shadow[c] * (1.0f - ao);
			for (int n = 0; n < num_near; ++n)
			{
				const dlight_t *dl = lights[near_lights[n]];
				vec3_t			to_light;
				VectorSubtract (dl->origin, v->pos, to_light);
				const float dist2 = DotProduct (to_light, to_light);
				if (dist2 >= dl->radius * dl->radius)
					continue;
				const float dist = sqrtf (dist2);
				float		fall = Terrain_DlightFall (dist, dl->radius);
				// A normalized half-vector gives the moving flare highlight.
				// Retain the warm diffuse term and wrap cool light onto grazing faces.
				if (polished)
				{
					const float inv = 1.f / (dist + 1);
					const float nl = DotProduct (to_light, v->normal) * inv;
					if (nl > 0)
					{
						vec3_t halfdir;
						VectorMA (view, inv, to_light, halfdir);
						float h = q_max (0.f, DotProduct (v->normal, halfdir)) / sqrtf (DotProduct (halfdir, halfdir) + .0001f);
						h *= h;
						h *= h;
						h *= h;
						const float *rgb = light_rgb[near_lights[n]];
						spec += fall * h * h * h * nl * q_max (rgb[0], q_max (rgb[1], rgb[2]));
					}
				}
				const float wrap = 0.45f; // ice passes some light through
				const float facing = (DotProduct (to_light, v->normal) / (dist + 1.0f) + wrap) / (1.0f + wrap);
				if (facing <= 0.0f)
					continue;
				fall *= facing;
				for (int c = 0; c < 3; ++c)
					lit[c] += light_rgb[near_lights[n]][c] * fall;
			}
			Terrain_ClampLight (lit);
			float snow = CLAMP (0.0f, ((float)v->up / 255.0f - st->snow_from) * 3.0f, 1.0f);
			if (v->material == TERRAIN_MAT_DIRT)
				snow = q_min (snow + st->strata_snow, 1.0f); // packed-snow strata show on the walls too
			else if (v->material == TERRAIN_MAT_FILL)
				snow = 1.0f;
			else if (v->material == TERRAIN_MAT_GINGER)
				snow = 0.0f; // fresh from the gun
			else if (v->material == TERRAIN_MAT_BASALT || v->material == TERRAIN_MAT_CREVASSE || v->material == TERRAIN_MAT_AGARTHA)
				snow *= v->normal[2] > 0.62f ? 0.45f : 0.15f; // steep faces stay bare; frost rests on ledges only
			if (v->material != TERRAIN_MAT_GINGER && (terrain->plan || v->material != TERRAIN_MAT_BASALT))
				if (v->normal[2] > 0.22f && v->normal[2] < 0.92f) // snow drifts into floor-to-wall creases and round rock feet
					snow = CLAMP (0.0f, snow + (1.0f - ao) * 0.58f * (v->normal[2] - 0.18f) / 0.74f, 1.0f);
			VectorCopy (v->pos, out[k].pos);
			for (int c = 0; c < 3; ++c)
				out[k].light[c] = (byte)(CLAMP (0.0f, (lit[c] + shine) * 0.5f, 1.0f) * 255.0f);
			out[k].light[3] = (byte)(snow * 255.0f);
			out[k].params[0] = v->axis;
			// In the lab the authored masonry reuses the fill slot. Give only its
			// textured draw a distinct atlas treatment.
			out[k].params[1] = (terrain->plan && v->material == TERRAIN_MAT_FILL) ? 15 : v->material;
			out[k].params[2] = 0;
			out[k].params[3] = polished ? (byte)(255 * CLAMP (0.f, spec, 1.f)) : v->ao;
		}
		Terrain_DrawLit (cbx, draw, sizeof (terrain_gpuvert_t));
	}
	r_terrain_relight_spent += (Sys_DoubleTime () - began) * 1000.0;
	R_TerrainProps_Draw (cbx);
	R_TerrainLava_Draw (cbx);
	R_EndDebugUtilsLabel (cbx);
}
