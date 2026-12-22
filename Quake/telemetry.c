/*
 * Playtest telemetry: what happened in a session, written as it happens so agents can read it
 * afterwards (docs/telemetry.md). Engine side only: it reads edict fields, the progs' function names
 * and a few hooks, and changes nothing in the game.
 *
 * Server: one MCAP file per map, <gamedir>/sessions/<stamp>/server-<map>-<seed>.mcap, topics
 *   /server/players   every telemetry tick: each player's position, view, health, armour, ammo, weapon,
 *                     workshop tool, grapple, ping and movement queue depth
 *   /server/monsters  every telemetry tick: the monsters that changed since the last tick, all of them
 *                     once a second ("full")
 *   /server/events    shots, damage, pickups, deaths, respawns, the director's records, monsters stuck in
 *                     view, movement queue overflows, slow frames, terrain ops, hub moves, bookmarks
 *   /server/perf      once a second: frame time and its split, queue depth per client, director state
 * Client: one file per connection, <gamedir>/sessions/<stamp>/client-<name>.mcap, topics /client/perf,
 * /client/audio and /client/events. With tel_demo 1 the client also records a demo per map there.
 *
 * Log time is wall-clock nanoseconds (so a server's and a client's files line up); every payload also
 * carries "t", the game clock in seconds.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"
#include "telemetry.h"
#include "telemetry_mcap.h"
#include "sv_hub.h"
#include "sv_mission.h"
#include <time.h>
#include <ctype.h>
#include "arch_def.h"
#include "net_sys.h"
#include "net_defs.h"
#include <stdarg.h>
#ifdef USE_STEAMAUDIO
#include "snd_spatial.h"
#endif

/* MSVC: sys/stat.h declares fstat(); this file has a static struct of that name. */
#ifdef _MSC_VER
#define fstat telemetry_frame_stat
#endif

static cvar_t tel_record = {"tel_record", "-1", CVAR_NONE}; // -1 auto (dedicated server; client of a remote server), 0 off, 1 on
static cvar_t tel_rate = {"tel_rate", "20", CVAR_NONE};		// per-tick topics, Hz (0 = every server frame)
static cvar_t tel_session = {"tel_session", "", CVAR_NONE}; // the session folder's name; empty picks one per process
static cvar_t tel_mesh = {"tel_mesh", "1", CVAR_NONE};		// export the level mesh at map start (2 also at map end)
static cvar_t tel_demo = {"tel_demo", "0", CVAR_NONE};		// client: record a demo per map into the session folder
static cvar_t tel_slowframe = {"tel_slowframe", "50", CVAR_NONE}; // server frames at least this long (ms) are events
static cvar_t tel_hitch = {"tel_hitch", "100", CVAR_NONE};		 // client frames at least this long (ms) are events
static cvar_t tel_stuck = {"tel_stuck", "6", CVAR_NONE};		 // seconds without progress, awake and in sight, for stuck_visible
static cvar_t tel_bind = {"tel_bind", "1", CVAR_ARCHIVE};		 // bind F7 to bookmark when F7 is free

/* ---------------------------------------------------------------------------------------------
 * Clock, folders, JSON
 * ------------------------------------------------------------------------------------------ */

extern cvar_t	host_framerate;
static double	tel_wall0, tel_mono0;
static char		tel_stamp[64];
static char		tel_stamp_used[64];

static uint64_t Tel_NowNs (void)
{
	if (!tel_wall0)
	{
		tel_wall0 = (double)time (NULL);
		tel_mono0 = Sys_DoubleTime ();
	}
	return (uint64_t)((tel_wall0 + (Sys_DoubleTime () - tel_mono0)) * 1e9);
}

static void Tel_Sanitize (char *out, size_t size, const char *in)
{
	size_t n = 0;
	for (; in && *in && n + 1 < size; ++in)
	{
		const char c = (char)(*in & 0x7f);
		out[n++] = (isalnum ((unsigned char)c) || c == '-' || c == '_' || c == '.') ? c : '_';
	}
	out[n] = 0;
	if (!n)
		q_strlcpy (out, "x", size);
}

// <gamedir>/sessions/<stamp>, made if missing; the relative form (from the gamedir) in rel when asked
static const char *Tel_SessionDir (char *rel, size_t relsize)
{
	static char path[MAX_OSPATH];
	if (tel_session.string[0])
		Tel_Sanitize (tel_stamp, sizeof (tel_stamp), tel_session.string);
	else if (!tel_stamp_used[0])
	{
		const time_t now = time (NULL);
		struct tm	*tmv = localtime (&now);
		if (!tmv || !strftime (tel_stamp, sizeof (tel_stamp), "%Y%m%d-%H%M%S", tmv))
			q_strlcpy (tel_stamp, "session", sizeof (tel_stamp));
	}
	q_strlcpy (tel_stamp_used, tel_stamp, sizeof (tel_stamp_used));
	q_snprintf (path, sizeof (path), "%s/sessions", com_gamedir);
	Sys_mkdir (path);
	q_snprintf (path, sizeof (path), "%s/sessions/%s", com_gamedir, tel_stamp);
	Sys_mkdir (path);
	if (rel)
		q_snprintf (rel, relsize, "sessions/%s", tel_stamp);
	return path;
}

// a path in the session folder that does not exist yet: base.ext, base-2.ext, ...
static void Tel_FreshPath (char *out, size_t size, const char *dir, const char *base, const char *ext)
{
	q_snprintf (out, size, "%s/%s.%s", dir, base, ext);
	for (int i = 2; i < 1000; ++i)
	{
		FILE *f = fopen (out, "rb");
		if (!f)
			return;
		fclose (f);
		q_snprintf (out, size, "%s/%s-%d.%s", dir, base, i, ext);
	}
}

static void TJ_Reserve (tel_json_t *j, int more)
{
	if (j->len + more + 1 <= j->cap)
		return;
	int cap = j->cap ? j->cap : 4096;
	while (cap < j->len + more + 1)
		cap *= 2;
	j->b = (char *)realloc (j->b, cap);
	j->cap = cap;
}

void TJ_Add (tel_json_t *j, const char *fmt, ...)
{
	for (int pass = 0; pass < 2; ++pass)
	{
		va_list args;
		va_start (args, fmt);
		TJ_Reserve (j, 64);
		const int n = q_vsnprintf (j->b + j->len, j->cap - j->len, fmt, args);
		va_end (args);
		if (n < 0)
			return;
		if (j->len + n < j->cap)
		{
			j->len += n;
			return;
		}
		TJ_Reserve (j, n + 1);
	}
}

static void TJ_Begin (tel_json_t *j, const char *type, double t)
{
	j->len = 0;
	TJ_Reserve (j, 64);
	j->b[0] = 0;
	TJ_Add (j, "{\"type\":\"%s\",\"t\":%.3f", type, t);
}

static void TJ_RawStr (tel_json_t *j, const char *value)
{
	TJ_Reserve (j, (int)strlen (value) * 2 + 4);
	j->b[j->len++] = '"';
	for (const char *c = value; *c; ++c)
	{
		const char ch = (char)(*c & 0x7f); // Quake's coloured characters as plain ones
		if (ch == '"' || ch == '\\')
		{
			j->b[j->len++] = '\\';
			j->b[j->len++] = ch;
		}
		else if (ch == '\n')
		{
			j->b[j->len++] = '\\';
			j->b[j->len++] = 'n';
		}
		else if ((unsigned char)ch >= 32 && ch != 127)
			j->b[j->len++] = ch;
	}
	j->b[j->len++] = '"';
	j->b[j->len] = 0;
}

void TJ_Str (tel_json_t *j, const char *key, const char *value)
{
	TJ_Add (j, ",\"%s\":", key);
	if (!value)
		TJ_Add (j, "null");
	else
		TJ_RawStr (j, value);
}

void TJ_Int (tel_json_t *j, const char *key, long value)
{
	TJ_Add (j, ",\"%s\":%ld", key, value);
}

void TJ_Num (tel_json_t *j, const char *key, double value, int digits)
{
	if (!isfinite (value))
		TJ_Add (j, ",\"%s\":null", key);
	else
		TJ_Add (j, ",\"%s\":%.*f", key, digits, value);
}

void TJ_Vec (tel_json_t *j, const char *key, const float v[3], int digits)
{
	TJ_Add (j, ",\"%s\":[%.*f,%.*f,%.*f]", key, digits, isfinite (v[0]) ? v[0] : 0.0f, digits, isfinite (v[1]) ? v[1] : 0.0f, digits,
		isfinite (v[2]) ? v[2] : 0.0f);
}

static void TJ_Close (tel_json_t *j)
{
	TJ_Add (j, "}");
}

/* ---------------------------------------------------------------------------------------------
 * Names
 * ------------------------------------------------------------------------------------------ */

static const char *WeaponName (int weapon)
{
	switch (weapon)
	{
	case IT_AXE:
		return "axe";
	case IT_SHOTGUN:
		return "shotgun";
	case IT_SUPER_SHOTGUN:
		return "super_shotgun";
	case IT_NAILGUN:
		return "nailgun";
	case IT_SUPER_NAILGUN:
		return "super_nailgun";
	case IT_GRENADE_LAUNCHER:
		return "grenade_launcher";
	case IT_ROCKET_LAUNCHER:
		return "rocket_launcher";
	case IT_LIGHTNING:
		return "lightning";
	case 0:
		return "none";
	}
	static char other[24];
	q_snprintf (other, sizeof (other), "weapon_%d", weapon);
	return other;
}

static const char *const ammo_names[4] = {"shells", "nails", "rockets", "cells"};

static void AmmoOf (const edict_t *ent, float out[4])
{
	out[0] = ent->v.ammo_shells;
	out[1] = ent->v.ammo_nails;
	out[2] = ent->v.ammo_rockets;
	out[3] = ent->v.ammo_cells;
}

static const char *ClassOf (const edict_t *ent)
{
	const char *kind = SV_Director_MonsterKind (ent);
	if (kind)
		return kind;
	kind = SV_Enemies_KindName (ent);
	if (kind)
		return kind;
	return ent->v.classname ? PR_GetString (ent->v.classname) : "";
}

static const char *FuncName (func_t f)
{
	if (f <= 0 || !qcvm->progs || f >= qcvm->progs->numfunctions)
		return "";
	return PR_GetString (qcvm->functions[f].s_name);
}

static const char *ModelName (const edict_t *ent)
{
	return ent->v.model ? PR_GetString (ent->v.model) : "";
}

