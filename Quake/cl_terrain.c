/*
 * Client copy of the editable terrain (see sv_terrain.c, NETSYNC). The server sends the region's
 * parameters, the client generates the same cave from the seed, then replays the server's op log
 * as it arrives. Rendering and the client's player prediction use this copy, so a listen server's
 * own client and a remote one see the cave the same way.
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"
#include "objective.h"
#include "tasks.h"
#include "atomics.h"
#include <errno.h>

static qboolean scanner_held;
static unsigned lab_features;
static int cl_terrain_ops_applied;
static cvar_t cl_terrain_probe = {"cl_terrain_probe", "0", CVAR_NONE}; // test aid: print the map and cave hash once a second
static cvar_t cl_test_cmdfile = {"cl_test_cmdfile", "", CVAR_NONE};	  // test aid: run each line appended to this file as a console command

typedef struct
{
	terrain_slab_t	 fn;
	void			*ctx;
	atomic_uint32_t *finished;
} slab_job_t;

static void RunSlab (int slab, void *payload)
{
	const slab_job_t *job = (const slab_job_t *)payload;
	job->fn (slab, job->ctx);
	Atomic_AddUInt32 (job->finished, 1);
}

// terrain_slab_runner: cave generation on the worker threads, with the main thread drawing the loading bar while it waits.
// The generator does not know how many tries a seed takes, so each try fills 60% of what is left of the bar.
void CL_Terrain_RunSlabs (terrain_slab_t fn, int count, void *ctx, float from, float to)
{
	float left = 1.0f;
	for (int i = 0; i < terrain_generate_try; ++i)
		left *= 0.4f;
	const char *what = terrain_generate_try ? "Carving another way down" : "Carving the cave";
	if (Tasks_IsWorker () || Tasks_NumWorkers () < 2 || count < 2)
	{
		for (int i = 0; i < count; ++i)
		{
			fn (i, ctx);
			if (!Tasks_IsWorker ())
				SCR_LoadingProgress (what, 1.0f - left + left * 0.6f * (from + (to - from) * (i + 1) / count));
		}
		return;
	}
	atomic_uint32_t finished;
	Atomic_StoreUInt32 (&finished, 0);
	slab_job_t			job = {fn, ctx, &finished};
	const task_handle_t task = Task_AllocateAssignIndexedFuncAndSubmit (RunSlab, (uint32_t)count, &job, sizeof (job));
	while (!Task_Join (task, 30))
		SCR_LoadingProgress (what, 1.0f - left + left * 0.6f * (from + (to - from) * Atomic_LoadUInt32 (&finished) / count));
}

static void CL_Terrain_Free (void)
{
	R_Terrain_FinishMeshing ();
	if (terrain_client)
	{
		Terrain_Free (terrain_client);
		terrain_client = NULL;
		++terrain_client_epoch;
	}
	cl_terrain_ops_applied = 0;
}

void CL_Terrain_Clear (void)
{
	scanner_held = false;
	CL_Workshop_Clear ();
	CL_Terrain_Free ();
	CL_Objective_Clear ();
}

/*
//terrain_init <seed> <origin x y z> <size x y z> <ice> <walk_normal> [<arena floor height, -1 for a cave>]
//terrain_init none
*/
static void CL_Terrain_Init_f (void)
{
	// the workshop state was cleared with the server info; the server's workshop_flarecount can
	// come ahead of this line, so clearing it here would lose it. That goes for "none" too: the boss
	// arena has no cave but does have the grapple. workshop_flarecount without a number ends it.
	CL_Terrain_Free ();
	const int argc = Cmd_Argc ();
	if (argc != 10 && argc != 11 && argc != 12 && argc != 12 + RELIEF_PARAM_COUNT && argc != 13 + RELIEF_PARAM_COUNT && argc != 13 + RELIEF_PARAM_COUNT + VAULT_PARAM_COUNT)
		return; // "none": this map has no cave, or terrain_clear removed it
	int32_t origin[3], size[3];
	for (int a = 0; a < 3; ++a)
	{
		origin[a] = atoi (Cmd_Argv (2 + a));
		size[a] = atoi (Cmd_Argv (5 + a));
		if (size[a] < 1 || size[a] > ((a < 2 && sv.active && svs.maxclients == 1 && COM_CheckParm ("-cavelab")) ? KARST_LAB_CHUNKS : TERRAIN_WIRE_CHUNKS) || abs (origin[a]) > 65536)
		{
			Con_Warning ("terrain_init: bad region size from server\n");
			return;
		}
	}
	const uint32_t seed = (uint32_t)strtoul (Cmd_Argv (1), NULL, 10);
	const int wire_recipe = argc >= 12 ? atoi (Cmd_Argv (10)) : 0;
	// recipe 8 on the wire is recipe 7 with a crew room; its feature mask must name exactly one room
	const qboolean crew = wire_recipe == TERRAIN_KARST_GLACIER_CREW_VERSION;
	const qboolean wide = wire_recipe == TERRAIN_KARST_ATRIUM_VERSION;
	const qboolean macro = wire_recipe == TERRAIN_KARST_MACRO_VERSION; // recipe 7 with macro-cave features: any client builds it, not only the local lab
	const int recipe = (crew || wide || macro) ? TERRAIN_KARST_GLACIER_VERSION : wire_recipe;
	const qboolean vault = recipe == TERRAIN_KARST_VAULT_VERSION;
	const qboolean full = recipe >= TERRAIN_KARST_FULL_VERSION;
	const qboolean use_relief = recipe >= TERRAIN_KARST_RELIEF_VERSION;
	if ((argc >= 12 && (recipe < TERRAIN_KARST_VERSION || recipe > TERRAIN_KARST_GLACIER_VERSION)) ||
		(use_relief != (argc == (full ? 13 : 12) + RELIEF_PARAM_COUNT + (vault ? VAULT_PARAM_COUNT : 0))))
	{
		Con_Warning ("terrain_init: unsupported cave recipe %d or wrong parameter count\n", wire_recipe);
		return;
	}
	int relief[RELIEF_PARAM_COUNT];
	if (use_relief)
		for (int i = 0; i < RELIEF_PARAM_COUNT; ++i)
		{
			const char *arg = Cmd_Argv (12 + i);
			char *end;
			const long value = strtol (arg, &end, 10);
			if (arg == end || *end || value < 0 || value > terrain_relief_max[i])
			{
				Con_Warning ("terrain_init: bad relief parameter %d\n", i);
				return;
			}
			relief[i] = (int)value;
		}
	unsigned features = 0;
	if (full)
	{
		const char *arg = Cmd_Argv (12 + RELIEF_PARAM_COUNT);
		char *end;
		const unsigned long value = strtoul (arg, &end, 10);
		const unsigned long rooms = value & KARST_GLACIER_ROOMS;
		const qboolean lab = wide && sv.active && svs.maxclients == 1 && COM_CheckParm ("-cavelab");
		// recipe 10 carries the lab fields of a macro cave (scales, arrival, bends, family) and the atrium bit, never the crew rooms
		const unsigned long macro_bits = (unsigned long)KARST_LAB_MASK | KARST_GLACIER_ATRIUM;
		const unsigned long allowed = (lab ? KARST_LAB_MASK : 0) | KARST_FULL_ALL | ((crew || wide) ? KARST_GLACIER_ROOMS : 0) | (wide ? KARST_GLACIER_ATRIUM : 0) | (macro ? macro_bits : 0);
		if (arg == end || *end || (value & ~allowed) || (macro && (!((value >> KARST_LAB_MACRO) & 7) || !(value & KARST_GLACIER_ATRIUM))) || (wide && (!(value & KARST_GLACIER_ATRIUM) || rooms == KARST_GLACIER_ROOMS)) ||
			(crew && rooms != KARST_GLACIER_FOUNDRY && rooms != KARST_GLACIER_VIADUCT))
		{
			Con_Warning ("terrain_init: bad Karst feature mask\n");
			return;
		}
		features = (unsigned)value;
	}
	int vault_options[VAULT_PARAM_COUNT];
	if (vault)
		for (int i = 0; i < VAULT_PARAM_COUNT; ++i)
		{
			const char *arg = Cmd_Argv (13 + RELIEF_PARAM_COUNT + i);
			char *end;
			const long value = strtol (arg, &end, 10);
			if (arg == end || *end || value < 0 || value > VAULT_PARAM_MAX)
			{
				Con_Warning ("terrain_init: bad vault parameter %d\n", i);
				return;
			}
			vault_options[i] = (int)value;
		}
	const qboolean local_lab = wide && sv.active && svs.maxclients == 1 && COM_CheckParm ("-cavelab");
	// a listen server has just built this very cave: take its untouched copy instead of carving it a second time
	terrain_t *base = (local_lab || (macro && sv.active)) ? SV_Terrain_TakeLabBase (origin, size, seed, strtoull (Cmd_Argv (11), NULL, 16)) : NULL;
	terrain_t *t = base ? base : Terrain_Create (origin, size, seed);
	if ((local_lab || macro) && !base)
		t->plan = calloc (1, sizeof (*t->plan)); // the room list: props and sub-biome materials read it (every macro client, not only the lab)
	const int arena_floor = argc == 11 ? atoi (Cmd_Argv (10)) : -1;
	if (base)
		Con_Printf ("terrain: reusing the local server's cave\n");
	else if (arena_floor >= 0 && arena_floor <= size[2] * TERRAIN_CHUNK)
		Terrain_GenerateFlat (t, arena_floor); // a debug arena's flat floor
	else if (recipe == TERRAIN_KARST_GLACIER_VERSION)
		Terrain_GenerateKarstGlacier (t, relief, features);
	else if (full)
		Terrain_GenerateKarstVaults (t, relief, features, vault ? vault_options : NULL);
	else if (recipe >= TERRAIN_KARST_SLICES_VERSION)
		Terrain_GenerateKarstSlices (t, use_relief ? relief : NULL);
	else if (recipe == TERRAIN_KARST_CAMPAIGN_VERSION)
		Terrain_GenerateKarstCampaign (t);
	else if (recipe == TERRAIN_KARST_VERSION)
		Terrain_GenerateKarst (t);
	else
		Terrain_Generate (t);
	if (arena_floor < 0 && atoi (Cmd_Argv (8)))
		Terrain_GenerateIce (t);
	t->walk_normal = CLAMP (0.0f, (float)atof (Cmd_Argv (9)), 1.0f);
	if (recipe && Terrain_Hash (t) != strtoull (Cmd_Argv (11), NULL, 16))
	{
		Con_Warning ("terrain_init: cave recipe checksum mismatch\n");
		Terrain_Free (t);
		return;
	}
	terrain_client = t;
	lab_features = features;
	++terrain_client_epoch;
}