// the edict whose doing a hit is: the inflictor, or the owner of a missile (a few hops)
static edict_t *Responsible (edict_t *a)
{
	for (int hop = 0; hop < 3 && a && a != qcvm->edicts; ++hop)
	{
		if ((int)a->v.flags & (FL_MONSTER | FL_CLIENT))
			break;
		edict_t *owner = PROG_TO_EDICT (a->v.owner);
		if (owner == qcvm->edicts || owner->free)
			break;
		a = owner;
	}
	return a;
}

static int SlotOf (const edict_t *ent)
{
	const int n = NUM_FOR_EDICT ((edict_t *)ent);
	return (n >= 1 && n <= svs.maxclients) ? n - 1 : -1;
}

// the workshop tool a player holds (its view model) and that tool's ammunition; NULL for a weapon
static const char *ToolOf (int slot, float *ammo)
{
	int	  model = 0;
	float frame = 0;
	*ammo = 0;
	if (!SV_Workshop_ViewModel (&svs.clients[slot], &model, &frame, ammo) || model <= 0 || model >= MAX_MODELS || !sv.model_precache[model])
		return NULL;
	const char *name = sv.model_precache[model], *slash = strrchr (name, '/');
	static char tool[48];
	q_strlcpy (tool, slash ? slash + 1 : name, sizeof (tool));
	char *dot = strrchr (tool, '.');
	if (dot)
		*dot = 0;
	return tool;
}

/* ---------------------------------------------------------------------------------------------
 * Server state
 * ------------------------------------------------------------------------------------------ */

typedef struct
{
	edict_t *ent;
	qboolean known, dead_logged, stuck_logged, ever_awake;
	float	 health, max_health;
	vec3_t	 anchor;
	double	 anchor_t, dead_t;
	double	 vis_t;
	byte	 vis, fov;
	int		 last_slot; // the player who last hurt it, -1
	char	 last_by[32], last_weapon[24];
	double	 last_hit_t;
	// what the last /server/monsters message said
	vec3_t	 sent_o;
	float	 sent_h;
	int		 sent_en, sent_th;
	byte	 sent_vis, listed;
} tmon_t;

typedef struct
{
	edict_t *ent;
	qboolean known, alive;
	float	 ammo[4], tool_ammo;
	char	 tool[48];
	char	 last_by[32], last_inflictor[32], last_weapon[24];
	int		 last_slot;
	double	 last_hit_t;
	// one second of queue figures
	int		 q_max, q_msec_max, overflows, discards, discards_reported;
} tplayer_t;

static struct
{
	mcap_writer_t *w;
	char		   path[MAX_OSPATH];
	uint16_t	   ch_players, ch_monsters, ch_events, ch_perf;
	double		   next_tick, next_full, next_second, last_flush;
	int			   map_items_cap;
	byte		  *map_item; // edicts that were pickups when the map started
	int			   ops_seen;
	int			   bookmarks;
	// one second of frames
	int	   frames;
	double sum[5], max_total, tel_sum, tel_max;
	double last_frame_ms;
	// touch in progress
	edict_t *touch_ent, *touch_by;
	float	 touch_health, touch_armor, touch_ammo[4];
	int		 touch_items;
	char	 touch_class[48], touch_model[64];
	int		 touch_num;
	qboolean touch_map, touch_drop;
	tel_json_t ev, tick;
} svt;

static tmon_t  *tmons;
static int		tmons_cap;
static tplayer_t tpl[MAX_SCOREBOARD];

int Tel_SvActive (void)
{
	return svt.w != NULL;
}

static qboolean Tel_SvWanted (void)
{
	if (tel_record.value > 0)
		return true;
	if (tel_record.value < 0)
		return isDedicated;
	return false;
}

static int OpCount (void)
{
	const terrain_op_t *ops;
	return terrain_active ? SV_Terrain_OpLog (&ops) : 0;
}

static double SvTime (void)
{
	return sv.active ? sv.qcvm.time : 0.0; // also from console commands, which run outside the VM
}

// the server's VM for code that may run from a console command (no VM) or the client's
static qcvm_t *SvEnter (void)
{
	qcvm_t *old = qcvm;
	if (old != &sv.qcvm)
	{
		if (old)
			PR_SwitchQCVM (NULL);
		PR_SwitchQCVM (&sv.qcvm);
	}
	return old;
}

static void SvLeave (qcvm_t *old)
{
	if (old != &sv.qcvm)
	{
		PR_SwitchQCVM (NULL);
		if (old)
			PR_SwitchQCVM (old);
	}
}

static const char *ServerState (void)
{
	if (!sv.active)
		return "inactive";
	if (sv.state != ss_active)
		return "loading";
	if (SV_Terrain_KarstComplete ())
		return "results";
	if (sv.paused)
		return "paused";
	if (sv.loadgame)
		return "loadgame";
	return "active";
}

static void SvWrite (uint16_t ch, tel_json_t *j)
{
	if (svt.w && j->len)
		Mcap_Message (svt.w, ch, Tel_NowNs (), j->b, j->len);
}

tel_json_t *Tel_SvEventBegin (const char *type)
{
	if (!svt.w)
		return NULL;
	TJ_Begin (&svt.ev, type, SvTime ());
	return &svt.ev;
}

void Tel_SvEventEnd (tel_json_t *j)
{
	if (!j || !svt.w)
		return;
	TJ_Close (j);
	SvWrite (svt.ch_events, j);
}

void Tel_SvDirectorRecord (const char *json)
{
	if (!svt.w || !json || json[0] != '{')
		return;
	tel_json_t *j = Tel_SvEventBegin ("director");
	TJ_Add (j, ",\"rec\":%s}", json); // the jsonl record itself, closed
	Tel_SvEventEnd (j);
}

/* ---------------------------------------------------------------------------------------------
 * Mesh export: the level as binary glTF (GLB) in Quake coordinates (Z up, units), for convert.py
 * ------------------------------------------------------------------------------------------ */

typedef struct
{
	float	*pos, *nrm;
	byte	*col;
	uint32_t *idx;
	int		 nv, ni, cap_v, cap_i;
} tmesh_t;

static void TMesh_Reserve (tmesh_t *m, int nv, int ni)
{
	if (m->nv + nv > m->cap_v)
	{
		m->cap_v = q_max (m->cap_v * 2, m->nv + nv + 4096);
		m->pos = (float *)realloc (m->pos, sizeof (float) * 3 * m->cap_v);
		m->nrm = (float *)realloc (m->nrm, sizeof (float) * 3 * m->cap_v);
		m->col = (byte *)realloc (m->col, 4 * m->cap_v);
	}
	if (m->ni + ni > m->cap_i)
	{
		m->cap_i = q_max (m->cap_i * 2, m->ni + ni + 8192);
		m->idx = (uint32_t *)realloc (m->idx, sizeof (uint32_t) * m->cap_i);
	}
}

static void TMesh_Free (tmesh_t *m)
{
	free (m->pos);
	free (m->nrm);
	free (m->col);
	free (m->idx);
	memset (m, 0, sizeof (*m));
}

static void PutLE32 (FILE *f, uint32_t v)
{
	byte b[4] = {(byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24)};
	fwrite (b, 1, 4, f);
}

static qboolean TMesh_WriteGLB (const tmesh_t *m, const char *path)
{
	if (!m->nv || !m->ni)
		return false;
	float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
	for (int i = 0; i < m->nv; ++i)
		for (int a = 0; a < 3; ++a)
		{
			lo[a] = q_min (lo[a], m->pos[i * 3 + a]);
			hi[a] = q_max (hi[a], m->pos[i * 3 + a]);
		}
	const uint32_t pos_bytes = (uint32_t)m->nv * 12, nrm_bytes = pos_bytes, col_bytes = (uint32_t)m->nv * 4, idx_bytes = (uint32_t)m->ni * 4;
	const uint32_t bin = pos_bytes + nrm_bytes + col_bytes + idx_bytes;
	char json[2048];
	int	 n = q_snprintf (json, sizeof (json),
		 "{\"asset\":{\"version\":\"2.0\",\"generator\":\"vkQuake telemetry (Quake units, Z up)\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
		 "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"COLOR_0\":2},\"indices\":3}]}],"
		 "\"buffers\":[{\"byteLength\":%u}],\"bufferViews\":["
		 "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":%u,\"target\":34962},"
		 "{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u,\"target\":34962},"
		 "{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u,\"target\":34962},"
		 "{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u,\"target\":34963}],"
		 "\"accessors\":["
		 "{\"bufferView\":0,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\",\"min\":[%g,%g,%g],\"max\":[%g,%g,%g]},"
		 "{\"bufferView\":1,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\"},"
		 "{\"bufferView\":2,\"componentType\":5121,\"normalized\":true,\"count\":%d,\"type\":\"VEC4\"},"
		 "{\"bufferView\":3,\"componentType\":5125,\"count\":%d,\"type\":\"SCALAR\"}]}",
		 bin, pos_bytes, pos_bytes, nrm_bytes, pos_bytes + nrm_bytes, col_bytes, pos_bytes + nrm_bytes + col_bytes, idx_bytes, m->nv, lo[0], lo[1],
		 lo[2], hi[0], hi[1], hi[2], m->nv, m->nv, m->ni);
	while (n % 4)
		json[n++] = ' ';
	json[n] = 0;
	FILE *f = fopen (path, "wb");
	if (!f)
		return false;
	PutLE32 (f, 0x46546C67); // glTF
	PutLE32 (f, 2);
	PutLE32 (f, 12 + 8 + n + 8 + bin);
	PutLE32 (f, n);
	PutLE32 (f, 0x4E4F534A); // JSON
	fwrite (json, 1, n, f);
	PutLE32 (f, bin);
	PutLE32 (f, 0x004E4942); // BIN
	fwrite (m->pos, 1, pos_bytes, f);
	fwrite (m->nrm, 1, nrm_bytes, f);
	fwrite (m->col, 1, col_bytes, f);
	fwrite (m->idx, 1, idx_bytes, f);
	fclose (f);
	return true;
}

static void Tel_TerrainMesh (tmesh_t *out)
{
	const terrain_t *t = terrain_active;
	static const byte colors[TERRAIN_MAT_COUNT][3] = {{128, 132, 140}, {112, 88, 64}, {220, 180, 60}, {150, 160, 180}, {190, 120, 60}, {36, 42, 50}, {40, 140, 184}, {42, 52, 74}, {128, 174, 204}};
	terrain_mesh_t	  mesh;
	memset (&mesh, 0, sizeof (mesh));
	for (int cz = 0; cz < t->size[2]; ++cz)
		for (int cy = 0; cy < t->size[1]; ++cy)
			for (int cx = 0; cx < t->size[0]; ++cx)
			{
				mesh.num_verts = mesh.num_indices = 0;
				Terrain_MeshChunk (t, cx, cy, cz, &mesh);
				if (!mesh.num_indices)
					continue;
				TMesh_Reserve (out, mesh.num_verts, mesh.num_indices);
				for (int i = 0; i < mesh.num_verts; ++i)
				{
					const terrain_vertex_t *v = &mesh.verts[i];
					const int				k = out->nv + i;
					VectorCopy (v->pos, out->pos + k * 3);
					VectorCopy (v->normal, out->nrm + k * 3);
					const byte *c = colors[v->material < TERRAIN_MAT_COUNT ? v->material : 0];
					const float shade = 0.45f + 0.55f * v->ao / 255.0f;
					for (int a = 0; a < 3; ++a)
						out->col[k * 4 + a] = (byte)(c[a] * shade);
					out->col[k * 4 + 3] = 255;
				}
				for (int i = 0; i < mesh.num_indices; ++i)
					out->idx[out->ni + i] = mesh.indices[i] + (uint32_t)out->nv;
				out->nv += mesh.num_verts;
				out->ni += mesh.num_indices;
			}
	Terrain_MeshFree (&mesh);
}

static void Tel_BspMesh (tmesh_t *out)
{
	qmodel_t *mod = qcvm->worldmodel;
	if (!mod || !mod->surfaces)
		return;
	for (int s = 0; s < mod->nummodelsurfaces; ++s)
	{
		const msurface_t *surf = &mod->surfaces[mod->firstmodelsurface + s];
		if (surf->numedges < 3 || (surf->flags & SURF_DRAWSKY))
			continue;
		const int first = out->nv;
		TMesh_Reserve (out, surf->numedges, (surf->numedges - 2) * 3);
		vec3_t n;
		VectorCopy (surf->plane->normal, n);
		if (surf->flags & SURF_PLANEBACK)
			VectorScale (n, -1.0f, n);
		int got = 0;
		for (int e = 0; e < surf->numedges; ++e)
		{
			vec3_t p;
			if (!Mod_SurfaceVertexPosition (mod, surf, e, p))
				break;
			VectorCopy (p, out->pos + (first + got) * 3);
			VectorCopy (n, out->nrm + (first + got) * 3);
			const byte g = (byte)(150 + 60 * fabsf (n[2]));
			out->col[(first + got) * 4 + 0] = g;
			out->col[(first + got) * 4 + 1] = g;
			out->col[(first + got) * 4 + 2] = (byte)(g * 0.9f);
			out->col[(first + got) * 4 + 3] = 255;
			++got;
		}
		if (got < 3)
			continue;
		for (int i = 1; i + 1 < got; ++i)
		{
			out->idx[out->ni++] = first;
			out->idx[out->ni++] = first + i;
			out->idx[out->ni++] = first + i + 1;
		}
		out->nv += got;
	}
}

// Writes <map>-cave[-end].glb (the terrain) or <map>-bsp.glb (the world brushes) beside the server's MCAP.
static void Tel_ExportMesh (const char *suffix)
{
	if (!sv.active || !qcvm->worldmodel)
		return;
	const double t0 = Sys_DoubleTime ();
	char		 dir[MAX_OSPATH], base[96], path[MAX_OSPATH], map[64];
	q_strlcpy (dir, svt.w ? svt.path : Tel_SessionDir (NULL, 0), sizeof (dir));
	if (svt.w)
	{
		char *slash = strrchr (dir, '/');
		if (slash)
			*slash = 0;
	}
	Tel_Sanitize (map, sizeof (map), sv.name);
	tmesh_t m;
	memset (&m, 0, sizeof (m));
	const char *what;
	if (terrain_active)
	{
		Tel_TerrainMesh (&m);
		q_snprintf (base, sizeof (base), "%s-%u-cave%s", map, terrain_active->seed, suffix);
		what = "terrain";
	}
	else
	{
		Tel_BspMesh (&m);
		q_snprintf (base, sizeof (base), "%s-bsp%s", map, suffix);
		what = "bsp";
	}
	q_snprintf (path, sizeof (path), "%s/%s.glb", dir, base);
	const qboolean ok = TMesh_WriteGLB (&m, path);
	const double ms = (Sys_DoubleTime () - t0) * 1000.0;
	Con_DPrintf ("telemetry: %s mesh %d triangles in %.0f ms -> %s\n", what, m.ni / 3, ms, ok ? path : "(not written)");
	tel_json_t *j = Tel_SvEventBegin ("mesh_export");
	if (j)
	{
		TJ_Str (j, "what", what);
		TJ_Str (j, "file", ok ? COM_SkipPath (path) : NULL);
		TJ_Int (j, "triangles", m.ni / 3);
		TJ_Int (j, "vertices", m.nv);
		TJ_Int (j, "terrain_ops", terrain_active ? OpCount () : 0);
		TJ_Num (j, "ms", ms, 1);
		Tel_SvEventEnd (j);
	}
	TMesh_Free (&m);
}

static void Tel_Mesh_f (void)
{
	if (!sv.active)
		return;
	qcvm_t *old = SvEnter ();
	Tel_ExportMesh ("-now");
	SvLeave (old);
}

/* ---------------------------------------------------------------------------------------------
 * Server: open and close
 * ------------------------------------------------------------------------------------------ */

static const char schema_players[] =
	"{\"type\":\"object\",\"description\":\"one telemetry tick: every spawned player\",\"properties\":{\"t\":{\"type\":\"number\"},"
	"\"p\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"s\":{\"description\":\"slot\"},\"n\":{\"description\":\"name\"},"
	"\"o\":{\"description\":\"origin\"},\"a\":{\"description\":\"view angles\"},\"v\":{\"description\":\"velocity\"},\"h\":{\"description\":\"health\"},"
	"\"ar\":{\"description\":\"armour\"},\"am\":{\"description\":\"shells nails rockets cells\"},\"w\":{\"description\":\"weapon\"},"
	"\"tool\":{\"description\":\"workshop tool or null\"},\"alive\":{},\"hook\":{\"description\":\"0 none, 1 flying, 2 holding\"},"
	"\"ping\":{\"description\":\"ms\"},\"q\":{\"description\":\"private movement queue depth\"}}}}}}";
static const char schema_monsters[] =
	"{\"type\":\"object\",\"description\":\"one telemetry tick: monsters that changed since the last tick (all of them when full is true); gone lists "
	"edicts no longer tracked\",\"properties\":{\"t\":{\"type\":\"number\"},\"full\":{\"type\":\"boolean\"},\"gone\":{\"type\":\"array\"},"
	"\"m\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"e\":{\"description\":\"edict\"},\"c\":{\"description\":\"class\"},"
	"\"dir\":{\"description\":\"1 spawned by the director, 0 roster\"},\"o\":{},\"yaw\":{},\"h\":{\"description\":\"health\"},\"en\":{\"description\":\"enemy edict, 0 none\"},"
	"\"th\":{\"description\":\"think function (AI state)\"},\"np\":{\"description\":\"seconds awake without progress\"},\"sf\":{\"description\":\"engine walker stuck seconds\"},"
	"\"vis\":{\"description\":\"a player has line of sight\"},\"fov\":{\"description\":\"in a player's view cone\"}}}}}}";
static const char schema_events[] =
	"{\"type\":\"object\",\"description\":\"one event; type names it (shot, damage, pickup, death, player_death, respawn, director, stuck_visible, queue_overflow, "
	"queue_discard, slow_frame, terrain_ops, hub, bookmark, map_start, map_end, join, leave, mesh_export)\",\"properties\":{\"type\":{\"type\":\"string\"},\"t\":{\"type\":\"number\"}}}";
static const char schema_perf[] =
	"{\"type\":\"object\",\"description\":\"once a second: server frame times (ms) and their split, telemetry cost, per-client movement queue, director "
	"state\",\"properties\":{\"t\":{\"type\":\"number\"},\"frames\":{},\"mean\":{},\"max\":{},\"clients_ms\":{},\"physics_ms\":{},\"finish_ms\":{},"
	"\"send_ms\":{},\"tel_ms\":{},\"edicts\":{},\"cl\":{\"type\":\"array\"},\"dir\":{\"type\":\"object\"}}}";

void Tel_SvMapEnd (const char *why)
{
	if (!svt.w)
		return;
	qcvm_t *old = SvEnter ();
	if (tel_mesh.value >= 2 && sv.active)
		Tel_ExportMesh ("-end");
	tel_json_t *j = Tel_SvEventBegin ("map_end");
	TJ_Str (j, "why", why);
	TJ_Str (j, "map", sv.name);
	TJ_Int (j, "terrain_ops", terrain_active ? OpCount () : 0);
	TJ_Int (j, "kills", sv.active ? (long)pr_global_struct->killed_monsters : 0);
	TJ_Int (j, "total_monsters", sv.active ? (long)pr_global_struct->total_monsters : 0);
	Tel_SvEventEnd (j);
	Con_DPrintf ("telemetry: %llu messages, %llu bytes in %s\n", (unsigned long long)svt.w->messages, (unsigned long long)svt.w->bytes, svt.path);
	Mcap_Close (svt.w);
	svt.w = NULL;
	free (svt.map_item);
	svt.map_item = NULL;
	svt.map_items_cap = 0;
	SvLeave (old);
}