static int HexNibble (char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

// What the server itself can produce: a known kind, a known material, the server's largest radius,
// a centre inside the region with room for that radius and the distance falloff past it (an op
// centred just outside still changes the samples near the edge).
static qboolean CL_Terrain_OpSane (const terrain_op_t *op)
{
	if (op->kind == TERRAIN_OP_DETACH)
	{
		// centre is a lattice sample, radius the island's sample cap (terrain_ice.c clamps it again)
		for (int a = 0; a < 3; ++a)
			if (op->center[a] < 0 || op->center[a] >= terrain_client->size[a] * TERRAIN_CHUNK)
				return false;
		return true;
	}
	if (op->kind == TERRAIN_OP_STAMP)
	{
		// radius is a brick id (an unknown one stamps nothing), centre the pose position in TERRAIN_SUB units
		for (int a = 0; a < 3; ++a)
		{
			const int32_t extent = terrain_client->size[a] * TERRAIN_CHUNK * TERRAIN_SUB;
			if (op->center[a] < -extent || op->center[a] > 2 * extent)
				return false;
		}
		return true;
	}
	if (op->kind > TERRAIN_OP_DISK || op->material >= TERRAIN_MAT_COUNT || op->radius > 512 * TERRAIN_SUB / TERRAIN_CELL ||
		op->thickness > 120 * TERRAIN_SUB / TERRAIN_CELL)
		return false;
	for (int a = 0; a < 3; ++a)
	{
		const int32_t extent = terrain_client->size[a] * TERRAIN_CHUNK * TERRAIN_SUB;
		const int32_t reach = (int32_t)op->radius + (int32_t)op->thickness + TERRAIN_SDF_MAX + TERRAIN_SUB;
		if (op->center[a] < -reach || op->center[a] > extent + reach)
			return false;
	}
	return true;
}

/*
//terrain_ops <index of the first op> <bytes per op> <ops as hex>
*/
static void CL_Terrain_Ops_f (void)
{
	if (!terrain_client || Cmd_Argc () != 4)
		return;
	const int	first = atoi (Cmd_Argv (1)), bytes = atoi (Cmd_Argv (2));
	const char *hex = Cmd_Argv (3);
	const int	len = (int)strlen (hex);
	if (bytes != TERRAIN_OP_BYTES || len % (bytes * 2))
	{
		Con_Warning ("terrain_ops: unknown op format from server\n");
		return;
	}
	if (first != cl_terrain_ops_applied)
	{
		Con_Warning ("terrain_ops: expected op %d, got %d; the cave may differ from the server's\n", cl_terrain_ops_applied, first);
		if (first < cl_terrain_ops_applied)
			return; // already have these
	}
	R_Terrain_FinishMeshing (); // workers may be reading the field
	for (int at = 0; at < len; at += bytes * 2)
	{
		uint8_t packed[TERRAIN_OP_BYTES];
		for (int b = 0; b < bytes; ++b)
		{
			const int hi = HexNibble (hex[at + b * 2]), lo = HexNibble (hex[at + b * 2 + 1]);
			if (hi < 0 || lo < 0)
				return;
			packed[b] = (uint8_t)(hi << 4 | lo);
		}
		terrain_op_t op;
		Terrain_OpUnpack (packed, &op);
		if (!CL_Terrain_OpSane (&op))
		{
			Con_Warning (
				"terrain_ops: op %d from the server is out of range (kind %d radius %d centre %d %d %d)\n", first + at / (bytes * 2), op.kind, op.radius,
				op.center[0], op.center[1], op.center[2]);
			continue;
		}
		Terrain_ApplyOp (terrain_client, &op);
	}
	cl_terrain_ops_applied = first + len / (bytes * 2);
}

/*
terrain_clhash
Prints the client copy's hash next to the server's, when this process runs both.
*/
static void CL_Terrain_Hash_f (void)
{
	Con_Printf (
		"terrain_clhash: client %016llx ops %d, server %016llx\n", terrain_client ? (unsigned long long)Terrain_Hash (terrain_client) : 0ull,
		cl_terrain_ops_applied, terrain_active ? (unsigned long long)Terrain_Hash (terrain_active) : 0ull);
}

// Called every client frame while connected. With cl_terrain_probe 1, prints one line a second that a
// test can follow: the map name, how far signon got, and the client cave's hash and op count.
#include "cave_lab.inc"

void CL_Terrain_Probe (void)
{
	Lab_Frame ();
	static double next, next_file;
	static long	  file_pos;
	static char	  file_pending[512];
	static int	  file_pending_len;
	if (cl_test_cmdfile.string[0] && realtime >= next_file)
	{
		// scripted tests drive a headless client by appending lines to a file; only whole lines run
		next_file = realtime + 0.2;
		FILE *f = fopen (cl_test_cmdfile.string, "rb");
		if (f)
		{
			char buf[256];
			size_t n;
			fseek (f, file_pos, SEEK_SET);
			while ((n = fread (buf, 1, sizeof (buf), f)) > 0)
			{
				file_pos += (long)n;
				for (size_t i = 0; i < n; ++i)
				{
					if (buf[i] == '\n')
					{
						file_pending[file_pending_len] = 0;
						Con_Printf ("test command: %s\n", file_pending);
						Cbuf_AddText (file_pending);
						Cbuf_AddText ("\n");
						file_pending_len = 0;
					}
					else if (file_pending_len < (int)sizeof (file_pending) - 1)
						file_pending[file_pending_len++] = buf[i];
				}
			}
			fclose (f);
		}
	}
	if (!cl_terrain_probe.value || realtime < next)
		return;
	next = realtime + 1.0;
	double		   obj_at;
	qboolean	   obj_fresh;
	const obj_snapshot_t *obj = CL_Objective_Get (&obj_at, &obj_fresh);
	Con_Printf (
		"probe: map %s signon %d client %016llx ops %d obj %d/%d phase %d\n", cl.mapname[0] ? cl.mapname : "-", cls.signon,
		terrain_client ? (unsigned long long)Terrain_Hash (terrain_client) : 0ull, cl_terrain_ops_applied, obj ? obj->generation : 0, obj ? obj->seq : 0,
		obj ? obj->phase : -1);
}

/*
==============================================================================

OBJECTIVE SNAPSHOT (objective.h)

//mission_obj <version> <generation> <seq> <kind> <phase> <count> <total> <timer> <carrier> <n> {<type> <id> <x> <y> <z>}*n "<action>"

The server's derived objective state, replaced whole by each one. Anything malformed, of another version, out of
range or older than what is held is dropped without touching the held snapshot. Cleared on every new map.

==============================================================================
*/
// The one-line reminder of the team's next action. 0 off, 1 always on a monitor and now and then in VR, 2 always, 3 now
// and then everywhere. "Now and then": for cl_objective_show seconds when the step changes and every cl_objective_repeat
// seconds after that (0: no repeat), and while the scoreboard is held.
static cvar_t		  cl_objective_line = {"cl_objective_line", "1", CVAR_ARCHIVE};
static cvar_t		  cl_objective_show = {"cl_objective_show", "5", CVAR_ARCHIVE};
static cvar_t		  cl_objective_repeat = {"cl_objective_repeat", "30", CVAR_ARCHIVE};
static cvar_t		  cl_objective_debug = {"cl_objective_debug", "0", CVAR_NONE}; // print each received step (tests)
static obj_snapshot_t cl_obj;
static qboolean		  cl_obj_valid;
static double		  cl_obj_realtime;
static double		  cl_obj_shown_at; // when the current step's line first came up; 0: not yet
static qboolean		  cl_obj_line_was;
static room_sync_t	  cl_rooms;
static qboolean		  cl_rooms_valid;

void CL_Objective_Clear (void)
{
	memset (&cl_obj, 0, sizeof (cl_obj));
	cl_obj_valid = false;
	cl_obj_realtime = 0;
	cl_obj_shown_at = 0;
	cl_obj_line_was = false;
	memset (&cl_rooms, 0, sizeof (cl_rooms));
	cl_rooms.active_room = cl_rooms.extract_room = cl_rooms.guide_room = -1;
	cl_rooms_valid = false;
}

// Whether two reminder lines say the same thing apart from their numbers (a clock counting down is not news).
static qboolean CL_Obj_SameWords (const char *a, const char *b)
{
	for (;; ++a, ++b)
	{
		while (*a >= '0' && *a <= '9')
			++a;
		while (*b >= '0' && *b <= '9')
			++b;
		if (*a != *b)
			return false;
		if (!*a)
			return true;
	}
}

static qboolean CL_Obj_LineDue (void)
{
	const int mode = (int)cl_objective_line.value;
	qboolean  due = true;
	if (mode == 3 || (mode == 1 && GL_OpenXRFrame ()))
	{
		if (!cl_obj_shown_at)
			cl_obj_shown_at = realtime;
		double since = realtime - cl_obj_shown_at;
		if (cl_objective_repeat.value > 0)
			since = fmod (since, cl_objective_repeat.value);
		due = since < cl_objective_show.value || Sbar_IsShowingScores ();
	}
	if (due != cl_obj_line_was && cl_objective_debug.value)
		Con_Printf ("mission_obj: line %s at %.1f\n", due ? "shown" : "hidden", realtime);
	cl_obj_line_was = due;
	return due;
}

const obj_snapshot_t *CL_Objective_Get (double *received_realtime, qboolean *targets_fresh)
{
	if (received_realtime)
		*received_realtime = cl_obj_realtime;
	if (targets_fresh)
		*targets_fresh = cl_obj_valid && realtime - cl_obj_realtime < OBJ_TARGET_EXPIRE;
	return cl_obj_valid ? &cl_obj : NULL;
}

const room_sync_t *CL_MissionRooms_Get (void)
{
	return cl_rooms_valid ? &cl_rooms : NULL;
}

static qboolean CL_Obj_Int (int arg, int lo, int hi, int *out)
{
	const char *s = Cmd_Argv (arg);
	char	   *end;
	errno = 0;
	const long long v = strtoll (s, &end, 10); // 64-bit on every platform (long is 32-bit on Windows)
	if (s == end || *end || errno == ERANGE || v < lo || v > hi)
		return false;
	*out = (int)v;
	return true;
}

static qboolean CL_Obj_Float (int arg, float *out)
{
	const char	*s = Cmd_Argv (arg);
	char		*end;
	const double v = strtod (s, &end);
	if (s == end || *end || !isfinite (v) || fabs (v) > 1.0e6)
		return false;
	*out = (float)v;
	return true;
}

static void CL_Mission_Obj_f (void)
{
	const int argc = Cmd_Argc ();
	int		  version, n;
	if (argc < 12 || !CL_Obj_Int (1, 0, 0x7fffffff, &version) || version != OBJ_VERSION || !CL_Obj_Int (10, 0, OBJ_MAX_TARGETS, &n) || argc != 12 + 5 * n)
	{
		Con_DPrintf ("mission_obj: ignored a malformed or unknown snapshot (%d args)\n", argc);
		return;
	}
	obj_snapshot_t o;
	memset (&o, 0, sizeof (o));
	if (!CL_Obj_Int (2, 0, 0x7fffffff, &o.generation) || !CL_Obj_Int (3, 1, 0x7fffffff, &o.seq) || !CL_Obj_Int (4, 0, OBJ_KIND_COUNT - 1, &o.kind) ||
		!CL_Obj_Int (5, 0, OBJ_PHASE_COUNT - 1, &o.phase) || !CL_Obj_Int (6, -1000000, 1000000, &o.count) || !CL_Obj_Int (7, -1000000, 1000000, &o.total) ||
		!CL_Obj_Int (8, -1, 1000000, &o.timer) || !CL_Obj_Int (9, 0, MAX_SCOREBOARD, &o.carrier))
	{
		Con_DPrintf ("mission_obj: ignored a snapshot with a bad field\n");
		return;
	}
	for (int i = 0; i < n; ++i)
	{
		obj_target_t *t = &o.targets[i];
		const int	  a = 11 + 5 * i;
		if (!CL_Obj_Int (a, 1, OBJ_TARGET_COUNT - 1, &t->type) || !CL_Obj_Int (a + 1, 0, 0x7fffffff, &t->id) || !CL_Obj_Float (a + 2, &t->pos[0]) ||
			!CL_Obj_Float (a + 3, &t->pos[1]) || !CL_Obj_Float (a + 4, &t->pos[2]))
		{
			Con_DPrintf ("mission_obj: ignored a snapshot with a bad target\n");
			return;
		}
	}
	o.num_targets = n;
	const char *action = Cmd_Argv (11 + 5 * n);
	size_t		len = 0;
	for (; action[len] && len + 1 < sizeof (o.action); ++len)
		o.action[len] = ((unsigned char)action[len] < 32) ? ' ' : action[len];
	o.action[len] = 0;
	if (cl_obj_valid && o.generation == cl_obj.generation && o.seq < cl_obj.seq)
		return; // older than the one held (cannot happen on one reliable stream; kept as a guard)
	const qboolean step = !cl_obj_valid || o.generation != cl_obj.generation || o.kind != cl_obj.kind || o.phase != cl_obj.phase ||
						  o.count != cl_obj.count || o.carrier != cl_obj.carrier;
	if (step || !CL_Obj_SameWords (o.action, cl_obj.action))
		cl_obj_shown_at = 0; // news: bring the line up again
	cl_obj = o;
	cl_obj_valid = true;
	cl_obj_realtime = realtime;
	if (step && cl_objective_debug.value)
		Con_Printf ("mission_obj: received gen %d seq %d kind %d phase %d count %d/%d timer %d carrier %d targets %d \"%s\"\n", o.generation, o.seq, o.kind,
			o.phase, o.count, o.total, o.timer, o.carrier, o.num_targets, o.action);
}

// //mission_rooms <gen> <cleared_mask> <hold_mask> <active_room> <extract_room> [guide_room]
static void CL_Mission_Rooms_f (void)
{
	if (Cmd_Argc () != 6 && Cmd_Argc () != 7)
		return;
	int gen = 0, active = -1, extract = -1, guide = -1;
	char *end1, *end2;
	const unsigned long cleared = strtoul (Cmd_Argv (2), &end1, 10);
	const unsigned long hold = strtoul (Cmd_Argv (3), &end2, 10);
	if (!CL_Obj_Int (1, 0, 0x7fffffff, &gen) || *end1 || *end2 || !CL_Obj_Int (4, -1, TERRAIN_PLAN_ROOMS - 1, &active) ||
		!CL_Obj_Int (5, -1, TERRAIN_PLAN_ROOMS - 1, &extract))
		return;
	if (Cmd_Argc () == 7 && !CL_Obj_Int (6, -1, TERRAIN_PLAN_ROOMS - 1, &guide))
		return;
	cl_rooms.generation = gen;
	cl_rooms.cleared_mask = (unsigned)cleared;
	cl_rooms.hold_mask = (unsigned)hold;
	cl_rooms.active_room = active;
	cl_rooms.extract_room = extract;
	cl_rooms.guide_room = guide;
	cl_rooms_valid = true;
}

// A rotating cutaway of the replicated distance field. Keep floors on different levels
// separate. A sample is indicative of open space, not a promise of a walkable route.

static cvar_t cl_cavescan_fog = {"cl_cavescan_fog", "1", CVAR_ARCHIVE};
static cvar_t cl_cavescan_radius = {"cl_cavescan_radius", "1050", CVAR_NONE};

#define SCAN_GRID 32
static unsigned scan_fog_epoch = ~0u;
static byte		scan_seen[(SCAN_GRID * SCAN_GRID * SCAN_GRID) / 8];
static vec3_t	scan_last_pos;
static qboolean scan_has_pos;
static unsigned scan_rooms_cleared;
static int		scan_rooms_extract = -1;

static float Scanner_CellSize (const terrain_t *t)
{
	const int max_chunks = q_max (t->size[0], q_max (t->size[1], t->size[2]));
	return q_max (128.0f, ceilf ((float)(max_chunks * TERRAIN_CHUNK_UNITS) / (float)SCAN_GRID));
}

static int Scanner_CellIdx (const terrain_t *t, const float p[3])
{
	const float cell = Scanner_CellSize (t);
	const int	gx = CLAMP (0, (int)floorf ((p[0] - (float)t->origin[0]) / cell), SCAN_GRID - 1);
	const int	gy = CLAMP (0, (int)floorf ((p[1] - (float)t->origin[1]) / cell), SCAN_GRID - 1);
	const int	gz = CLAMP (0, (int)floorf ((p[2] - (float)t->origin[2]) / cell), SCAN_GRID - 1);
	return (gx * SCAN_GRID + gy) * SCAN_GRID + gz;
}

static void Scanner_RevealSphere (const terrain_t *t, const float center[3], float radius)
{
	const float cell = Scanner_CellSize (t);
	const float r2 = radius * radius;
	const int	lo[3] = {
		  CLAMP (0, (int)floorf ((center[0] - radius - (float)t->origin[0]) / cell), SCAN_GRID - 1),
		  CLAMP (0, (int)floorf ((center[1] - radius - (float)t->origin[1]) / cell), SCAN_GRID - 1),
		  CLAMP (0, (int)floorf ((center[2] - radius - (float)t->origin[2]) / cell), SCAN_GRID - 1),
	  };
	const int hi[3] = {
		CLAMP (0, (int)floorf ((center[0] + radius - (float)t->origin[0]) / cell), SCAN_GRID - 1),
		CLAMP (0, (int)floorf ((center[1] + radius - (float)t->origin[1]) / cell), SCAN_GRID - 1),
		CLAMP (0, (int)floorf ((center[2] + radius - (float)t->origin[2]) / cell), SCAN_GRID - 1),
	};
	for (int x = lo[0]; x <= hi[0]; ++x)
	{
		const float cx = (float)t->origin[0] + ((float)x + 0.5f) * cell - center[0];
		for (int y = lo[1]; y <= hi[1]; ++y)
		{
			const float cy = (float)t->origin[1] + ((float)y + 0.5f) * cell - center[1];
			if (cx * cx + cy * cy > r2)
				continue;
			for (int z = lo[2]; z <= hi[2]; ++z)
			{
				const float cz = (float)t->origin[2] + ((float)z + 0.5f) * cell - center[2];
				if (cx * cx + cy * cy + cz * cz <= r2)
				{
					const int idx = (x * SCAN_GRID + y) * SCAN_GRID + z;
					scan_seen[idx >> 3] |= (byte)(1u << (idx & 7));
				}
			}
		}
	}
}

static void Scanner_UpdateFog (void)
{
	const terrain_t *t = terrain_client;
	if (!t || !cl.entities || cl.viewentity <= 0 || cl.viewentity >= cl.num_entities)
		return;
	if (scan_fog_epoch != terrain_client_epoch)
	{
		scan_fog_epoch = terrain_client_epoch;
		memset (scan_seen, 0, sizeof (scan_seen));
		scan_has_pos = false;
		scan_rooms_cleared = 0;
		scan_rooms_extract = -1;
	}
	const float *me = cl.entities[cl.viewentity].origin;
	vec3_t		 d;
	if (scan_has_pos)
		VectorSubtract (me, scan_last_pos, d);
	if (!scan_has_pos || DotProduct (d, d) >= 64.0f * 64.0f)
	{
		VectorCopy (me, scan_last_pos);
		scan_has_pos = true;
		Scanner_RevealSphere (t, me, CLAMP (256.0f, cl_cavescan_radius.value, 4096.0f));
	}
	const room_sync_t *rs = CL_MissionRooms_Get ();
	if (rs && t->plan && (rs->cleared_mask != scan_rooms_cleared || rs->extract_room != scan_rooms_extract))
	{
		scan_rooms_cleared = rs->cleared_mask;
		scan_rooms_extract = rs->extract_room;
		for (int r = 0; r < t->plan->num_rooms; ++r)
			if (((rs->cleared_mask >> r) & 1u) || rs->extract_room == r)
			{
				const terrain_plan_room_t *rm = &t->plan->rooms[r];
				vec3_t					   mid = {rm->center[0], rm->center[1], rm->center[2] + rm->h * 0.35f};
				Scanner_RevealSphere (t, mid, q_max (rm->rx, rm->ry) + 220.0f);
			}
	}
}

static void Scanner_Down (void) { scanner_held = true; }
static void Scanner_Up (void) { scanner_held = false; }

typedef struct
{
	float yaw_sin, yaw_cos, tilt_sin, tilt_cos, scale;
	vec3_t centre;
} scanner_view_t;

static void Scanner_Project (const scanner_view_t *v, const float *p, float *x, float *y)
{
	vec3_t d;
	VectorSubtract (p, v->centre, d);
	*x = 160 + v->scale * (v->yaw_sin * d[0] - v->yaw_cos * d[1]);
	*y = 100 - v->scale * (v->tilt_sin * (v->yaw_cos * d[0] + v->yaw_sin * d[1]) + v->tilt_cos * d[2]);
}

static void Scanner_Draw (cb_context_t *cbx)
{
	const terrain_t *t = terrain_client;
	if (!scanner_held || !t || !cl.entities || cl.viewentity <= 0 || cl.viewentity >= cl.num_entities)
		return;
	Scanner_UpdateFog ();
	static vec3_t floors[32768];
	static unsigned epoch = ~0u;
	static int ops, count;
	static double next;
	if (epoch != terrain_client_epoch || (ops != cl_terrain_ops_applied && realtime >= next))
	{
		epoch = terrain_client_epoch;
		ops = cl_terrain_ops_applied;
		next = realtime + 0.4;
		count = 0;
		const int step = (t->size[0] >= 12 || t->size[1] >= 12) ? 6 : 4;
		for (int x = 2; x < t->size[0] * TERRAIN_CHUNK; x += step)
			for (int y = 2; y < t->size[1] * TERRAIN_CHUNK; y += step)
			{
				int air = 0;
				for (int z = 1; z < t->size[2] * TERRAIN_CHUNK; z += 2)
				{
					air = Terrain_Sample (t, x, y, z, NULL) > 0 ? air + 1 : 0;
					if (air == 2 && count < (int)countof (floors))
					{
						floors[count][0] = t->origin[0] + x * TERRAIN_CELL;
						floors[count][1] = t->origin[1] + y * TERRAIN_CELL;
						floors[count][2] = t->origin[2] + (z - 2) * TERRAIN_CELL;
						++count;
					}
				}
			}
	}
	const float yaw = DEG2RAD (cl.viewangles[YAW]);
	const float tilt = DEG2RAD (CLAMP (10, 40 + cl.viewangles[PITCH], 89));
	scanner_view_t v = {sinf (yaw), cosf (yaw), sinf (tilt), cosf (tilt)};
	v.scale = 1;
	const float	  *me = cl.entities[cl.viewentity].origin;
	const qboolean fog = cl_cavescan_fog.value != 0.0f;
	if (fog)
		VectorCopy (me, v.centre);
	else
		for (int j = 0; j < 3; ++j)
		{
			const float extent = t->size[j] * TERRAIN_CHUNK_UNITS * 0.5f;
			v.centre[j] = t->origin[j] + extent;
		}
	static int visible[32768];
	int		   nvis = 0;
	for (int i = 0; i < count; ++i)
	{
		if (fog)
		{
			const int idx = Scanner_CellIdx (t, floors[i]);
			if (!((scan_seen[idx >> 3] >> (idx & 7)) & 1u))
				continue;
		}
		visible[nvis++] = i;
	}
	// Fit the revealed cave (with a comfortable minimum span so a single room doesn't over-zoom).
	float sx = fog ? 1100.0f : 1.0f, sy = fog ? 700.0f : 1.0f;
	for (int k = 0; k < nvis; ++k)
	{
		float x, y;
		Scanner_Project (&v, floors[visible[k]], &x, &y);
		sx = q_max (sx, fabsf (x - 160));
		sy = q_max (sy, fabsf (y - 100));
	}
	qboolean			  fresh;
	const obj_snapshot_t *o = CL_Objective_Get (NULL, &fresh);
	if (o && fresh)
		for (int i = 0; i < o->num_targets; ++i)
		{
			if (o->targets[i].type == OBJ_TARGET_CARRIER)
				continue;
			float x, y;
			Scanner_Project (&v, o->targets[i].pos, &x, &y);
			sx = q_max (sx, fabsf (x - 160));
			sy = q_max (sy, fabsf (y - 100));
		}
	v.scale = q_min (0.10f, q_min (120 / sx, 60 / sy));
	GL_SetCanvas (cbx, CANVAS_MENU);
	Draw_Fill (cbx, 26, 14, 268, 168, 0, 0.96f);
	Draw_String (cbx, 38, 20, "CAVE SCAN    LOOK TO ROTATE");
	static draw_dot_t dots[32768];
	for (int k = 0; k < nvis; ++k)
	{
		const int i = visible[k];
		Scanner_Project (&v, floors[i], &dots[k].x, &dots[k].y);
		const float dz = floors[i][2] - me[2];
		dots[k].color = dz > 128 ? 0xFFC68B : dz < -128 ? 0x4078AE : 0x89E7ED;
	}
	Draw_Dots (cbx, dots, nvis, 60 * v.scale);
	float x, y;
	if (o && fresh)
		for (int i = 0; i < o->num_targets; ++i)
		{
			const obj_target_t *a = &o->targets[i];
			if (a->type == OBJ_TARGET_CARRIER)
				continue;
			Scanner_Project (&v, a->pos, &x, &y);
			Draw_Fill (cbx, x - 5, y - 5, 10, 10, 0, 0.95f);
			Draw_Character (cbx, x - 4, y - 4, (o->kind == OBJ_KIND_VAULTS && a->type == OBJ_TARGET_RELAY ? '?' : '*') + 128);
		}
	Scanner_Project (&v, me, &x, &y);
	Draw_Fill (cbx, x - 5, y - 5, 10, 10, 0, 1);
	Draw_Character (cbx, x - 4, y - 4, '^');
	Draw_String (cbx, 38, 168, "^ YOU    * GOAL    ? OPTIONAL");
}

// Aim cue for the closest intact socket, or the closest service bay on stall.
static void Duel_Hint (cb_context_t *cbx)
{
	float best = 1e9f;
	vec3_t dir = {0}, forward, right, up;
	const qboolean repair = cl_obj.phase == OBJ_PHASE_TITAN_RELAY && cl_obj.count == 2;
	for (int i = 0; i < cl_obj.num_targets; i++)
	{
		if (cl_obj.targets[i].type != (repair ? OBJ_TARGET_DRILL : OBJ_TARGET_RELAY))
			continue;
		vec3_t d;
		VectorSubtract (cl_obj.targets[i].pos, r_refdef.vieworg, d);
		float dist = VectorNormalize (d);
		if (dist < best)
		{
			best = dist;
			VectorCopy (d, dir);
		}
	}
	if (best == 1e9f || (repair && best < 200))
		return;
	AngleVectors (cl.viewangles, forward, right, up);
	const float side = DotProduct (dir, right), high = DotProduct (dir, up);
	const qboolean beacon = cl_obj.total == 3;
	const char *hint = fabsf (side) > fabsf (high) ? (side > 0 ? "RIGHT" : "LEFT") : (high > 0 ? "UP" : "DOWN");
	if (DotProduct (dir, forward) < -.75f)
		hint = "BEHIND";
	if (DotProduct (dir, forward) > .98f)
	{
		if (best < 2000 || repair)
			return;
		hint = "GET CLOSER";
	}
	char label[32];
	q_snprintf (label, sizeof (label), "%s %s", repair ? "REPAIR" : beacon ? "BEACON" : "SOCKET", hint);
	int half = 4 * (int)strlen (label);
	Draw_Fill (cbx, 156-half, 167, 8+2*half, 12, 0, .8f);
	Draw_String (cbx, 160-half, 169, label);
}

// The reminder line: under the middle of the view, above the status bar, quiet (dimmed), one line. Centerprints
// keep their place and priority (the Titan's pulse warning, transitions); this only restates the current step.
void CL_Objective_DrawLine (cb_context_t *cbx)
{
	if (Lab_Active ())
	{
		Lab_Draw (cbx);
		return;
	}
	if (cls.state == ca_connected && cls.signon == SIGNONS && !cl.intermission && key_dest == key_game)
	{
		Scanner_UpdateFog ();
		Scanner_Draw (cbx);
	}
	if (!cl_obj_valid || cl_obj.kind == OBJ_KIND_NONE || !cl_objective_line.value || cls.state != ca_connected || cls.signon != SIGNONS || cl.intermission ||
		key_dest != key_game || !CL_Obj_LineDue ())
		return;
	char text[OBJ_ACTION_SIZE];
	if (cl_obj.phase == OBJ_PHASE_KEY_CARRIED && cl_obj.carrier && cl_obj.carrier == cl.viewentity &&
		!(cl_obj.num_targets > 1 && cl_obj.targets[1].type == OBJ_TARGET_DRILL))
		q_strlcpy (text, "You have the key - go to the blue knight", sizeof (text));
	else
		q_strlcpy (text, cl_obj.action, sizeof (text));
	int l = (int)strlen (text);
	if (l > 40)
		l = 40;
	if (!l)
		return;
	GL_SetCanvas (cbx, CANVAS_MENU);
	int x = (320 - l * 8) / 2;
	if (!strcmp (cl.mapname, "giant_rig") || !strcmp (cl.mapname, "giant_duel"))
	{
		Draw_Fill (cbx, x - 2, 183, l * 8 + 4, 14, 0, .85f);
		// Once on the hand the next target is behind and below the rider.
		// Keep the view entirely player-controlled.
		if (!strcmp (cl.mapname, "giant_duel"))
			Duel_Hint (cbx);
		else if (cl_obj.num_targets && cl_obj.targets[0].type == OBJ_TARGET_LIFT)
		{
			vec3_t delta, forward, right, up;
			AngleVectors (cl.viewangles, forward, right, up);
			VectorSubtract (cl_obj.targets[0].pos, r_refdef.vieworg, delta);
			VectorNormalize (delta);
			const float side = DotProduct (delta, right), high = DotProduct (delta, up);
			if (DotProduct (delta, forward) < .96f)
			{
				const char *hint = fabsf (side) > fabsf (high) ? (side > 0 ? "TURN RIGHT" : "TURN LEFT") :
								   (high > 0 ? "LOOK UP" : "LOOK DOWN");
				Draw_Fill (cbx, 116, 167, 88, 12, 0, .8f);
				Draw_String (cbx, 160 - 4*(int)strlen (hint), 169, hint);
			}
		}
	}
	else
		Draw_SetOpacity (0.8f);
	for (int j = 0; j < l; ++j, x += 8)
		Draw_Character (cbx, x, 200 - 14, (unsigned char)text[j]);
	Draw_SetOpacity (1.0f);
}

static void CL_Karst_Result_f (void)
{
	if (Cmd_Argc () != 4 || cl.intermission != 1 || !terrain_client)
		return;
	int result[3];
	for (int i = 0; i < 3; ++i)
	{
		const char *arg = Cmd_Argv (1 + i);
		char *end;
		const long value = strtol (arg, &end, 10);
		if (arg == end || *end || value < 0 || value > 86400)
			return;
		result[i] = (int)value;
	}
	cl.completed_time = result[0];
	cl.stats[STAT_MONSTERS] = cl.statsf[STAT_MONSTERS] = result[1];
	cl.stats[STAT_TOTALMONSTERS] = cl.statsf[STAT_TOTALMONSTERS] = result[2];
}

void CL_Terrain_Init (void)
{
	Cmd_AddCommand_ServerCommand ("terrain_init", CL_Terrain_Init_f);
	Cmd_AddCommand_ServerCommand ("karst_result", CL_Karst_Result_f);
	Cmd_AddCommand_ServerCommand ("terrain_ops", CL_Terrain_Ops_f);
	Cmd_AddCommand_ServerCommand ("mission_obj", CL_Mission_Obj_f);
	Cmd_AddCommand_ServerCommand ("mission_rooms", CL_Mission_Rooms_f);
	Cvar_RegisterVariable (&cl_objective_line);
	Cvar_RegisterVariable (&cl_objective_show);
	Cvar_RegisterVariable (&cl_objective_repeat);
	Cvar_RegisterVariable (&cl_objective_debug);
	Cvar_RegisterVariable (&cl_cavescan_fog);
	Cvar_RegisterVariable (&cl_cavescan_radius);
	Cmd_AddCommand ("terrain_clhash", CL_Terrain_Hash_f);
	Cvar_RegisterVariable (&cl_terrain_probe);
	Cvar_RegisterVariable (&cl_test_cmdfile);
	Lab_Init ();
	Cmd_AddCommand ("+cavescan", Scanner_Down);
	Cmd_AddCommand ("-cavescan", Scanner_Up);
	CL_Workshop_Init ();
}