void Tel_SvMapStart (void)
{
	Tel_SvMapEnd ("map_change");
	memset (tpl, 0, sizeof (tpl));
	free (tmons);
	tmons = NULL;
	tmons_cap = 0;
	if (!Tel_SvWanted () || !sv.active)
		return;
	qcvm_t *old = SvEnter ();
	char map[64], base[128];
	const char *dir = Tel_SessionDir (NULL, 0);
	Tel_Sanitize (map, sizeof (map), sv.name);
	q_snprintf (base, sizeof (base), "server-%s-%u", map, terrain_active ? terrain_active->seed : 0u);
	Tel_FreshPath (svt.path, sizeof (svt.path), dir, base, "mcap");
	svt.w = Mcap_Open (svt.path, "", "vkQuake " VKQUAKE_VER_STRING " telemetry");
	if (!svt.w)
	{
		Con_Printf ("telemetry: cannot write %s\n", svt.path);
		SvLeave (old);
		return;
	}
	svt.ch_players = Mcap_AddChannel (svt.w, "/server/players", "utw.Players", schema_players);
	svt.ch_monsters = Mcap_AddChannel (svt.w, "/server/monsters", "utw.Monsters", schema_monsters);
	svt.ch_events = Mcap_AddChannel (svt.w, "/server/events", "utw.Event", schema_events);
	svt.ch_perf = Mcap_AddChannel (svt.w, "/server/perf", "utw.ServerPerf", schema_perf);
	char seed[16], skillv[16], rate[16], maxcl[16], coopv[16], wall[32], recipe[16], hostfr[16];
	q_snprintf (seed, sizeof (seed), "%u", terrain_active ? terrain_active->seed : 0u);
	q_snprintf (skillv, sizeof (skillv), "%g", skill.value);
	q_snprintf (rate, sizeof (rate), "%g", tel_rate.value);
	q_snprintf (maxcl, sizeof (maxcl), "%d", svs.maxclients);
	q_snprintf (coopv, sizeof (coopv), "%g", coop.value);
	q_snprintf (recipe, sizeof (recipe), "%d", SV_Terrain_KarstState (NULL, NULL, NULL));
	q_snprintf (hostfr, sizeof (hostfr), "%g", host_framerate.value);
	q_snprintf (wall, sizeof (wall), "%llu", (unsigned long long)Tel_NowNs ());
	const char *keys[] = {"engine", "map", "seed", "recipe", "skill", "coop", "maxclients", "tel_rate", "host_framerate", "dedicated", "session", "start_ns"};
	const char *vals[] = {"vkQuake " VKQUAKE_VER_STRING " (Under the Workshop)", sv.name, seed, recipe, skillv, coopv, maxcl, rate, hostfr, isDedicated ? "1" : "0",
		tel_stamp_used, wall};
	Mcap_Metadata (svt.w, "session", keys, vals, (int)(sizeof (keys) / sizeof (*keys)));
	svt.next_tick = svt.next_full = svt.next_second = 0;
	svt.last_flush = Sys_DoubleTime ();
	svt.ops_seen = terrain_active ? OpCount () : 0;
	svt.frames = 0;
	memset (svt.sum, 0, sizeof (svt.sum));
	svt.max_total = svt.tel_sum = svt.tel_max = 0;
	// the pickups that exist now are the map's own
	svt.map_items_cap = qcvm->max_edicts;
	svt.map_item = (byte *)calloc (svt.map_items_cap, 1);
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts && e < svt.map_items_cap; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		// (not by solid: the progs' items turn into triggers a moment after the map starts, in PlaceItem)
		if (!ed->free && ed->v.classname &&
			(!strncmp (PR_GetString (ed->v.classname), "item_", 5) || !strncmp (PR_GetString (ed->v.classname), "weapon_", 7)))
			svt.map_item[e] = 1;
	}
	tel_json_t *j = Tel_SvEventBegin ("map_start");
	TJ_Str (j, "map", sv.name);
	TJ_Int (j, "seed", terrain_active ? (long)terrain_active->seed : 0);
	TJ_Int (j, "recipe", SV_Terrain_KarstState (NULL, NULL, NULL));
	TJ_Int (j, "hub_run", SV_Hub_RunActive ());
	TJ_Str (j, "mission", SV_Mission_Name ());
	TJ_Int (j, "total_monsters", (long)pr_global_struct->total_monsters);
	TJ_Str (j, "file", COM_SkipPath (svt.path));
	Tel_SvEventEnd (j);
	Con_Printf ("telemetry: recording %s\n", svt.path);
	if (tel_mesh.value >= 1)
		Tel_ExportMesh ("");
	Mcap_Flush (svt.w);
	SvLeave (old);
}

/* ---------------------------------------------------------------------------------------------
 * Server: hooks
 * ------------------------------------------------------------------------------------------ */

void Tel_SvPlayerDamage (edict_t *ent)
{
	const int slot = SlotOf (ent);
	if (!svt.w || slot < 0)
		return;
	edict_t	  *inflictor = PROG_TO_EDICT (ent->v.dmg_inflictor);
	edict_t	  *by = Responsible (inflictor);
	tplayer_t *p = &tpl[slot];
	const int  by_slot = (by && by != qcvm->edicts && ((int)by->v.flags & FL_CLIENT)) ? SlotOf (by) : -1;
	const char *by_class = by_slot >= 0 ? "player" : (by && by != qcvm->edicts) ? ClassOf (by) : "world";
	q_strlcpy (p->last_by, by_class, sizeof (p->last_by));
	q_strlcpy (p->last_inflictor, inflictor && inflictor != qcvm->edicts && inflictor->v.classname ? PR_GetString (inflictor->v.classname) : "world",
		sizeof (p->last_inflictor));
	q_strlcpy (p->last_weapon, by_slot >= 0 ? WeaponName ((int)by->v.weapon) : "", sizeof (p->last_weapon));
	p->last_slot = by_slot;
	p->last_hit_t = qcvm->time;
	tel_json_t *j = Tel_SvEventBegin ("damage");
	TJ_Str (j, "dir", "taken");
	TJ_Int (j, "victim", slot);
	TJ_Str (j, "victim_class", "player");
	TJ_Num (j, "amount", ent->v.dmg_take, 1);
	TJ_Num (j, "armor", ent->v.dmg_save, 1);
	TJ_Num (j, "health", ent->v.health, 0);
	TJ_Str (j, "by", by_class);
	TJ_Int (j, "by_edict", by ? NUM_FOR_EDICT (by) : 0);
	TJ_Int (j, "by_slot", by_slot);
	TJ_Str (j, "inflictor", p->last_inflictor);
	if (by_slot >= 0)
		TJ_Str (j, "weapon", p->last_weapon);
	TJ_Vec (j, "o", ent->v.origin, 0);
	Tel_SvEventEnd (j);
}

void Tel_SvTouchBegin (edict_t *touch, edict_t *ent)
{
	svt.touch_ent = NULL;
	if (!svt.w || SlotOf (ent) < 0 || !touch || touch->free)
		return;
	svt.touch_ent = touch;
	svt.touch_by = ent;
	svt.touch_num = NUM_FOR_EDICT (touch);
	svt.touch_health = ent->v.health;
	svt.touch_armor = ent->v.armorvalue;
	svt.touch_items = (int)ent->v.items;
	AmmoOf (ent, svt.touch_ammo);
	q_strlcpy (svt.touch_class, touch->v.classname ? PR_GetString (touch->v.classname) : "", sizeof (svt.touch_class));
	q_strlcpy (svt.touch_model, ModelName (touch), sizeof (svt.touch_model));
	svt.touch_map = svt.map_item && svt.touch_num < svt.map_items_cap && svt.map_item[svt.touch_num];
	svt.touch_drop = SV_Director_IsKillDrop (touch); // a backpack the director dropped for a kill
}

void Tel_SvTouchEnd (edict_t *touch, edict_t *ent)
{
	if (!svt.w || svt.touch_ent != touch || svt.touch_by != ent)
		return;
	svt.touch_ent = NULL;
	float ammo[4];
	AmmoOf (ent, ammo);
	const qboolean taken = touch->free || touch->v.solid != SOLID_TRIGGER || !touch->v.model || !*PR_GetString (touch->v.model);
	const int	   new_items = (int)ent->v.items & ~svt.touch_items;
	qboolean	   gain = new_items != 0 || ent->v.health > svt.touch_health || ent->v.armorvalue > svt.touch_armor;
	for (int i = 0; i < 4; ++i)
		gain |= ammo[i] > svt.touch_ammo[i];
	if (!gain && !taken)
		return; // a trigger, a teleporter or an item the player could not use
	if (!gain && strncmp (svt.touch_class, "item_", 5) && strncmp (svt.touch_class, "weapon_", 7) && !strstr (svt.touch_model, "backpack"))
		return; // something removed on touch that gave nothing: not a pickup
	const char *source = svt.touch_drop ? "drop" : strstr (svt.touch_model, "backpack") ? "backpack" : svt.touch_map ? "map" : "other";
	tel_json_t *j = Tel_SvEventBegin ("pickup");
	TJ_Int (j, "slot", SlotOf (ent));
	TJ_Str (j, "item", svt.touch_class);
	TJ_Str (j, "model", svt.touch_model);
	TJ_Str (j, "source", source);
	TJ_Int (j, "edict", svt.touch_num);
	TJ_Num (j, "health", ent->v.health - svt.touch_health, 0);
	TJ_Num (j, "armor", ent->v.armorvalue - svt.touch_armor, 0);
	for (int i = 0; i < 4; ++i)
		if (ammo[i] != svt.touch_ammo[i])
			TJ_Num (j, ammo_names[i], ammo[i] - svt.touch_ammo[i], 0);
	if (new_items)
		TJ_Int (j, "items", new_items);
	TJ_Int (j, "taken", taken);
	TJ_Vec (j, "o", ent->v.origin, 0);
	Tel_SvEventEnd (j);
}

void Tel_SvQueueOverflow (client_t *client, const char *what, int count, unsigned msec, unsigned duration)
{
	const int slot = (int)(client - svs.clients);
	if (slot >= 0 && slot < MAX_SCOREBOARD)
		++tpl[slot].overflows;
	tel_json_t *j = Tel_SvEventBegin ("queue_overflow");
	if (!j)
		return;
	TJ_Int (j, "slot", slot);
	TJ_Str (j, "name", client->name);
	TJ_Str (j, "what", what);
	TJ_Str (j, "state", ServerState ());
	TJ_Int (j, "queued", count);
	TJ_Int (j, "queued_ms", msec);
	TJ_Int (j, "cmd_ms", duration);
	TJ_Num (j, "frame_ms", svt.last_frame_ms, 1);
	Tel_SvEventEnd (j);
}

void Tel_SvQueueDiscard (client_t *client, int commands)
{
	const int slot = (int)(client - svs.clients);
	if (slot >= 0 && slot < MAX_SCOREBOARD)
		tpl[slot].discards += commands;
}

double Tel_SvFrameMs (void)
{
	return svt.last_frame_ms;
}

/* ---------------------------------------------------------------------------------------------
 * Server: per frame
 * ------------------------------------------------------------------------------------------ */

static qboolean MonsterLike (edict_t *ed)
{
	return ((int)ed->v.flags & FL_MONSTER) || SV_Director_MonsterKind (ed);
}

static qboolean RangedClass (const char *cls)
{
	static const char *const ranged[] = {"monster_army", "monster_enforcer", "monster_ogre", "monster_wizard", "monster_shambler", "monster_hell_knight",
		"monster_zombie", "monster_shalrath", NULL};
	for (int i = 0; ranged[i]; ++i)
		if (!strcmp (cls, ranged[i]))
			return true;
	return false;
}

// line of sight from any live player's eye to the monster's middle or top; fov when also within ~50 degrees of where they look
static void Visibility (edict_t *ed, byte *vis, byte *fov)
{
	*vis = *fov = 0;
	for (int i = 0; i < svs.maxclients; ++i)
	{
		client_t *c = &svs.clients[i];
		if (!c->active || !c->spawned || !c->edict || c->edict->free || c->edict->v.health <= 0)
			continue;
		edict_t *pl = c->edict;
		vec3_t	 eye, fwd, d;
		VectorAdd (pl->v.origin, pl->v.view_ofs, eye);
		for (int k = 0; k < 2; ++k)
		{
			vec3_t pt;
			VectorCopy (ed->v.origin, pt);
			pt[2] += k == 0 ? (ed->v.mins[2] + ed->v.maxs[2]) * 0.5f : ed->v.maxs[2] - 4.0f;
			trace_t tr = SV_Move (eye, vec3_origin, vec3_origin, pt, MOVE_NOMONSTERS, pl);
			if (tr.fraction < 1.0f)
				continue;
			*vis = 1;
			AngleVectors (pl->v.v_angle, fwd, d, d);
			VectorSubtract (pt, eye, d);
			VectorNormalize (d);
			if (DotProduct (fwd, d) > 0.64f)
			{
				*fov = 1;
				return;
			}
		}
	}
}

static float NearestPlayer (const float o[3])
{
	float best = 1e9f;
	for (int i = 0; i < svs.maxclients; ++i)
	{
		client_t *c = &svs.clients[i];
		if (!c->active || !c->spawned || !c->edict || c->edict->free)
			continue;
		vec3_t d;
		VectorSubtract (c->edict->v.origin, o, d);
		best = q_min (best, VectorLength (d));
	}
	return best;
}

static void ScanMonsters (qboolean tick, qboolean full)
{
	if (tmons_cap < qcvm->max_edicts)
	{
		tmons = (tmon_t *)realloc (tmons, sizeof (tmon_t) * qcvm->max_edicts);
		memset (tmons + tmons_cap, 0, sizeof (tmon_t) * (qcvm->max_edicts - tmons_cap));
		tmons_cap = qcvm->max_edicts;
	}
	tel_json_t *j = &svt.tick;
	int			listed = 0, gone = 0;
	if (tick)
	{
		TJ_Begin (j, "monsters", SvTime ());
		TJ_Add (j, ",\"full\":%s,\"m\":[", full ? "true" : "false");
	}
	static int gone_list[256];
	const double stuck_s = q_max (tel_stuck.value, 1.0f);
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		tmon_t	*m = &tmons[e];
		if (m->known && (ed->free || m->ent != ed))
		{
			if (m->listed && gone < 256)
				gone_list[gone++] = e;
			memset (m, 0, sizeof (*m));
		}
		if (ed->free)
			continue;
		if (!m->known)
		{
			if (!MonsterLike (ed) || ed->v.health <= 0)
				continue;
			memset (m, 0, sizeof (*m));
			m->known = true;
			m->ent = ed;
			m->health = ed->v.health;
			m->max_health = ed->v.health;
			VectorCopy (ed->v.origin, m->anchor);
			m->anchor_t = qcvm->time;
			m->last_slot = -1;
			m->vis_t = qcvm->time + (e % 8) * 0.03;
			m->sent_en = -1;
		}
		if (m->dead_logged)
		{
			// a corpse stays known (its death is not counted again) but leaves the per-tick list after a second
			if (tick && m->listed && qcvm->time > m->dead_t + 1.0 && gone < 256)
			{
				gone_list[gone++] = e;
				m->listed = 0;
			}
			continue;
		}
		const char *cls = ClassOf (ed);
		edict_t	  *enemy = PROG_TO_EDICT (ed->v.enemy);
		const int  enemy_num = (enemy && enemy != qcvm->edicts && !enemy->free) ? NUM_FOR_EDICT (enemy) : 0;
		const int  enemy_slot = enemy_num ? SlotOf (enemy) : -1;
		// damage it took since the last frame, put on its enemy (the progs make the attacker the enemy)
		if (ed->v.health < m->health)
		{
			const float amount = m->health - q_max (ed->v.health, m->health > 0 ? -1e6f : 0.0f);
			m->last_slot = enemy_slot;
			q_strlcpy (m->last_by, enemy_slot >= 0 ? "player" : enemy_num ? ClassOf (enemy) : "unknown", sizeof (m->last_by));
			q_strlcpy (m->last_weapon, enemy_slot >= 0 ? WeaponName ((int)enemy->v.weapon) : "", sizeof (m->last_weapon));
			m->last_hit_t = qcvm->time;
			tel_json_t *ev = Tel_SvEventBegin ("damage");
			TJ_Str (ev, "dir", "dealt");
			TJ_Int (ev, "victim", e);
			TJ_Str (ev, "victim_class", cls);
			TJ_Num (ev, "amount", amount, 1);
			TJ_Num (ev, "health", ed->v.health, 0);
			TJ_Str (ev, "by", m->last_by);
			TJ_Int (ev, "by_slot", enemy_slot);
			if (enemy_slot >= 0)
				TJ_Str (ev, "weapon", m->last_weapon);
			TJ_Vec (ev, "o", ed->v.origin, 0);
			Tel_SvEventEnd (ev);
		}
		m->health = ed->v.health;
		m->max_health = q_max (m->max_health, ed->v.health);
		if (ed->v.health <= 0)
		{
			m->dead_logged = true;
			m->dead_t = qcvm->time;
			tel_json_t *ev = Tel_SvEventBegin ("death");
			TJ_Int (ev, "victim", e);
			TJ_Str (ev, "victim_class", cls);
			TJ_Int (ev, "director", SV_Director_MonsterKind (ed) != NULL);
			TJ_Str (ev, "killer", m->last_hit_t > 0 ? m->last_by : "unknown");
			TJ_Int (ev, "killer_slot", m->last_slot);
			if (m->last_slot >= 0)
				TJ_Str (ev, "weapon", m->last_weapon);
			TJ_Num (ev, "lived", qcvm->time - m->anchor_t, 1);
			TJ_Vec (ev, "o", ed->v.origin, 0);
			Tel_SvEventEnd (ev);
		}
		// progress: an awake monster that stays within 40 units of where it was is not getting anywhere
		const qboolean awake = enemy_slot >= 0 && ed->v.health > 0;
		vec3_t		   d;
		VectorSubtract (ed->v.origin, m->anchor, d);
		if (!awake || VectorLength (d) > 40.0f)
		{
			VectorCopy (ed->v.origin, m->anchor);
			m->anchor_t = qcvm->time;
			if (m->stuck_logged && VectorLength (d) > 40.0f)
				m->stuck_logged = false; // it got going again: a later stall is a new one
		}
		m->ever_awake |= awake;
		const double no_progress = awake ? qcvm->time - m->anchor_t : 0.0;
		if (qcvm->time >= m->vis_t)
		{
			Visibility (ed, &m->vis, &m->fov);
			m->vis_t = qcvm->time + 0.25;
		}
		if (awake && !m->stuck_logged && no_progress >= stuck_s && m->vis)
		{
			m->stuck_logged = true;
			tel_json_t *ev = Tel_SvEventBegin ("stuck_visible");
			TJ_Int (ev, "edict", e);
			TJ_Str (ev, "class", cls);
			TJ_Str (ev, "classname", ed->v.classname ? PR_GetString (ed->v.classname) : "");
			TJ_Int (ev, "director", SV_Director_MonsterKind (ed) != NULL);
			TJ_Num (ev, "stuck", no_progress, 1);
			TJ_Num (ev, "engine_stuck", SV_Terrain_StuckFor (ed), 1);
			TJ_Int (ev, "fov", m->fov);
			TJ_Int (ev, "ranged", RangedClass (ed->v.classname ? PR_GetString (ed->v.classname) : ""));
			TJ_Int (ev, "crawler", SV_Terrain_IsCrawlerEnt (ed));
			TJ_Num (ev, "nearest", NearestPlayer (ed->v.origin), 0);
			TJ_Str (ev, "think", FuncName (ed->v.think));
			TJ_Vec (ev, "o", ed->v.origin, 0);
			Tel_SvEventEnd (ev);
		}
		if (!tick)
			continue;
		VectorSubtract (ed->v.origin, m->sent_o, d);
		const qboolean changed = !m->listed || VectorLength (d) > 0.5f || m->sent_h != ed->v.health || m->sent_en != enemy_num ||
								 m->sent_vis != (m->vis | (m->fov << 1));
		if (!full && !changed)
			continue;
		TJ_Add (j, "%s{\"e\":%d", listed ? "," : "", e);
		TJ_Str (j, "c", cls);
		TJ_Add (j, ",\"dir\":%d", SV_Director_MonsterKind (ed) != NULL);
		TJ_Vec (j, "o", ed->v.origin, 1);
		TJ_Add (j, ",\"yaw\":%.0f,\"h\":%.0f,\"en\":%d", ed->v.angles[1], ed->v.health, enemy_num);
		TJ_Str (j, "th", FuncName (ed->v.think));
		TJ_Add (j, ",\"np\":%.1f,\"sf\":%.1f,\"vis\":%d,\"fov\":%d}", no_progress, SV_Terrain_StuckFor (ed), m->vis, m->fov);
		VectorCopy (ed->v.origin, m->sent_o);
		m->sent_h = ed->v.health;
		m->sent_en = enemy_num;
		m->sent_th = (int)ed->v.think;
		m->sent_vis = m->vis | (m->fov << 1);
		m->listed = 1;
		++listed;
	}
	if (!tick)
		return;
	TJ_Add (j, "],\"gone\":[");
	for (int i = 0; i < gone; ++i)
		TJ_Add (j, "%s%d", i ? "," : "", gone_list[i]);
	TJ_Add (j, "],\"n\":%d}", listed);
	SvWrite (svt.ch_monsters, j);
}

static int HookState (int slot, vec3_t hook_origin)
{
	edict_t *pl = svs.clients[slot].edict;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		if (ed->free || PROG_TO_EDICT (ed->v.owner) != pl || !ed->v.classname || strcmp (PR_GetString (ed->v.classname), "workshop_hook"))
			continue;
		VectorCopy (ed->v.origin, hook_origin);
		return VectorLength (ed->v.velocity) > 1.0f ? 1 : 2;
	}
	return 0;
}

static int Ping (const client_t *c)
{
	float total = 0;
	for (int i = 0; i < NUM_PING_TIMES; ++i)
		total += c->ping_times[i];
	return (int)(total / NUM_PING_TIMES * 1000.0f);
}

static void ScanPlayers (qboolean tick)
{
	tel_json_t *j = &svt.tick;
	int			listed = 0;
	if (tick)
	{
		TJ_Begin (j, "players", SvTime ());
		TJ_Add (j, ",\"p\":[");
	}
	for (int i = 0; i < svs.maxclients && i < MAX_SCOREBOARD; ++i)
	{
		client_t  *c = &svs.clients[i];
		tplayer_t *p = &tpl[i];
		if (!c->active || !c->spawned || !c->edict || c->edict->free)
		{
			if (p->known)
			{
				tel_json_t *ev = Tel_SvEventBegin ("leave");
				TJ_Int (ev, "slot", i);
				Tel_SvEventEnd (ev);
			}
			memset (p, 0, sizeof (*p));
			continue;
		}
		edict_t	  *ent = c->edict;
		const qboolean alive = ent->v.health > 0 && ent->v.deadflag == DEAD_NO;
		float		   ammo[4], tool_ammo;
		AmmoOf (ent, ammo);
		const char *tool = ToolOf (i, &tool_ammo);
		if (!p->known)
		{
			p->known = true;
			p->ent = ent;
			p->alive = alive;
			p->last_slot = -1;
			memcpy (p->ammo, ammo, sizeof (ammo));
			tel_json_t *ev = Tel_SvEventBegin ("join");
			TJ_Int (ev, "slot", i);
			TJ_Str (ev, "name", c->name);
			Tel_SvEventEnd (ev);
		}
		else if (alive == p->alive)
		{
			// ammunition that went down is a shot (or a tool's charge used)
			for (int a = 0; a < 4; ++a)
				if (ammo[a] < p->ammo[a])
				{
					tel_json_t *ev = Tel_SvEventBegin ("shot");
					TJ_Int (ev, "slot", i);
					TJ_Str (ev, "weapon", WeaponName ((int)ent->v.weapon));
					TJ_Str (ev, "ammo", ammo_names[a]);
					TJ_Num (ev, "n", p->ammo[a] - ammo[a], 0);
					Tel_SvEventEnd (ev);
				}
			if (tool && p->tool[0] && !strcmp (tool, p->tool) && tool_ammo < p->tool_ammo)
			{
				tel_json_t *ev = Tel_SvEventBegin ("shot");
				TJ_Int (ev, "slot", i);
				TJ_Str (ev, "weapon", tool);
				TJ_Str (ev, "ammo", "tool");
				TJ_Num (ev, "n", p->tool_ammo - tool_ammo, 1);
				Tel_SvEventEnd (ev);
			}
		}
		if (p->alive && !alive)
		{
			const qboolean recent = p->last_hit_t > 0 && qcvm->time - p->last_hit_t < 3.0;
			tel_json_t	  *ev = Tel_SvEventBegin ("player_death");
			TJ_Int (ev, "slot", i);
			TJ_Str (ev, "name", c->name);
			TJ_Str (ev, "killer", recent ? p->last_by : "unknown");
			TJ_Int (ev, "killer_slot", recent ? p->last_slot : -1);
			TJ_Str (ev, "inflictor", recent ? p->last_inflictor : "");
			if (recent && p->last_slot >= 0)
				TJ_Str (ev, "weapon", p->last_weapon);
			TJ_Str (ev, "weapon_held", WeaponName ((int)ent->v.weapon));
			TJ_Vec (ev, "o", ent->v.origin, 0);
			Tel_SvEventEnd (ev);
		}
		else if (!p->alive && alive)
		{
			tel_json_t *ev = Tel_SvEventBegin ("respawn");
			TJ_Int (ev, "slot", i);
			TJ_Num (ev, "health", ent->v.health, 0);
			TJ_Vec (ev, "o", ent->v.origin, 0);
			Tel_SvEventEnd (ev);
		}
		p->alive = alive;
		memcpy (p->ammo, ammo, sizeof (ammo));
		q_strlcpy (p->tool, tool ? tool : "", sizeof (p->tool));
		p->tool_ammo = tool_ammo;
		p->q_max = q_max (p->q_max, c->private_cmd_queue_count);
		p->q_msec_max = q_max (p->q_msec_max, (int)c->private_cmd_queue_msec);
		if (!tick)
			continue;
		vec3_t	  hook = {0, 0, 0};
		const int hs = HookState (i, hook);
		TJ_Add (j, "%s{\"s\":%d", listed ? "," : "", i);
		TJ_Str (j, "n", c->name);
		TJ_Vec (j, "o", ent->v.origin, 1);
		TJ_Vec (j, "a", ent->v.v_angle, 1);
		TJ_Vec (j, "v", ent->v.velocity, 0);
		TJ_Add (j, ",\"h\":%.0f,\"ar\":%.0f,\"am\":[%.0f,%.0f,%.0f,%.0f]", ent->v.health, ent->v.armorvalue, ammo[0], ammo[1], ammo[2], ammo[3]);
		TJ_Str (j, "w", WeaponName ((int)ent->v.weapon));
		TJ_Str (j, "tool", tool);
		if (tool)
			TJ_Num (j, "tool_ammo", tool_ammo, 0);
		TJ_Add (j, ",\"alive\":%d,\"hook\":%d", alive, hs);
		if (hs)
			TJ_Vec (j, "hk", hook, 0);
		TJ_Add (j, ",\"ping\":%d,\"q\":%d,\"frags\":%.0f}", Ping (c), c->private_cmd_queue_count, ent->v.frags);
		++listed;
	}
	if (!tick)
		return;
	TJ_Add (j, "]}");
	SvWrite (svt.ch_players, j);
}

static void PerfSecond (void)
{
	tel_json_t *j = &svt.tick;
	const int	n = q_max (svt.frames, 1);
	TJ_Begin (j, "perf", SvTime ());
	TJ_Add (j, ",\"frames\":%d,\"mean\":%.2f,\"max\":%.2f,\"clients_ms\":%.2f,\"physics_ms\":%.2f,\"finish_ms\":%.2f,\"send_ms\":%.2f,\"tel_ms\":%.3f,\"tel_max\":%.3f",
		svt.frames, svt.sum[0] / n, svt.max_total, svt.sum[1] / n, svt.sum[2] / n, svt.sum[3] / n, svt.sum[4] / n, svt.tel_sum / n, svt.tel_max);
	int nmon = 0;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts && e < tmons_cap; ++e)
		nmon += tmons[e].known && !tmons[e].dead_logged;
	TJ_Add (j, ",\"edicts\":%d,\"monsters\":%d,\"state\":\"%s\"", qcvm->num_edicts, nmon, ServerState ());
	TJ_Add (j, ",\"cl\":[");
	int listed = 0;
	for (int i = 0; i < svs.maxclients && i < MAX_SCOREBOARD; ++i)
	{
		client_t  *c = &svs.clients[i];
		tplayer_t *p = &tpl[i];
		if (!c->active)
			continue;
		TJ_Add (j, "%s{\"s\":%d,\"ping\":%d,\"q\":%d,\"q_max\":%d,\"q_ms_max\":%d,\"ovf\":%d,\"discard\":%d}", listed++ ? "," : "", i, Ping (c),
			c->private_cmd_queue_count, p->q_max, p->q_msec_max, p->overflows, p->discards - p->discards_reported);
		if (p->discards > p->discards_reported)
		{
			tel_json_t *ev = Tel_SvEventBegin ("queue_discard");
			TJ_Int (ev, "slot", i);
			TJ_Int (ev, "commands", p->discards - p->discards_reported);
			TJ_Str (ev, "state", ServerState ());
			Tel_SvEventEnd (ev);
			p->discards_reported = p->discards;
		}
		p->q_max = p->q_msec_max = p->overflows = 0;
	}
	TJ_Add (j, "]");
	const char *phase;
	int			live;
	float		pressure, target;
	double		mt;
	if (SV_Director_TelState (&phase, &live, &pressure, &target, &mt))
		TJ_Add (j, ",\"dir\":{\"phase\":\"%s\",\"live\":%d,\"pressure\":%.1f,\"target\":%.1f,\"mission_t\":%.1f}", phase, live, pressure, target, mt);
	{
		// sounds: svc_sound messages written to all clients this second, and the director's own by kind
		static unsigned int sound_seen;
		int					ds[4];
		SV_Director_TelSounds (ds);
		TJ_Add (j, ",\"svc_sound\":%u,\"snd\":{\"steps\":%d,\"idles\":%d,\"cues\":%d,\"warnings\":%d}", sv_sound_messages - sound_seen, ds[0], ds[1], ds[2], ds[3]);
		sound_seen = sv_sound_messages;
	}
	TJ_Add (j, ",\"bytes\":%llu,\"messages\":%llu}", (unsigned long long)svt.w->bytes, (unsigned long long)svt.w->messages);
	SvWrite (svt.ch_perf, j);
	svt.frames = 0;
	memset (svt.sum, 0, sizeof (svt.sum));
	svt.max_total = svt.tel_sum = svt.tel_max = 0;
	// terrain edits since the last second
	if (terrain_active)
	{
		const int ops = OpCount ();
		if (ops != svt.ops_seen)
		{
			tel_json_t *ev = Tel_SvEventBegin ("terrain_ops");
			TJ_Int (ev, "ops", ops);
			TJ_Int (ev, "new", ops - svt.ops_seen);
			Tel_SvEventEnd (ev);
			svt.ops_seen = ops;
		}
	}
}

// sv_framestats: mean, 99th percentile and worst server frame (including telemetry) since the last call
static struct
{
	long   n;
	double sum, max;
	int	   hist[2001]; // 0.1 ms bins, the last holds 200 ms and more
} fstat;

static void FrameStat (double ms)
{
	++fstat.n;
	fstat.sum += ms;
	fstat.max = q_max (fstat.max, ms);
	++fstat.hist[CLAMP (0, (int)(ms * 10.0), 2000)];
}

static void Tel_FrameStats_f (void)
{
	double p99 = 0;
	long   need = (long)(fstat.n * 0.99), seen = 0;
	for (int i = 0; i <= 2000; ++i)
	{
		seen += fstat.hist[i];
		if (seen >= need && fstat.n)
		{
			p99 = i / 10.0;
			break;
		}
	}
	Con_Printf ("sv_framestats: %ld frames, mean %.3f ms, p99 %.1f ms, max %.2f ms (tel_record %s, tel_rate %g)\n", fstat.n, fstat.n ? fstat.sum / fstat.n : 0.0,
		p99, fstat.max, svt.w ? "on" : "off", tel_rate.value);
	if (Cmd_Argc () < 2 || strcmp (Cmd_Argv (1), "keep"))
		memset (&fstat, 0, sizeof (fstat));
}

void Tel_SvFrame (const double split_ms[5])
{
	const double t0 = Sys_DoubleTime ();
	if (svt.w && sv.active)
	{
		const double now = qcvm->time;
		const double step = tel_rate.value > 0 ? 1.0 / tel_rate.value : 0.0;
		const qboolean tick = now >= svt.next_tick - 1e-6;
		const qboolean full = tick && now >= svt.next_full - 1e-6;
		if (tick)
			svt.next_tick = (step > 0 && now - svt.next_tick < step) ? svt.next_tick + step : now + step;
		if (full)
			svt.next_full = now + 1.0;
		ScanPlayers (tick);
		ScanMonsters (tick, full);
		if (split_ms[0] >= tel_slowframe.value && tel_slowframe.value > 0)
		{
			tel_json_t *ev = Tel_SvEventBegin ("slow_frame");
			TJ_Num (ev, "ms", split_ms[0], 1);
			TJ_Num (ev, "clients", split_ms[1], 1);
			TJ_Num (ev, "physics", split_ms[2], 1);
			TJ_Num (ev, "finish", split_ms[3], 1);
			TJ_Num (ev, "send", split_ms[4], 1);
			TJ_Int (ev, "edicts", qcvm->num_edicts);
			TJ_Str (ev, "state", ServerState ());
			Tel_SvEventEnd (ev);
		}
		++svt.frames;
		for (int i = 0; i < 5; ++i)
			svt.sum[i] += split_ms[i];
		svt.max_total = q_max (svt.max_total, split_ms[0]);
		const double wall = Sys_DoubleTime ();
		if (wall >= svt.next_second)
		{
			svt.next_second = wall + 1.0;
			PerfSecond ();
		}
		if (wall - svt.last_flush >= 1.0)
		{
			svt.last_flush = wall;
			Mcap_Flush (svt.w);
		}
		const double spent = (Sys_DoubleTime () - t0) * 1000.0;
		svt.tel_sum += spent;
		svt.tel_max = q_max (svt.tel_max, spent);
	}
	svt.last_frame_ms = split_ms[0] + (Sys_DoubleTime () - t0) * 1000.0;
	FrameStat (svt.last_frame_ms);
}

/* ---------------------------------------------------------------------------------------------
 * Client
 * ------------------------------------------------------------------------------------------ */

void Datagram_Stats (int out[6]); // net_dgrm.c: sent, resent, received, duplicates, dropped, short

static struct
{
	mcap_writer_t *w;
	char		   path[MAX_OSPATH];
	uint16_t	   ch_perf, ch_audio, ch_events;
	double		   last, next_second, last_flush;
	int			   frames;
	double		   sum, max, msg_age_max;
	int			   net0[6];
	int			   demo_index;
	qboolean	   demo_owned;
	char		   demo_name[MAX_OSPATH];
	int			   bookmarks;
	tel_json_t	   ev;
	qboolean	   bound;
} clt;

static const char *ServerName (void)
{
	return cls.netcon ? cls.netcon->trueaddress : "";
}

static qboolean Tel_ClWanted (void)
{
	if (isDedicated || cls.demoplayback || cls.state != ca_connected)
		return false;
	if (tel_record.value > 0)
		return true;
	if (tel_record.value < 0)
		return !sv.active; // a client of a remote server
	return false;
}

static void ClWrite (uint16_t ch, tel_json_t *j)
{
	if (clt.w && j->len)
		Mcap_Message (clt.w, ch, Tel_NowNs (), j->b, j->len);
}

static tel_json_t *ClEventBegin (const char *type)
{
	if (!clt.w)
		return NULL;
	TJ_Begin (&clt.ev, type, cl.time);
	return &clt.ev;
}

static void ClEventEnd (tel_json_t *j)
{
	if (!j)
		return;
	TJ_Close (j);
	ClWrite (clt.ch_events, j);
}

static void Tel_ClOpen (void)
{
	if (clt.w || !Tel_ClWanted ())
		return;
	char		name[64], base[96];
	const char *dir = Tel_SessionDir (NULL, 0);
	Tel_Sanitize (name, sizeof (name), cl_name.string);
	q_snprintf (base, sizeof (base), "client-%s", name);
	Tel_FreshPath (clt.path, sizeof (clt.path), dir, base, "mcap");
	clt.w = Mcap_Open (clt.path, "", "vkQuake " VKQUAKE_VER_STRING " telemetry");
	if (!clt.w)
	{
		Con_Printf ("telemetry: cannot write %s\n", clt.path);
		return;
	}
	clt.ch_perf = Mcap_AddChannel (clt.w, "/client/perf", "utw.ClientPerf",
		"{\"type\":\"object\",\"description\":\"once a second: frames, frame time (ms, mean and max), fps, ping, datagram counters, longest gap between server "
		"messages\"}");
	clt.ch_audio = Mcap_AddChannel (clt.w, "/client/audio", "utw.ClientAudio",
		"{\"type\":\"object\",\"description\":\"once a second: Steam Audio renderer counters (active sources, underruns, dropped ring frames) and mixer channels\"}");
	clt.ch_events = Mcap_AddChannel (clt.w, "/client/events", "utw.Event",
		"{\"type\":\"object\",\"description\":\"connect, map_load, disconnect, bookmark, bookmark_ack, hitch\",\"properties\":{\"type\":{\"type\":\"string\"},\"t\":{}}}");
	char		wall[32];
	q_snprintf (wall, sizeof (wall), "%llu", (unsigned long long)Tel_NowNs ());
	const char *keys[] = {"engine", "name", "server", "session", "start_ns"};
	const char *vals[] = {"vkQuake " VKQUAKE_VER_STRING " (Under the Workshop)", cl_name.string, ServerName (), tel_stamp_used, wall};
	Mcap_Metadata (clt.w, "session", keys, vals, 5);
	Datagram_Stats (clt.net0);
	clt.last = clt.next_second = 0;
	clt.last_flush = Sys_DoubleTime ();
	Con_Printf ("telemetry: recording %s\n", clt.path);
}

static void Tel_ClClose (const char *why)
{
	if (!clt.w)
		return;
	tel_json_t *j = ClEventBegin ("close");
	TJ_Str (j, "why", why);
	ClEventEnd (j);
	Mcap_Close (clt.w);
	clt.w = NULL;
}

void Tel_ClSignon (void)
{
	if (tel_bind.value && !clt.bound && !isDedicated)
	{
		clt.bound = true;
		if (!keybindings[K_F7] || !keybindings[K_F7][0])
		{
			Key_SetBinding (K_F7, "bookmark");
			Con_Printf ("F7 bound to bookmark (marks this moment in the playtest telemetry; tel_bind 0 leaves it alone)\n");
		}
	}
	Tel_ClOpen ();
	tel_json_t *j = ClEventBegin ("map_load");
	if (!j)
		return;
	TJ_Str (j, "map", cl.mapname);
	TJ_Str (j, "server", ServerName ());
	TJ_Str (j, "demo", clt.demo_owned ? clt.demo_name : NULL);
	TJ_Int (j, "protocol", cl.protocol);
	TJ_Int (j, "maxclients", cl.maxclients);
	ClEventEnd (j);
	Mcap_Flush (clt.w);
}

static void Tel_ClDemoStart (void)
{
	char rel[MAX_OSPATH], name[64];
	Tel_SessionDir (rel, sizeof (rel));
	Tel_Sanitize (name, sizeof (name), cl_name.string);
	q_snprintf (clt.demo_name, sizeof (clt.demo_name), "%s/client-%s-%02d", rel, name, clt.demo_index++);
	clt.demo_owned = CL_Demo_Open (clt.demo_name);
}

void Tel_ClConnecting (void)
{
	if (!tel_demo.value || isDedicated || cls.demoplayback || cls.demorecording)
		return;
	Tel_ClDemoStart ();
}

void Tel_ClReconnect (void)
{
	tel_json_t *j = ClEventBegin ("level_change");
	if (j)
	{
		TJ_Str (j, "from", cl.mapname);
		ClEventEnd (j);
	}
	if (!clt.demo_owned || !cls.demorecording || cls.demoplayback)
		return;
	CL_Stop_f ();
	Tel_ClDemoStart ();
}

void Tel_ClDisconnect (void)
{
	clt.demo_owned = false;
	if (!clt.w)
		return;
	tel_json_t *j = ClEventBegin ("disconnect");
	TJ_Str (j, "map", cl.mapname);
	TJ_Str (j, "server", ServerName ());
	ClEventEnd (j);
	Tel_ClClose ("disconnect");
}

static int MixerChannels (void)
{
	int n = 0;
	for (int i = 0; i < total_channels; ++i)
		n += snd_channels[i].sfx != NULL;
	return n;
}

void Tel_ClFrame (void)
{
	if (!clt.w)
	{
		if (cls.state == ca_connected && cls.signon == SIGNONS && Tel_ClWanted ())
			Tel_ClOpen ();
		if (!clt.w)
			return;
	}
	const double now = Sys_DoubleTime ();
	if (clt.last > 0)
	{
		const double ms = (now - clt.last) * 1000.0;
		++clt.frames;
		clt.sum += ms;
		clt.max = q_max (clt.max, ms);
		if (ms >= tel_hitch.value && tel_hitch.value > 0 && cls.signon == SIGNONS)
		{
			tel_json_t *j = ClEventBegin ("hitch");
			TJ_Num (j, "ms", ms, 1);
			TJ_Num (j, "relight", r_terrain_relight_spent, 1);
			TJ_Int (j, "relit", r_terrain_relight_verts);
			TJ_Int (j, "drawn", r_terrain_drawn_verts);
			TJ_Num (j, "nav", sv_terrain_nav_spent, 1);
			ClEventEnd (j);
		}
		r_terrain_relight_spent = sv_terrain_nav_spent = 0.0;
		r_terrain_relight_verts = r_terrain_drawn_verts = 0;
	}
	clt.last = now;
	if (cls.state == ca_connected && cls.signon == SIGNONS)
		clt.msg_age_max = q_max (clt.msg_age_max, (realtime - cl.last_received_message) * 1000.0);
	if (now < clt.next_second)
		return;
	clt.next_second = now + 1.0;
	tel_json_t *j = &clt.ev;
	const int	n = q_max (clt.frames, 1);
	int			net[6];
	Datagram_Stats (net);
	const int ping = (cl.viewentity >= 1 && cl.viewentity <= cl.maxclients && cl.scores) ? cl.scores[cl.viewentity - 1].ping : -1;
	TJ_Begin (j, "perf", cl.time);
	TJ_Add (j, ",\"frames\":%d,\"mean\":%.2f,\"max\":%.2f,\"fps\":%.1f,\"ping\":%d,\"msg_gap_max\":%.0f", clt.frames, clt.sum / n, clt.max,
		clt.sum > 0 ? clt.frames * 1000.0 / clt.sum : 0.0, ping, clt.msg_age_max);
	TJ_Add (j, ",\"sent\":%d,\"resent\":%d,\"received\":%d,\"duplicates\":%d,\"dropped\":%d,\"short\":%d,\"signon\":%d", net[0] - clt.net0[0], net[1] - clt.net0[1],
		net[2] - clt.net0[2], net[3] - clt.net0[3], net[4] - clt.net0[4], net[5] - clt.net0[5], cls.signon);
	{
		static unsigned int sound_seen;
		TJ_Int (j, "svc_sound", (long)(cl_sound_packets - sound_seen)); // sound messages parsed this second (also with -nosound)
		sound_seen = cl_sound_packets;
	}
	TJ_Str (j, "map", cl.mapname);
	TJ_Close (j);
	ClWrite (clt.ch_perf, j);
	memcpy (clt.net0, net, sizeof (net));
	clt.frames = 0;
	clt.sum = clt.max = clt.msg_age_max = 0;
	TJ_Begin (j, "audio", cl.time);
	TJ_Add (j, ",\"mixer_channels\":%d", MixerChannels ());
#ifdef USE_STEAMAUDIO
	sa_stats_t st;
	if (Spatial_GetStats (&st))
	{
		static sa_stats_t prev;
		TJ_Add (j, ",\"steam\":1,\"active\":%d,\"underrun_frames\":%llu,\"dropped_frames\":%d,\"self_dropped\":%d,\"stream_frames\":%d,\"self_frames\":%d", st.active,
			(unsigned long long)(st.underrun_frames - prev.underrun_frames), st.dropped_frames - prev.dropped_frames, st.self_dropped - prev.self_dropped,
			st.stream_frames, st.self_frames);
		TJ_Add (j, ",\"clipped\":%llu,\"nonfinite\":%llu,\"snapshot_misses\":%llu,\"max_render_ticks\":%llu,\"peak\":%.3f",
			(unsigned long long)(st.clipped - prev.clipped), (unsigned long long)(st.nonfinite - prev.nonfinite),
			(unsigned long long)(st.snapshot_misses - prev.snapshot_misses), (unsigned long long)st.max_render_ticks, st.output_peak);
		TJ_Add (j, ",\"totals\":{\"underrun_frames\":%llu,\"dropped_frames\":%d,\"self_dropped\":%d}", (unsigned long long)st.underrun_frames, st.dropped_frames,
			st.self_dropped);
		prev = st;
	}
	else
		TJ_Add (j, ",\"steam\":0");
#else
	TJ_Add (j, ",\"steam\":0");
#endif
	TJ_Close (j);
	ClWrite (clt.ch_audio, j);
	if (now - clt.last_flush >= 1.0)
	{
		clt.last_flush = now;
		Mcap_Flush (clt.w);
	}
}

/* ---------------------------------------------------------------------------------------------
 * Bookmarks
 * ------------------------------------------------------------------------------------------ */

static void Tel_SvBookmark (int slot, const char *note)
{
	++svt.bookmarks;
	tel_json_t *j = Tel_SvEventBegin ("bookmark");
	if (j)
	{
		TJ_Int (j, "id", svt.bookmarks);
		TJ_Int (j, "slot", slot);
		TJ_Str (j, "note", note);
		if (slot >= 0)
		{
			edict_t *ent = svs.clients[slot].edict;
			TJ_Str (j, "name", svs.clients[slot].name);
			TJ_Vec (j, "o", ent->v.origin, 1);
			TJ_Vec (j, "a", ent->v.v_angle, 1);
			TJ_Num (j, "health", ent->v.health, 0);
		}
		TJ_Str (j, "state", ServerState ());
		Tel_SvEventEnd (j);
		Mcap_Flush (svt.w);
	}
	Con_Printf ("bookmark %d%s%s%s\n", svt.bookmarks, slot >= 0 ? " by " : "", slot >= 0 ? svs.clients[slot].name : "", note[0] ? va (": %s", note) : "");
}

/*
bookmark [note]: marks this moment. On a client it is recorded in the client's file and sent to the
server, which records it in its file and answers with "Marked" on screen and a hidden //tel_mark (so the
client's demo carries it too). Bound to F7 when that key is free.
*/
static void Tel_Bookmark_f (void)
{
	const char *note = Cmd_Argc () > 1 ? Cmd_Args () : "";
	if (cmd_source == src_client)
	{
		const int slot = (int)(host_client - svs.clients);
		Tel_SvBookmark (slot, note);
		MSG_WriteByte (&host_client->message, svc_centerprint);
		MSG_WriteString (&host_client->message, "Marked");
		MSG_WriteByte (&host_client->message, svc_stufftext);
		MSG_WriteString (&host_client->message, va ("//tel_mark %d %.2f\n", svt.bookmarks, SvTime ()));
		return;
	}
	if (isDedicated)
	{
		if (sv.active)
		{
			qcvm_t *old = SvEnter ();
			Tel_SvBookmark (-1, note);
			SvLeave (old);
		}
		return;
	}
	++clt.bookmarks;
	tel_json_t *j = ClEventBegin ("bookmark");
	if (j)
	{
		TJ_Int (j, "id", clt.bookmarks);
		TJ_Str (j, "note", note);
		TJ_Str (j, "map", cl.mapname);
		TJ_Str (j, "demo", clt.demo_owned ? clt.demo_name : NULL);
		ClEventEnd (j);
		Mcap_Flush (clt.w);
	}
	if (cls.state == ca_connected && !cls.demoplayback)
		Cmd_ForwardToServer ();
	else
		Con_Printf ("bookmark: not connected\n");
}

// the server's answer to a bookmark: also in the demo
static void Tel_Mark_f (void)
{
	tel_json_t *j = ClEventBegin ("bookmark_ack");
	if (!j)
		return;
	TJ_Int (j, "id", atoi (Cmd_Argv (1)));
	TJ_Num (j, "server_t", atof (Cmd_Argv (2)), 2);
	ClEventEnd (j);
}

/*
tel_hurt <slot> <damage>: test aid on the server console. Hurts a player through the progs' own T_Damage, as
if the nearest live monster did it (or the world when there is none), so a death can be checked headless.
*/
static void Tel_Hurt_f (void)
{
	if (Cmd_Argc () != 3 || !sv.active)
	{
		Con_Printf ("tel_hurt <slot> <damage>: hurts a player as the nearest monster would (test aid)\n");
		return;
	}
	const int slot = atoi (Cmd_Argv (1));
	if (slot < 0 || slot >= svs.maxclients || !svs.clients[slot].active || !svs.clients[slot].spawned)
	{
		Con_Printf ("tel_hurt: no player in slot %d\n", slot);
		return;
	}
	qcvm_t		*old = SvEnter ();
	dfunction_t *f = ED_FindFunction ("T_Damage");
	edict_t		*targ = svs.clients[slot].edict, *by = qcvm->edicts;
	float		 best = 1e9f;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		if (ed->free || !((int)ed->v.flags & FL_MONSTER) || ed->v.health <= 0)
			continue;
		vec3_t d;
		VectorSubtract (ed->v.origin, targ->v.origin, d);
		if (VectorLength (d) < best)
		{
			best = VectorLength (d);
			by = ed;
		}
	}
	if (f && targ->v.takedamage)
	{
		const int self = pr_global_struct->self, other = pr_global_struct->other;
		G_INT (OFS_PARM0) = EDICT_TO_PROG (targ);
		G_INT (OFS_PARM1) = EDICT_TO_PROG (by);
		G_INT (OFS_PARM2) = EDICT_TO_PROG (by);
		G_FLOAT (OFS_PARM3) = (float)atof (Cmd_Argv (2));
		pr_global_struct->time = qcvm->time;
		pr_global_struct->self = EDICT_TO_PROG (targ); // T_Damage writes to self when targ is invulnerable; world is fatal
		PR_ExecuteProgram (f - qcvm->functions);
		pr_global_struct->self = self;
		pr_global_struct->other = other;
	}
	Con_Printf ("tel_hurt: slot %d by %s, health now %.0f\n", slot, by == qcvm->edicts ? "world" : ClassOf (by), targ->v.health);
	SvLeave (old);
}

static void Tel_Status_f (void)
{
	Con_Printf ("telemetry: session %s; server %s; client %s\n", tel_stamp_used[0] ? tel_stamp_used : "(none yet)", svt.w ? svt.path : "off",
		clt.w ? clt.path : "off");
}

void Tel_Init (void)
{
	Cvar_RegisterVariable (&tel_record);
	Cvar_RegisterVariable (&tel_rate);
	Cvar_RegisterVariable (&tel_session);
	Cvar_RegisterVariable (&tel_mesh);
	Cvar_RegisterVariable (&tel_demo);
	Cvar_RegisterVariable (&tel_slowframe);
	Cvar_RegisterVariable (&tel_hitch);
	Cvar_RegisterVariable (&tel_stuck);
	Cvar_RegisterVariable (&tel_bind);
	Cmd_AddCommand_ClientCommand ("bookmark", Tel_Bookmark_f);
	Cmd_AddCommand_ServerCommand ("tel_mark", Tel_Mark_f);
	Cmd_AddCommand ("tel_status", Tel_Status_f);
	Cmd_AddCommand ("tel_hurt", Tel_Hurt_f);
	Cmd_AddCommand ("tel_mesh_export", Tel_Mesh_f);
	Cmd_AddCommand ("sv_framestats", Tel_FrameStats_f);
}

void Tel_Shutdown (void)
{
	Tel_SvMapEnd ("shutdown");
	Tel_ClClose ("shutdown");
}
