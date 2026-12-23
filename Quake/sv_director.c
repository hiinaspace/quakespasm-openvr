/*
 * The spawn director for Karst missions: paced waves from unseen places, a swarm now and then, waves
 * on the mission's beats, and a silent reclaim of monsters that are stuck or lost. Engine side only
 * (no QuakeC): it spawns the progs' own monsters the way flight_spawn does, wakes them with the
 * progs' FoundTarget, and reads the walking grid that sv_terrain.c keeps for the monsters' routes.
 * Design, cvars, the type table, the telemetry file: docs/director.md.
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"
#include "telemetry.h"
#include <time.h>

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif

/* MSVC has no __builtin_popcount. */
#ifdef _MSC_VER
#include <intrin.h>
#define __builtin_popcount __popcnt
#endif

static cvar_t terrain_director = {"terrain_director", "1", CVAR_NONE};			   // master switch
static cvar_t director_min = {"terrain_director_min", "700", CVAR_NONE};			   // nearest spawn, path units from the nearest player
static cvar_t director_max = {"terrain_director_max", "2200", CVAR_NONE};		   // farthest spawn (and the reclaim ring)
static cvar_t director_behind = {"terrain_director_behind", "0.35", CVAR_NONE};	   // share of spawns behind the party
static cvar_t director_relax = {"terrain_director_relax", "25", CVAR_NONE};		   // seconds without director spawns after a peak
static cvar_t director_peak = {"terrain_director_peak", "6", CVAR_NONE};			   // seconds a peak is held
static cvar_t director_swarm = {"terrain_director_swarm", "180", CVAR_NONE};		   // seconds between swarms; 0 is off
static cvar_t director_reclaim = {"terrain_director_reclaim", "8", CVAR_NONE};	   // seconds stuck before an unseen monster is taken away
static cvar_t director_max_live = {"terrain_director_max_live", "24", CVAR_NONE};  // live director monsters at most
static cvar_t director_budget = {"terrain_director_budget", "1", CVAR_NONE};		   // multiplier on the threat the director builds up to
static cvar_t director_tokens = {"terrain_director_tokens", "0", CVAR_NONE};		   // ranged monsters allowed to fire at once; 0 is off
static cvar_t director_rate = {"terrain_director_rate", "3", CVAR_NONE};			   // spawns a second at most
static cvar_t director_quiet = {"terrain_director_quiet", "20", CVAR_NONE};		   // seconds at the start of a mission with no spawns
static qboolean walk_isolated; // the party's walking region is smaller than the spawn ring (a start platform reached by jetpack)
static cvar_t director_trace = {"terrain_director_trace", "0", CVAR_NONE};			   // 1: a position line a second per director monster in the telemetry
static cvar_t director_near = {"terrain_director_near", "450", CVAR_NONE};
static void Director_Difficulty_cb (cvar_t *var);
// pacing level: normal (0, the default) or hard (1, the numbers of the 2026-12-11 pacing round); see Difficulty
static cvar_t director_difficulty = {"terrain_director_difficulty", "normal", CVAR_NONE};		   // straight-line distance no spawn is closer than to a player

enum
{
	PH_BUILD,
	PH_PEAK,
	PH_RELAX
};
static const char *const phase_names[] = {"build", "peak", "relax"};

enum
{
	HAB_WALK,  // needs walking floor a player-sized body fits
	HAB_WIDE,  // needs a route a wide body (shambler, walker mech) fits
	HAB_FLY,   // flies: needs open air
	HAB_CRAWL, // crawls on surfaces; starts on the floor
};

/*
The type table: the one place to edit what the director can spawn. cost is the threat the monster
adds while it is awake near the party; group is how many come together; tier is when it may appear
(0 at once, 1 after 75 s of mission, 2 after 150 s; swarms and waves skip some of this, see
TypeAllowed); weight is its share among the allowed types; live is how many of the type may be alive.
Elves are the progs' soldiers, enforcers and ogres in costume (festive.c): they are not in the table,
and Spawn refuses them. Robots are enforcers the engine has taken over (SV_Enemies_Adopt), not elves.
*/
typedef struct
{
	const char *name, *classname, *model;
	int			adopt; // SV_Enemies_Adopt kind, or -1
	int			habitat, cost, gmin, gmax, tier, weight, live;
	float		mins[3], maxs[3];
} dtype_t;

static const dtype_t dtypes[] = {
	// name      class                 model                 adopt habitat    cost grp  tier weight live  box
	// pacing round (2026-12-11): fewer dogs, knights and fiends, more of the ranged mid tier; fiends cost 14
	{"dog",		"monster_dog",		  "progs/dog.mdl",		 -1, HAB_WALK,	6,	3, 4, 0, 16, 12, {-32, -32, -24}, {32, 32, 40}},
	{"knight",	"monster_knight",	  "progs/knight.mdl",	 -1, HAB_WALK,	10, 2, 3, 0, 18, 8,	 {-16, -16, -24}, {16, 16, 40}},
	{"fiend",	"monster_demon1",	  "progs/demon.mdl",	 -1, HAB_CRAWL, 14, 2, 3, 0, 2,	 4,	 {-32, -32, -24}, {32, 32, 64}},
	{"hellknight", "monster_hell_knight", "progs/hknight.mdl", -1, HAB_WALK, 70, 1, 1, 1, 10, 3,	 {-16, -16, -24}, {16, 16, 40}},
	{"saucer",	"monster_wizard",	  "progs/wizard.mdl",	 0,	 HAB_FLY,	30, 1, 2, 1, 12, 4,	 {-30, -30, -12}, {30, 30, 14}},
	{"robot2",	"monster_enforcer",	  "progs/enforcer.mdl",	 4,	 HAB_WALK, 40, 1, 2, 1, 16, 4,	 {-16, -16, -24}, {16, 16, 40}},
	{"robot0",	"monster_enforcer",	  "progs/enforcer.mdl",	 2,	 HAB_WALK, 75, 1, 1, 2, 6, 3,	 {-16, -16, -24}, {16, 16, 64}},
	{"robot1",	"monster_enforcer",	  "progs/enforcer.mdl",	 3,	 HAB_WIDE, 110, 1, 1, 2, 3, 2,	 {-32, -32, -24}, {32, 32, 64}},
	{"vore",	"monster_shalrath",	  "progs/shalrath.mdl", -1, HAB_WIDE, 95,  1, 1, 2, 3, 2,	 {-32, -32, -24}, {32, 32, 64}},
	{"yeti",	"monster_shambler",	  "progs/shambler.mdl",	 1,	 HAB_WIDE, 145, 1, 1, 2, 2, 1,	 {-32, -32, -24}, {32, 32, 64}},
};
#define NUM_TYPES ((int)(sizeof (dtypes) / sizeof (dtypes[0])))

#define DIR_MAX_PLAYERS 8
#define DIR_PATH_UNIT	16.0f // path units a unit of walking-grid cost is worth (a straight 32-unit step costs 2)
#define DIR_TICK		0.2
#define DIR_ARRIVE		350.0f
#define DIR_THREAT_RING 1500.0f

typedef struct
{
	edict_t *ent;
	int		 id, type;
	qboolean managed, woken, dead_logged, arrived, reclaimed;
	float	 cost, health0;
	double	 born, first_hit, awake_since, died;
	vec3_t	 anchor, spawn_pos;
	double	 still_since, far_since, stuck_logged_at;
	char	 reason[24];
	qboolean stuck_visible_logged, stop_logged;
	double	 trace_at, nudge_at, stuck_first;
	int		 nudges;
	char	 stop[24];
	qboolean dropped; // its death was looked at for a kill drop
	double	 step_at;  // the next movement sound (MonsterSounds)
	vec3_t	 step_from;
	int		 stepn;
} mon_t;

typedef struct
{
	edict_t *ent;
	int		 slot;
	qboolean alive;
	vec3_t	 eye;
	int		 cell0, cell1;
} dplayer_t;

typedef struct
{
	char   reason[24];
	int	   lane;		// holdout pacing: 0 any, 1 / 2 the negative / positive side of the lane axis, 3 alternating
	int	   groups_left; // groups still to place
	int	   side;		// -1 per the behind share, 0 ahead, 1 behind, 2 alternate starting ahead
	double next, expire;
	int	   made;
} burst_t;

#define MAX_BURSTS 6

/*
Holdout pacing (terrain_holdout_pacing, docs/missions.md): while the drill runs, ONE scheduler places the defense.
The mission (sv_mission.c Holdout_Frame) feeds it the drill's active seconds (only the seconds a living player is within
the hold radius), so a stall or a pause moves nothing, and nothing bursts on resume. Waves are placed on a lane (west,
east, then both: the two sides of the drill that the party's own near field reaches along walkable cells), each warned
a few seconds ahead. The independent swarm, the build phase's groups and the mission's own top-ups stand down for the
hold and a short recovery after it, and the return and the chase wait for that recovery.
*/
typedef struct
{
	qboolean on;		// a hold is running and the pacing owns it
	qboolean seen;		// a paced hold started this mission
	qboolean lanes_done, lanes_ok;
	float	 drill[3];
	int		 axis;		// 0 x (west/east), 1 y (south/north)
	int		 lane_cells[2];
	double	 active, end_active; // drill seconds so far; where the hold ends on that clock
	double	 stage_t0, stage_len;
	int		 stage, stages, nwaves;
	float	 stage_size;
	// the one pending wave
	qboolean pending, warned, need_main;
	double	 at, warn_at;
	int		 due_since;
	int		 kind;		// 0 stage wave, 1 top-up
	int		 lane;		// 1 / 2 / 3, as burst_t
	float	 mult;
	char	 reason[24];
	// the client-visible warning line
	double	 warn_shown, warn_until;
	char	 warn_text[96];
	// after the hold
	double	 end_t;
	qboolean pursuit_wait;
} hold_t;
static hold_t hold;
static int	  hold_lane_cur; // the lane SpawnGroup works on (0 none)

static float M_DistToDrill (const float p[3])
{
	const float d[3] = {p[0] - hold.drill[0], p[1] - hold.drill[1], p[2] - hold.drill[2]};
	return VectorLength (d);
}
static struct
{
	qboolean armed, active, ended, test;
	double	 t0, t_end, begun, next_tick, last_tick;
	int		 phase, cycles, next_id, group_id;
	double	 phase_t, phase_secs[3];
	double	 build_since, next_group, peak_end, relax_end, relax_wait;
	double	 next_swarm, warn_at;
	qboolean warned;
	unsigned dead_seen;
	qboolean from_save; // the map was loaded from a saved game (SV_Director_LoadingSave)
	qboolean return_leg;
	double	 spawn_second_t;
	int		 spawn_second_n;
	float	 dmg_acc;
	double	 dmg_t;
	float	 pressure, threat, target;
	int		 live, live_by_type[NUM_TYPES];
	int		 nplayers;
	dplayer_t pl[DIR_MAX_PLAYERS];
	vec3_t	 start;
	qboolean have_start;
	burst_t	 bursts[MAX_BURSTS];
	int		 nbursts;
	uint32_t rng;
	// fields
	terrain_navfield_t near_f[2];
	const void		  *near_nav;
	int				   near_count;
	double			   field_t;
	unsigned		   field_version;
	uint16_t		  *obj;
	int				   obj_count, obj_key;
	double			   obj_t;
	unsigned		   obj_ops;
	qboolean		   avail[NUM_TYPES];
	// stats
	int		spawned[NUM_TYPES], arrived[NUM_TYPES], died[NUM_TYPES], reclaimed[NUM_TYPES];
	int		reclaim_reason[3];
	double	arrive_sum[NUM_TYPES];
	int		swarms, waves, stuck_visible;
	double	frame_sum, frame_max;
	long	frames;
	double	flood_ms, flood_max, obj_ms;
	int		floods;
	float	dmg_total;
	int		player_deaths;
	char	path[MAX_OSPATH];
	FILE   *file;
	// damage since the last tick, by class
	struct
	{
		char  cls[24];
		int	  pid;
		float take;
	} dmg[16];
	int		ndmg;
	struct
	{
		char  cls[24];
		float take;
	} dmg_cls[24];
	int		ndmg_cls;
	int		token_holders;
	qboolean walk;
	int		walk_cell; // the cell the walk is on (kept, not re-read from the position, which flips between layers)
	float	walk_speed;
	int		walk_n;
	int		stuck_fighting, nudged;
	int		stop_count[NUM_TYPES][12];
} dir;

static mon_t *mons;
static int	  mons_cap;

static uint32_t Rnd (void)
{
	dir.rng ^= dir.rng << 13;
	dir.rng ^= dir.rng >> 17;
	dir.rng ^= dir.rng << 5;
	return dir.rng;
}

static float Frand (void)
{
	return (float)(Rnd () & 0xffffff) / (float)0x1000000;
}

static double MissionTime (void)
{
	return (dir.ended ? dir.t_end : sv.qcvm.time) - dir.t0; // (console commands run outside the VM)
}

/* ---------------------------------------------------------------------------------------------
 * Telemetry
 * ------------------------------------------------------------------------------------------ */

static char jbuf[2048];
static int	jlen;

static void J_Add (const char *fmt, ...) FUNC_PRINTF (1, 2);
static void J_Add (const char *fmt, ...)
{
	va_list args;
	va_start (args, fmt);
	int n = q_vsnprintf (jbuf + jlen, sizeof (jbuf) - jlen, fmt, args);
	va_end (args);
	if (n > 0)
		jlen = q_min (jlen + n, (int)sizeof (jbuf) - 1);
}

static void J_Begin (const char *type)
{
	jlen = 0;
	J_Add ("{\"type\":\"%s\",\"t\":%.2f", type, MissionTime ());
}

static void J_Str (const char *key, const char *value)
{
	if (!value)
	{
		J_Add (",\"%s\":null", key);
		return;
	}
	J_Add (",\"%s\":\"", key);
	for (const char *c = value; *c && jlen < (int)sizeof (jbuf) - 8; ++c)
	{
		if (*c == '"' || *c == '\\')
			jbuf[jlen++] = '\\';
		if ((unsigned char)*c >= 32)
			jbuf[jlen++] = *c;
	}
	jbuf[jlen++] = '"';
	jbuf[jlen] = 0;
}

static void J_Int (const char *key, long v)
{
	J_Add (",\"%s\":%ld", key, v);
}

static void J_Num (const char *key, double v, int digits)
{
	J_Add (",\"%s\":%.*f", key, digits, v);
}

static void J_End (void)
{
	if (jlen > 0)
	{
		jbuf[jlen] = 0;
		if (dir.file)
		{
			fprintf (dir.file, "%s}\n", jbuf);
			fflush (dir.file);
		}
		Tel_SvDirectorRecord (jbuf); // the same record in the session's MCAP (telemetry.c), when one is open
	}
	jlen = 0;
}

static const char *MonsterClass (edict_t *ent)
{
	const char *kind = SV_Enemies_KindName (ent);
	return kind ? kind : PR_GetString (ent->v.classname);
}

/* ---------------------------------------------------------------------------------------------
 * Players, fields
 * ------------------------------------------------------------------------------------------ */

static int StandCell (const terrain_nav_t *nav, int cls, const float origin[3], const float mins[3], int down)
{
	const float feet[3] = {origin[0], origin[1], origin[2] + mins[2] + 8.0f};
	return Terrain_NavFindStand (nav, cls, feet, 1, down);
}

static void Players (const terrain_nav_t *nav)
{
	dir.nplayers = 0;
	for (int i = 0; i < svs.maxclients && dir.nplayers < DIR_MAX_PLAYERS; ++i)
	{
		client_t *c = &svs.clients[i];
		if (!c->active || !c->spawned || !c->edict || c->edict->free)
			continue;
		dplayer_t *p = &dir.pl[dir.nplayers];
		p->ent = c->edict;
		p->slot = i;
		p->alive = c->edict->v.health > 0;
		VectorAdd (c->edict->v.origin, c->edict->v.view_ofs, p->eye);
		p->cell0 = p->alive ? StandCell (nav, 0, c->edict->v.origin, c->edict->v.mins, 8) : -1;
		p->cell1 = -1;
		++dir.nplayers;
	}
}

static int LivePlayers (void)
{
	int n = 0;
	for (int i = 0; i < dir.nplayers; ++i)
		n += dir.pl[i].alive;
	return n;
}

static void FieldsFree (void)
{
	Terrain_NavFieldFree (&dir.near_f[0]);
	Terrain_NavFieldFree (&dir.near_f[1]);
	free (dir.obj);
	dir.obj = NULL;
	dir.near_nav = NULL;
	dir.near_count = dir.obj_count = 0;
	dir.obj_key = -1;
}


// The near fields: path cost from the nearest living player, for walkers (class 0) and wide bodies (1).
static void FieldsRefresh (terrain_nav_t *nav, unsigned version, qboolean force)
{
	if (!force && qcvm->time < dir.field_t + 1.0 && version == dir.field_version)
		return;
	if (dir.near_nav != nav || dir.near_count != nav->count || dir.near_f[0].dist == NULL)
	{
		FieldsFree ();
		Terrain_NavFieldInit (nav, &dir.near_f[0]);
		Terrain_NavFieldInit (nav, &dir.near_f[1]);
		dir.near_nav = nav;
		dir.near_count = nav->count;
		dir.obj_key = -1;
	}
	const double began = Sys_DoubleTime ();
	const int	 max_cost = (int)ceilf (director_max.value / DIR_PATH_UNIT) + 12;
	for (int cls = 0; cls < 2; ++cls)
	{
		int seeds[DIR_MAX_PLAYERS], n = 0;
		for (int i = 0; i < dir.nplayers; ++i)
		{
			if (!dir.pl[i].alive)
				continue;
			const int cell = cls == 0 ? dir.pl[i].cell0 : StandCell (nav, cls, dir.pl[i].ent->v.origin, dir.pl[i].ent->v.mins, 8);
			if (cls == 1)
				dir.pl[i].cell1 = cell;
			if (cell >= 0)
				seeds[n++] = cell;
		}
		Terrain_NavFloodNear (nav, cls, seeds, n, &dir.near_f[cls], max_cost);
	}
	{
		int top = 0;
		for (int i = 0; i < dir.near_f[0].num_touched; ++i)
			top = q_max (top, (int)dir.near_f[0].dist[dir.near_f[0].touched[i]]);
		walk_isolated = top < (int)(director_min.value / DIR_PATH_UNIT);
	}
	const double ms = (Sys_DoubleTime () - began) * 1000.0;
	dir.flood_ms += ms;
	dir.flood_max = q_max (dir.flood_max, ms);
	++dir.floods;
	dir.field_t = qcvm->time;
	dir.field_version = version;
}

// Objective: the nearest undefeated survey target, or the beacon once both are down.
static void ObjectiveRefresh (terrain_nav_t *nav, qboolean force)
{
	unsigned dead;
	int		 targets[2], beacon;
	if (!SV_Terrain_KarstState (&dead, targets, &beacon))
		return;
	const int key = (int)(dead & 3);
	const terrain_op_t *ops;
	const unsigned	  nops = (unsigned)SV_Terrain_OpLog (&ops);
	if (!force && key == dir.obj_key && dir.obj && (nops == dir.obj_ops || qcvm->time < dir.obj_t + 15.0))
		return;
	const double began = Sys_DoubleTime ();
	if (!dir.obj || dir.obj_count != nav->count)
	{
		free (dir.obj);
		dir.obj = (uint16_t *)malloc ((size_t)nav->count * sizeof (uint16_t));
		dir.obj_count = nav->count;
	}
	int seeds[3], n = 0;
	if ((dead & 3) == 3)
	{
		edict_t *b = EDICT_NUM (beacon);
		seeds[n++] = StandCell (nav, 0, b->v.origin, vec3_origin, 8);
	}
	else
		for (int i = 0; i < 2; ++i)
			if (!(dead & (1u << i)))
			{
				edict_t *t = EDICT_NUM (targets[i]);
				if (!t->free)
					seeds[n++] = StandCell (nav, 0, t->v.origin, t->v.mins, 8);
			}
	Terrain_NavFlood (nav, 0, seeds, n, dir.obj);
	dir.obj_key = key;
	dir.obj_t = qcvm->time;
	dir.obj_ops = nops;
	dir.obj_ms = (Sys_DoubleTime () - began) * 1000.0;
}

// How near the party is to the objective in grid cost (smallest of the living players'), or -1.
static int PartyObjective (void)
{
	int best = -1;
	if (!dir.obj)
		return -1;
	for (int i = 0; i < dir.nplayers; ++i)
		if (dir.pl[i].alive && dir.pl[i].cell0 >= 0 && dir.obj[dir.pl[i].cell0] != TERRAIN_NAV_FAR)
			if (best < 0 || dir.obj[dir.pl[i].cell0] < best)
				best = dir.obj[dir.pl[i].cell0];
	return best;
}

/* ---------------------------------------------------------------------------------------------
 * Monsters: tracking and the type table
 * ------------------------------------------------------------------------------------------ */

static mon_t *MonOf (edict_t *ent)
{
	const int num = NUM_FOR_EDICT (ent);
	if (num >= mons_cap)
	{
		const int cap = q_max (num + 1, qcvm->num_edicts + 64);
		mons = (mon_t *)realloc (mons, cap * sizeof (*mons));
		memset (mons + mons_cap, 0, (cap - mons_cap) * sizeof (*mons));
		mons_cap = cap;
	}
	mon_t *m = &mons[num];
	if (m->ent != ent)
		memset (m, 0, sizeof (*m)), m->ent = ent;
	return m;
}

static qboolean ModelPrecached (const char *name)
{
	for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], name))
			return true;
	return false;
}

static qboolean IsElf (const dtype_t *ty)
{
	// the progs' soldier, enforcer and ogre are dressed as elves while the cave is festive; only a robot (an
	// enforcer the engine took over) is not one
	return ty->adopt < 2 && (!strcmp (ty->classname, "monster_army") || !strcmp (ty->classname, "monster_ogre") ||
							 !strcmp (ty->classname, "monster_enforcer"));
}

/*
The threat an awake monster adds. A director monster carries its type's cost; a roster (or any other)
monster is priced by the same table, through its type name (an adopted robot, saucer or yeti) or its
classname, plus the progs' monsters the director never spawns (the ogre and the other elves).
*/
static float ThreatCost (const mon_t *m, edict_t *ed)
{
	if (m->managed)
		return m->cost;
	const char *kind = SV_Enemies_KindName (ed);
	const char *cls = PR_GetString (ed->v.classname);
	for (int i = 0; i < NUM_TYPES; ++i)
		if (kind ? !strcmp (kind, dtypes[i].name) : (dtypes[i].adopt < 0 && !strcmp (cls, dtypes[i].classname)))
			return (float)dtypes[i].cost;
	static const struct { const char *classname; int cost; } others[] = {
		{"monster_ogre", 30}, {"monster_ogre_marksman", 30}, {"monster_army", 8}, {"monster_enforcer", 12}, {"monster_wizard", 12},
		{"monster_zombie", 8}, {"monster_shambler", 145}, {"monster_shalrath", 60}, {"monster_tarbaby", 20}, {"monster_fish", 4},
	};
	for (size_t i = 0; i < sizeof (others) / sizeof (*others); ++i)
		if (!strcmp (cls, others[i].classname))
			return (float)others[i].cost;
	return 20.0f; // anything else: the flat price every roster monster had before
}

static qboolean IsObjective (edict_t *ent)
{
	int targets[2], beacon;
	if (SV_Terrain_KarstState (NULL, targets, &beacon) && (NUM_FOR_EDICT (ent) == targets[0] || NUM_FOR_EDICT (ent) == targets[1]))
		return true;
	const char *cls = PR_GetString (ent->v.classname);
	return strstr (cls, "boss") || strstr (cls, "oldone") || strstr (cls, "worm") || ent->v.targetname != 0;
}

/* ---------------------------------------------------------------------------------------------
 * Exposure and spots
 * ------------------------------------------------------------------------------------------ */

static qboolean ExposedTo (dplayer_t *p, const float spot[3], const float mins[3], const float maxs[3])
{
	for (int k = 0; k < 3; ++k)
	{
		float pt[3] = {spot[0], spot[1], spot[2] + (k == 0 ? mins[2] + 6.0f : k == 1 ? (mins[2] + maxs[2]) * 0.5f : maxs[2] - 6.0f)};
		trace_t tr = SV_Move (p->eye, vec3_origin, vec3_origin, pt, MOVE_NOMONSTERS, p->ent);
		if (tr.fraction >= 1.0f)
			return true;
	}
	return false;
}

static qboolean Exposed (const float spot[3], const float mins[3], const float maxs[3])
{
	for (int i = 0; i < dir.nplayers; ++i)
		if (dir.pl[i].alive && ExposedTo (&dir.pl[i], spot, mins, maxs))
			return true;
	return false;
}

static float NearestPlayer (const float p[3])
{
	float best = 1e30f;
	for (int i = 0; i < dir.nplayers; ++i)
		if (dir.pl[i].alive)
		{
			vec3_t d;
			VectorSubtract (p, dir.pl[i].ent->v.origin, d);
			best = q_min (best, VectorLength (d));
		}
	return best;
}

// A spot for this type near a grid cell centre: floor under a walker, open air for a flyer. False when the
// body does not fit there.
static qboolean SpotAt (const dtype_t *ty, const float centre[3], float out[3])
{
	const float *mins = ty->mins, *maxs = ty->maxs;
	if (ty->habitat == HAB_FLY)
	{
		for (int up = 48; up >= 0; up -= 16)
		{
			float p[3] = {centre[0], centre[1], centre[2] + (float)up};
			trace_t tr = SV_Move (p, (float *)mins, (float *)maxs, p, MOVE_NORMAL, qcvm->edicts);
			if (!tr.startsolid && !tr.allsolid && !Terrain_BoxOverlaps (terrain_active, p, mins, maxs))
			{
				VectorCopy (p, out);
				return true;
			}
		}
		return false;
	}
	float top[3] = {centre[0], centre[1], centre[2] + 40.0f}, bottom[3] = {centre[0], centre[1], centre[2] - 64.0f};
	trace_t tr = SV_Move (top, (float *)mins, (float *)maxs, bottom, MOVE_NOMONSTERS, qcvm->edicts);
	const float normal = q_max (SV_Terrain_MonsterFloorNormal (), 0.7f);
	if (tr.startsolid || tr.allsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < normal)
		return false;
	VectorCopy (tr.endpos, out);
	out[2] += 1.0f;
	if (Terrain_BoxOverlaps (terrain_active, out, mins, maxs))
		return false;
	tr = SV_Move (out, (float *)mins, (float *)maxs, out, MOVE_NORMAL, qcvm->edicts);
	return !tr.startsolid && !tr.allsolid;
}

/*
A place for one group of this type: a cell of the near field inside the ring, on the wanted side of the
party (side: 0 ahead, 1 behind, -1 either), unseen by every player and not close to one or to the start
room. Fills the anchor and the path distance. False when the tries ran out.
*/
// The walking-grid class of the body (the engine's WalkClass: wide or tall is class 1); flyers use class 0.
static int TypeClass (const dtype_t *ty)
{
	if (ty->habitat == HAB_FLY)
		return 0;
	return ty->maxs[0] - ty->mins[0] > 40.0f || ty->maxs[2] - ty->mins[2] > 72.0f;
}

static cvar_t holdout_pacing = {"terrain_holdout_pacing", "1", CVAR_NONE};	  // 1: one scheduler for the drill holdout's defense; 0: the swarm, build groups and top-ups as before
static cvar_t holdout_warn = {"terrain_holdout_warn", "4", CVAR_NONE};		  // seconds of drill time a wave is announced ahead
static cvar_t holdout_settle = {"terrain_holdout_settle", "4", CVAR_NONE};	  // no top-up this close to a stage change, and a stage's own wave this long after it
static cvar_t holdout_recover = {"terrain_holdout_recover", "12", CVAR_NONE}; // seconds after the drill is through before the return and the chase
static cvar_t holdout_path_max = {"terrain_holdout_path_max", "1400", CVAR_NONE}; // farthest lane spawn, path units
static qboolean HoldLaneOk (const float centre[3], int lane);

static int anchor_why[10]; // why candidate cells were refused: field, ring, stand, side, near, start, spot, exposed, attempts, calls

static qboolean FindAnchor (terrain_nav_t *nav, const dtype_t *ty, int side, float out[3], float *path_units, int *side_out)
{
	const int			cls = TypeClass (ty);
	terrain_navfield_t *f = &dir.near_f[cls];
	++anchor_why[9];
	if (walk_isolated && ty->habitat == HAB_FLY && dir.nplayers > 0)
	{
		// The party stands where nothing walks to: flyers come through the air at the ring's straight distance.
		for (int attempt = 0; attempt < 40; ++attempt)
		{
			const dplayer_t *pl = &dir.pl[Rnd () % (uint32_t)dir.nplayers];
			if (!pl->alive)
				continue;
			const float a = Frand () * 2.0f * (float)M_PI, r = director_min.value + Frand () * q_max (0.0f, q_min (director_max.value, 1500.0f) - director_min.value);
			float		centre[3] = {pl->ent->v.origin[0] + cosf (a) * r, pl->ent->v.origin[1] + sinf (a) * r, pl->ent->v.origin[2] + (Frand () - 0.3f) * 300.0f}, spot[3];
			if (!SpotAt (ty, centre, spot) || NearestPlayer (spot) < director_near.value || Exposed (spot, ty->mins, ty->maxs))
				continue;
			VectorCopy (spot, out);
			*path_units = r;
			*side_out = -1;
			return true;
		}
		return false;
	}
	if (!f->num_touched || !f->dist)
	{
		++anchor_why[0];
		return false;
	}
	const int	pobj = PartyObjective ();
	const float lo = director_min.value / DIR_PATH_UNIT;
	float		hi = director_max.value / DIR_PATH_UNIT;
	if (hold_lane_cur)
		hi = q_min (hi, holdout_path_max.value / DIR_PATH_UNIT); // a defense's lane is a short walk, so a wave arrives while it matters
	for (int attempt = 0; attempt < 70; ++attempt)
	{
		const int cell = f->touched[Rnd () % (uint32_t)f->num_touched];
		const float cost = (float)f->dist[cell];
		++anchor_why[8];
		if (cost < lo || cost > hi || cost >= TERRAIN_NAV_FAR)
		{
			++anchor_why[1];
			continue;
		}
		if (!(nav->flags[cell] & (TERRAIN_NAV_STAND << cls)))
		{
			++anchor_why[2];
			continue;
		}
		int cell_side = -1; // 0 ahead, 1 behind, -1 neither (or unknown)
		if (dir.obj && pobj >= 0 && dir.obj[cell] != TERRAIN_NAV_FAR)
			cell_side = dir.obj[cell] + 8 < pobj ? 0 : dir.obj[cell] > pobj + 8 ? 1 : -1;
		if (side >= 0 && cell_side != side)
		{
			++anchor_why[3];
			continue;
		}
		float centre[3], spot[3];
		Terrain_NavCellCenter (nav, cell, centre);
		if (hold_lane_cur && !HoldLaneOk (centre, hold_lane_cur))
		{
			++anchor_why[3];
			continue;
		}
		if (NearestPlayer (centre) < director_near.value)
		{
			++anchor_why[4];
			continue;
		}
		if (dir.have_start)
		{
			vec3_t d;
			VectorSubtract (centre, dir.start, d);
			if (VectorLength (d) < 600.0f)
			{
				++anchor_why[5];
				continue;
			}
		}
		if (!SpotAt (ty, centre, spot))
		{
			++anchor_why[6];
			continue;
		}
		if (NearestPlayer (spot) < director_near.value || Exposed (spot, ty->mins, ty->maxs))
		{
			++anchor_why[7];
			continue;
		}
		VectorCopy (spot, out);
		*path_units = cost * DIR_PATH_UNIT;
		*side_out = cell_side;
		return true;
	}
	return false;
}

/* ---------------------------------------------------------------------------------------------
 * Kill drops: a backpack built the way the progs' DropBackpack builds one (BackpackTouch, removed after two
 * minutes), with a little of the ammunition the killer's weapons use. Not a map item, so the coop ammo
 * respawn (world.c, item_* ammo classnames only) never refills it. Telemetry calls these pickups "drop".
 * ------------------------------------------------------------------------------------------ */

static cvar_t drop_chance = {"terrain_drop_chance", "0.65", CVAR_NONE}; // share of kills that leave a backpack (0 is off; scales up dynamically when low on ammo)
static cvar_t drop_ratio = {"terrain_drop_ratio", "0.90", CVAR_NONE};	 // ammo damage a kill gives back per point of the monster's health, on average

#define MAX_DROPS 64
static struct
{
	int	  edict;
	float nextthink; // the removal time it was given: a reused edict does not match
} drops[MAX_DROPS];
static int		drops_next, drops_made, drops_units[4];
static uint32_t drop_rng;

static float DropRand (void)
{
	drop_rng ^= drop_rng << 13;
	drop_rng ^= drop_rng >> 17;
	drop_rng ^= drop_rng << 5;
	return (float)(drop_rng & 0xffffff) / (float)0x1000000;
}

// Telemetry: true when ent is a backpack this file dropped for a kill.
qboolean SV_Director_IsKillDrop (const edict_t *ent)
{
	const int e = NUM_FOR_EDICT ((edict_t *)ent);
	for (int i = 0; i < MAX_DROPS; ++i)
		if (drops[i].edict == e && drops[i].nextthink == ent->v.nextthink)
			return true;
	return false;
}

static qboolean SelfDropper (const char *cls)
{
	// the progs' own death functions already drop these (shells for the grunt, rockets for the ogre)
	return !strcmp (cls, "monster_army") || !strcmp (cls, "monster_ogre") || !strcmp (cls, "monster_ogre_marksman");
}

static qboolean Drop_ResolveProgs (dfunction_t **touch_out, dfunction_t **remove_out, int *model_out)
{
	static dfunction_t *touch, *remove;
	static int			model_index;
	static void		   *funcs_of;
	if (funcs_of != qcvm->functions)
	{
		funcs_of = qcvm->functions;
		touch = ED_FindFunction ("BackpackTouch");
		remove = ED_FindFunction ("SUB_Remove");
		model_index = 0;
		for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
			if (!strcmp (sv.model_precache[i], "progs/backpack.mdl"))
				model_index = i;
	}
	*touch_out = touch;
	*remove_out = remove;
	*model_out = model_index;
	return touch && remove && model_index;
}

static edict_t *Drop_SpawnBackpack (const float origin[3], int kind, int units, float toss_spread)
{
	dfunction_t *touch, *remove;
	int			 model_index;
	if (!Drop_ResolveProgs (&touch, &remove, &model_index))
		return NULL;
	edict_t		*item = ED_Alloc ();
	const vec3_t mins = {-16, -16, 0}, maxs = {16, 16, 56};
	vec3_t		 at;
	VectorCopy (origin, at);
	for (int k = 0; k < 4; ++k)
	{
		vec3_t p = {origin[0], origin[1], origin[2] + 24.0f * (float)k};
		if (!terrain_active || !Terrain_BoxOverlaps (terrain_active, p, mins, maxs))
		{
			VectorCopy (p, at);
			break;
		}
	}
	item->v.classname = PR_SetEngineString ("item_backpack");
	VectorCopy (at, item->v.origin);
	item->v.ammo_shells = kind == 0 ? (float)units : 0.0f;
	item->v.ammo_nails = kind == 1 ? (float)units : 0.0f;
	item->v.ammo_rockets = kind == 2 ? (float)units : 0.0f;
	item->v.ammo_cells = kind == 3 ? (float)units : 0.0f;
	item->v.items = 0; // no weapon in it: BackpackTouch keeps the player's
	item->v.velocity[0] = (-0.5f + DropRand ()) * toss_spread;
	item->v.velocity[1] = (-0.5f + DropRand ()) * toss_spread;
	item->v.velocity[2] = 280.0f;
	item->v.flags = FL_ITEM;
	item->v.solid = SOLID_TRIGGER;
	item->v.movetype = MOVETYPE_TOSS;
	item->v.model = PR_SetEngineString ("progs/backpack.mdl");
	item->v.modelindex = model_index;
	VectorCopy (mins, item->v.mins);
	VectorCopy (maxs, item->v.maxs);
	VectorSubtract (maxs, mins, item->v.size);
	item->v.touch = touch - qcvm->functions;
	item->v.think = remove - qcvm->functions;
	item->v.nextthink = (float)qcvm->time + 120.0f;
	SV_LinkEdict (item, false);
	drops[drops_next].edict = NUM_FOR_EDICT (item);
	drops[drops_next].nextthink = item->v.nextthink;
	drops_next = (drops_next + 1) % MAX_DROPS;
	++drops_made;
	drops_units[kind] += units;
	return item;
}

static void KillDrop (mon_t *m, edict_t *ed)
{
	const float chance = CLAMP (0.0f, drop_chance.value, 1.0f), ratio = q_max (drop_ratio.value, 0.0f);
	if (chance <= 0.0f || ratio <= 0.0f || m->health0 <= 0.0f || SelfDropper (PR_GetString (ed->v.classname)))
		return;
	// who it is for: the killer (the progs make the attacker the enemy), else the nearest player
	edict_t *pl = PROG_TO_EDICT (ed->v.enemy);
	if (pl == qcvm->edicts || pl->free || !((int)pl->v.flags & FL_CLIENT))
	{
		pl = NULL;
		float best = 1e30f;
		for (int i = 0; i < dir.nplayers; ++i)
		{
			vec3_t d;
			VectorSubtract (dir.pl[i].ent->v.origin, ed->v.origin, d);
			if (dir.pl[i].alive && VectorLength (d) < best)
			{
				best = VectorLength (d);
				pl = dir.pl[i].ent;
			}
		}
		if (!pl)
			return;
	}
	// which ammunition: one the player's weapons use, the emptier the likelier; dynamically scale up when running low
	static const float per_unit[4] = {24.0f, 9.0f, 100.0f, 30.0f}, full[4] = {100.0f, 200.0f, 100.0f, 100.0f}, base[4] = {1.0f, 1.0f, 0.75f, 0.75f};
	static const int   lo[4] = {4, 10, 2, 5}, hi[4] = {24, 50, 8, 20};
	const int		   items = (int)pl->v.items;
	const qboolean	   has[4] = {true, (items & (IT_NAILGUN | IT_SUPER_NAILGUN)) != 0, (items & (IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER)) != 0, (items & IT_LIGHTNING) != 0};
	const float		   have[4] = {pl->v.ammo_shells, pl->v.ammo_nails, pl->v.ammo_rockets, pl->v.ammo_cells};
	float			   w[4], total = 0.0f, fill_sum = 0.0f;
	int				   owned = 0;
	for (int i = 0; i < 4; ++i)
	{
		const float f = CLAMP (0.0f, have[i] / full[i], 1.0f);
		w[i] = has[i] ? base[i] * (0.12f + (1.0f - f) * (1.0f - f)) : 0.0f;
		total += w[i];
		if (has[i])
		{
			fill_sum += f;
			++owned;
		}
	}
	const float avg_fill = owned > 0 ? fill_sum / (float)owned : 1.0f;
	const float scarcity = CLAMP (0.0f, (0.45f - avg_fill) / 0.45f, 1.0f); // 0 when stocked, 1 when dry
	const float eff_chance = CLAMP (0.0f, chance + (1.0f - chance) * scarcity, 1.0f);
	if (DropRand () >= eff_chance)
		return;
	int	  kind = 0;
	float r = DropRand () * total;
	for (int i = 0; i < 4; ++i)
	{
		if (r < w[i])
		{
			kind = i;
			break;
		}
		r -= w[i];
	}
	// how much: on average ratio x its health in damage, boosted up to 1.85x when the player is running dry
	const float eff_ratio = ratio * (1.0f + 0.85f * scarcity);
	const float want = eff_ratio * m->health0 / eff_chance / per_unit[kind];
	int			units = (int)want + (DropRand () < want - floorf (want) ? 1 : 0);
	units = CLAMP (lo[kind], units, hi[kind]);

	vec3_t	 base_at = {ed->v.origin[0], ed->v.origin[1], ed->v.origin[2] - 24.0f};
	edict_t *item = Drop_SpawnBackpack (base_at, kind, units, 200.0f);
	if (!item)
		return;
	static const char *const ammo_names[4] = {"shells", "nails", "rockets", "cells"};
	J_Begin ("drop");
	J_Int ("id", m->managed ? m->id : 0);
	J_Str ("class", MonsterClass (ed));
	J_Int ("director", m->managed);
	J_Num ("hp", m->health0, 0);
	J_Str ("ammo", ammo_names[kind]);
	J_Int ("n", units);
	J_Int ("edict", NUM_FOR_EDICT (item));
	J_End ();
}

// Post-hold resupply: drops tailored ammo backpacks beside a cleared beacon for the crew's emptiest pools.
void SV_Director_DropSupply (const float pos[3], int count)
{
	if (!sv.active || count <= 0)
		return;
	static const float full[4] = {100.0f, 200.0f, 100.0f, 100.0f};
	static const int   pack_units[4] = {14, 32, 5, 14};
	float			   min_fill[4] = {1.0f, 1.0f, 1.0f, 1.0f};
	qboolean		   any_has[4] = {true, false, false, false};
	for (int i = 0; i < svs.maxclients; ++i)
	{
		client_t *c = &svs.clients[i];
		if (!c->active || !c->spawned || !c->edict || c->edict->free || c->edict->v.health <= 0)
			continue;
		edict_t		  *pl = c->edict;
		const int	   items = (int)pl->v.items;
		const qboolean has[4] = {true, (items & (IT_NAILGUN | IT_SUPER_NAILGUN)) != 0, (items & (IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER)) != 0, (items & IT_LIGHTNING) != 0};
		const float	   have[4] = {pl->v.ammo_shells, pl->v.ammo_nails, pl->v.ammo_rockets, pl->v.ammo_cells};
		for (int a = 0; a < 4; ++a)
			if (has[a])
			{
				any_has[a] = true;
				min_fill[a] = q_min (min_fill[a], CLAMP (0.0f, have[a] / full[a], 1.0f));
			}
	}
	int order[4] = {0, 1, 2, 3};
	for (int a = 0; a < 4; ++a)
		for (int b = a + 1; b < 4; ++b)
		{
			const float sa = any_has[order[a]] ? min_fill[order[a]] : 2.0f;
			const float sb = any_has[order[b]] ? min_fill[order[b]] : 2.0f;
			if (sb < sa)
			{
				const int t = order[a];
				order[a] = order[b];
				order[b] = t;
			}
		}
	for (int k = 0; k < count; ++k)
	{
		const int	kind = order[k % 4];
		const float ang = (float)k * 2.1f + 0.5f;
		vec3_t		spot = {pos[0] + cosf (ang) * 36.0f, pos[1] + sinf (ang) * 36.0f, pos[2] + 16.0f};
		Drop_SpawnBackpack (spot, kind, pack_units[kind], 160.0f);
	}
}

/* ---------------------------------------------------------------------------------------------
 * Sounds: movement sounds of awake monsters that are on the move (so a player hears them coming before he
 * sees them), a cue where a burst's group arrives, and the swarm warning. All go out through SV_StartSound,
 * the normal sound path, with normal attenuation (the warning excepted), so the clients play them through
 * Steam Audio like any other. id1 samples stand in until there are real ones. No terrain occlusion.
 * ------------------------------------------------------------------------------------------ */

static cvar_t snd_steps = {"terrain_monster_steps", "1", CVAR_NONE};					  // 0: no movement sounds
static cvar_t snd_steps_volume = {"terrain_monster_steps_volume", "1", CVAR_NONE};	  // times each class's volume below
static cvar_t snd_steps_interval = {"terrain_monster_steps_interval", "0.9", CVAR_NONE}; // seconds between one monster's sounds (jittered)
static cvar_t snd_steps_max = {"terrain_monster_steps_max", "4", CVAR_NONE};			  // movement sounds a director tick (0.2 s) at most
static cvar_t snd_cues = {"terrain_director_cues", "1", CVAR_NONE};					  // 0: no cue where a burst's group spawns
static cvar_t snd_cue_volume = {"terrain_director_cue_volume", "1", CVAR_NONE};
static cvar_t snd_warn_volume = {"terrain_director_warn_volume", "0.5", CVAR_NONE}; // the swarm warning (heard everywhere); 1 was the old level

typedef struct
{
	const char *match;		// a director type name, else a classname
	const char *step;		// the movement sound, NULL for none
	float		step_vol;
	const char *idle;		// every third sound, NULL for none
	float		idle_vol;
	const char *cue;		// a burst's arrival
} msound_t;

static const msound_t msounds[] = {
	{"fiend", "demon/dland2.wav", 0.35f, "demon/idle1.wav", 0.5f, "demon/sight2.wav"},
	{"monster_demon1", "demon/dland2.wav", 0.35f, "demon/idle1.wav", 0.5f, "demon/sight2.wav"},
	{"dog", "player/land.wav", 0.25f, "dog/idle.wav", 0.45f, "dog/dsight.wav"},
	{"monster_dog", "player/land.wav", 0.25f, "dog/idle.wav", 0.45f, "dog/dsight.wav"},
	{"knight", "player/land.wav", 0.3f, "knight/idle.wav", 0.4f, "knight/ksight.wav"},
	{"monster_knight", "player/land.wav", 0.3f, "knight/idle.wav", 0.4f, "knight/ksight.wav"},
	{"hellknight", "player/land2.wav", 0.35f, "hknight/idle.wav", 0.45f, "hknight/sight1.wav"},
	{"monster_hell_knight", "player/land2.wav", 0.35f, "hknight/idle.wav", 0.45f, "hknight/sight1.wav"},
	{"monster_ogre", "player/land2.wav", 0.35f, "ogre/ogdrag.wav", 0.45f, "ogre/ogwake.wav"},
	{"saucer", NULL, 0.0f, "wizard/widle1.wav", 0.4f, "wizard/wsight.wav"},
	{"robot0", "player/land2.wav", 0.35f, "enforcer/idle1.wav", 0.4f, "enforcer/sight1.wav"},
	{"robot1", "player/land2.wav", 0.45f, "enforcer/idle1.wav", 0.4f, "enforcer/sight1.wav"},
	{"robot2", NULL, 0.0f, "enforcer/idle1.wav", 0.4f, "enforcer/sight1.wav"},
	{"yeti", "player/land2.wav", 0.5f, "shambler/sidle.wav", 0.5f, "shambler/ssight.wav"},
	{NULL, "player/land.wav", 0.3f, NULL, 0.0f, NULL}, // anything else
};
#define NUM_MSOUNDS ((int)(sizeof (msounds) / sizeof (msounds[0])))
static qboolean msound_have[NUM_MSOUNDS][3]; // step, idle, cue precached
static int		snd_count[4], snd_reported[4]; // steps, idles, cues, warnings (totals; the telemetry takes them per second)

static const msound_t *MonsterSound (const mon_t *m, edict_t *ed, int *index)
{
	const char *kind = m->managed ? dtypes[m->type].name : SV_Enemies_KindName (ed);
	const char *cls = PR_GetString (ed->v.classname);
	int			i;
	for (i = 0; i < NUM_MSOUNDS - 1; ++i)
		if (!strcmp (msounds[i].match, kind ? kind : cls))
			break;
	*index = i;
	return &msounds[i];
}

static void PrecacheSounds (void)
{
	memset (msound_have, 0, sizeof (msound_have));
	for (int i = 0; i < NUM_MSOUNDS; ++i)
	{
		const char *names[3] = {msounds[i].step, msounds[i].idle, msounds[i].cue};
		for (int k = 0; k < 3; ++k)
			if (names[k] && COM_FileExists (va ("sound/%s", names[k]), NULL))
			{
				SV_Precache_Sound (names[k]);
				msound_have[i][k] = true;
			}
	}
}

static int SoundVolume (float vol, float scale)
{
	return CLAMP (0, (int)(vol * q_max (scale, 0.0f) * 255.0f + 0.5f), 255);
}

// One cue where a burst's group came out (on its first monster, so the clients place it there).
static void GroupCue (mon_t *m)
{
	int				i;
	const msound_t *ms = MonsterSound (m, m->ent, &i);
	const int		vol = SoundVolume (1.0f, snd_cue_volume.value);
	if (!snd_cues.value || !ms->cue || !msound_have[i][2] || !vol)
		return;
	SV_StartSound (m->ent, NULL, 0, ms->cue, vol, 1.0f);
	++snd_count[2];
}

// Telemetry, once a second: the sounds started since the last call (steps, idles, cues, warnings).
void SV_Director_TelSounds (int out[4])
{
	for (int i = 0; i < 4; ++i)
	{
		out[i] = snd_count[i] - snd_reported[i];
		snd_reported[i] = snd_count[i];
	}
}

/*
The movement sounds, each tick: awake monsters that moved since their last sound and are within earshot of
a living player, nearest first, at most terrain_monster_steps_max of them. Each monster waits about
terrain_monster_steps_interval seconds between sounds; every third one is its idle (a growl, a breath).
*/
static void MonsterSounds (void)
{
	if (!snd_steps.value || snd_steps_max.value < 1.0f)
		return;
	const float interval = q_max (snd_steps_interval.value, 0.2f);
	enum
	{
		MAXC = 64
	};
	mon_t *cand[MAXC];
	float  cand_d[MAXC];
	int	   n = 0;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts && e < mons_cap; ++e)
	{
		mon_t	*m = &mons[e];
		edict_t *ed = m->ent;
		if (!ed || ed != EDICT_NUM (e) || ed->free || ed->v.health <= 0 || !ed->v.enemy || !((int)ed->v.flags & FL_MONSTER))
			continue;
		if (qcvm->time < m->step_at)
			continue;
		vec3_t d;
		VectorSubtract (ed->v.origin, m->step_from, d);
		const qboolean moved = VectorLength (d) >= 24.0f;
		VectorCopy (ed->v.origin, m->step_from);
		if (!moved)
		{
			m->step_at = qcvm->time + 0.3; // standing still: look again soon
			continue;
		}
		const float npd = NearestPlayer (ed->v.origin);
		if (npd > 1200.0f || npd < 1.0f)
		{
			m->step_at = qcvm->time + interval;
			continue;
		}
		if (n < MAXC)
		{
			cand[n] = m;
			cand_d[n++] = npd;
		}
	}
	for (int i = 1; i < n; ++i) // nearest first
		for (int j = i; j > 0 && cand_d[j] < cand_d[j - 1]; --j)
		{
			float  td = cand_d[j];
			mon_t *tm = cand[j];
			cand_d[j] = cand_d[j - 1];
			cand[j] = cand[j - 1];
			cand_d[j - 1] = td;
			cand[j - 1] = tm;
		}
	const int most = (int)snd_steps_max.value;
	for (int k = 0; k < n && k < most; ++k)
	{
		mon_t	*m = cand[k];
		int		 i;
		const msound_t *ms = MonsterSound (m, m->ent, &i);
		const unsigned jitter = ((unsigned)NUM_FOR_EDICT (m->ent) * 2654435761u) ^ ((unsigned)m->stepn * 40503u); // (not the director's own random numbers)
		m->step_at = qcvm->time + interval * (0.75f + 0.5f * (float)(jitter % 1024u) / 1023.0f);
		const qboolean idle = ms->idle && msound_have[i][1] && ((++m->stepn % 3) == 0 || !ms->step || !msound_have[i][0]);
		const char	  *sample = idle ? ms->idle : (ms->step && msound_have[i][0]) ? ms->step : NULL;
		const int	   vol = SoundVolume (idle ? ms->idle_vol : ms->step_vol, snd_steps_volume.value);
		if (!sample || !vol)
			continue;
		SV_StartSound (m->ent, NULL, 0, sample, vol, 1.0f);
		++snd_count[idle ? 1 : 0];
	}
}

/* ---------------------------------------------------------------------------------------------
 * Spawning
 * ------------------------------------------------------------------------------------------ */

static void SaveSelf (int *self, int *other)
{
	*self = pr_global_struct->self;
	*other = pr_global_struct->other;
}

static void RestoreSelf (int self, int other)
{
	pr_global_struct->self = self;
	pr_global_struct->other = other;
}

// Runs the progs' spawn function for the type; NULL when it did not come out (the type is then off).
static edict_t *SpawnOne (int type, const float spot[3], float yaw)
{
	const dtype_t *ty = &dtypes[type];
	if (IsElf (ty))
		return NULL; // never: see the type table
	dfunction_t *func = ED_FindFunction (ty->classname);
	if (!func)
	{
		dir.avail[type] = false;
		return NULL;
	}
	int self, other;
	SaveSelf (&self, &other);
	edict_t *ed = ED_Alloc ();
	ed->v.classname = PR_SetEngineString (func->s_name ? PR_GetString (func->s_name) : ty->classname);
	VectorCopy (spot, ed->v.origin);
	ed->v.angles[1] = yaw;
	pr_global_struct->self = EDICT_TO_PROG (ed);
	pr_global_struct->time = qcvm->time;
	PR_ExecuteProgram (func - qcvm->functions);
	RestoreSelf (self, other);
	if (ed->free)
		return NULL;
	if (ty->adopt >= 0 && !SV_Enemies_Adopt (ed, ty->adopt))
	{
		// its look is not here: it would stay a plain scrag, shambler or (an elf) enforcer
		pr_global_struct->total_monsters -= 1.0f;
		ED_Free (ed);
		dir.avail[type] = false;
		return NULL;
	}
	if (ty->habitat == HAB_CRAWL && terrain_active)
		SV_Terrain_KarstFiend (ed);
	SV_Terrain_StuckClear (ed);
	return ed;
}

static void Wake (mon_t *m)
{
	edict_t *ed = m->ent;
	dfunction_t *found = ED_FindFunction ("FoundTarget");
	if (!found || ed->free || ed->v.health <= 0)
		return;
	edict_t *best = NULL;
	float	 best_d = 1e30f;
	for (int i = 0; i < dir.nplayers; ++i)
	{
		if (!dir.pl[i].alive)
			continue;
		vec3_t d;
		VectorSubtract (dir.pl[i].ent->v.origin, ed->v.origin, d);
		if (VectorLength (d) < best_d)
		{
			best_d = VectorLength (d);
			best = dir.pl[i].ent;
		}
	}
	if (!best)
		return;
	int self, other;
	SaveSelf (&self, &other);
	ed->v.enemy = EDICT_TO_PROG (best);
	pr_global_struct->self = EDICT_TO_PROG (ed);
	pr_global_struct->time = qcvm->time;
	PR_ExecuteProgram (found - qcvm->functions);
	RestoreSelf (self, other);
	m->woken = true;
	m->awake_since = qcvm->time;
}

static float GroupYaw (const float spot[3])
{
	// facing the nearest player
	edict_t *best = NULL;
	float	 best_d = 1e30f;
	for (int i = 0; i < dir.nplayers; ++i)
	{
		vec3_t d;
		VectorSubtract (dir.pl[i].ent->v.origin, spot, d);
		if (VectorLength (d) < best_d)
		{
			best_d = VectorLength (d);
			best = dir.pl[i].ent;
		}
	}
	if (!best)
		return 0;
	return anglemod (atan2f (best->v.origin[1] - spot[1], best->v.origin[0] - spot[0]) * (180.0f / (float)M_PI));
}

static void OnSpawned (mon_t *m, int type, int gid, const char *reason, float path, int side)
{
	const dtype_t *ty = &dtypes[type];
	m->managed = true;
	m->type = type;
	m->id = ++dir.next_id;
	m->cost = (float)ty->cost;
	m->health0 = m->ent->v.health;
	m->born = qcvm->time;
	q_strlcpy (m->reason, reason, sizeof (m->reason));
	VectorCopy (m->ent->v.origin, m->anchor);
	VectorCopy (m->ent->v.origin, m->spawn_pos);
	m->still_since = qcvm->time;
	++dir.spawned[type];
	++dir.live;
	++dir.live_by_type[type];
	++dir.spawn_second_n;
	J_Begin ("spawn");
	J_Int ("id", m->id);
	J_Str ("kind", ty->name);
	J_Str ("class", MonsterClass (m->ent));
	J_Int ("cost", ty->cost);
	J_Int ("path", (long)(path + 0.5f));
	J_Str ("side", side == 0 ? "ahead" : side == 1 ? "behind" : "mid");
	J_Int ("exposed", 0);
	J_Str ("reason", reason);
	J_Int ("group", gid);
	J_Add (",\"pos\":[%.0f,%.0f,%.0f]", m->ent->v.origin[0], m->ent->v.origin[1], m->ent->v.origin[2]);
	J_Int ("live", dir.live);
	J_End ();
}

// One group of type `type`, near a found anchor. Returns the number made.
static int SpawnGroup (terrain_nav_t *nav, int type, int side, const char *reason)
{
	const dtype_t *ty = &dtypes[type];
	float		   anchor[3], path;
	int			   got_side;
	if (!FindAnchor (nav, ty, side, anchor, &path, &got_side) && !(side >= 0 && FindAnchor (nav, ty, -1, anchor, &path, &got_side)))
		return 0;
	const int want = ty->gmin + (int)(Rnd () % (uint32_t)(ty->gmax - ty->gmin + 1));
	const int gid = ++dir.group_id;
	int		  made = 0;
	vec3_t	  spots[8];
	for (int attempt = 0; attempt < want * 6 && made < want && made < 8 && dir.live < (int)director_max_live.value; ++attempt)
	{
		float spot[3];
		if (!made && !attempt)
			VectorCopy (anchor, spot);
		else
		{
			const float a = Frand () * 2.0f * (float)M_PI, r = 50.0f + Frand () * 110.0f;
			float		centre[3] = {anchor[0] + cosf (a) * r, anchor[1] + sinf (a) * r, anchor[2]};
			if (ty->habitat != HAB_FLY)
				centre[2] += 8.0f;
			if (!SpotAt (ty, centre, spot))
				continue;
			vec3_t d;
			VectorSubtract (spot, anchor, d);
			if (VectorLength (d) > 200.0f || NearestPlayer (spot) < director_near.value || Exposed (spot, ty->mins, ty->maxs))
				continue;
		}
		qboolean crowded = false;
		for (int i = 0; i < made; ++i)
		{
			vec3_t d;
			VectorSubtract (spot, spots[i], d);
			if (VectorLength (d) < 56.0f)
				crowded = true;
		}
		if (crowded)
			continue;
		edict_t *ed = SpawnOne (type, spot, GroupYaw (spot));
		if (!ed)
		{
			if (!dir.avail[type])
				break;
			continue;
		}
		VectorCopy (spot, spots[made]);
		++made;
		OnSpawned (MonOf (ed), type, gid, reason, path, got_side);
		if (made == 1 && strcmp (reason, "build"))
			GroupCue (MonOf (ed)); // a swarm's or a wave's group: heard where it comes from
	}
	return made;
}

/* ---------------------------------------------------------------------------------------------
 * Choosing what to spawn
 * ------------------------------------------------------------------------------------------ */

static float Elapsed (void)
{
	return (float)MissionTime ();
}

static qboolean hold_heavy; // extraction defense: immediately unlock and weight tier-2 heavy/miniboss enemies

void SV_Director_HoldHeavy (qboolean heavy)
{
	hold_heavy = heavy;
}

static qboolean TypeAllowed (int type, qboolean event)
{
	const dtype_t *ty = &dtypes[type];
	if (!dir.avail[type] || dir.live_by_type[type] >= ty->live)
		return false;
	if (hold_heavy && event)
		return true;
	const float t = Elapsed ();
	const float need = ty->tier == 0 ? 0.0f : ty->tier == 1 ? 75.0f : 150.0f;
	return t >= (event ? need * 0.5f : need);
}

// A type by weight among the allowed ones whose group fits the room left (cost); -1 when none.
static int ChooseType (float room, qboolean event)
{
	int	  total = 0;
	int	  w[NUM_TYPES];
	for (int i = 0; i < NUM_TYPES; ++i)
	{
		w[i] = TypeAllowed (i, event) && dtypes[i].cost * dtypes[i].gmin <= room && (!walk_isolated || dtypes[i].habitat == HAB_FLY) ? dtypes[i].weight : 0;
		if (event && dtypes[i].tier >= 1)
			w[i] = w[i] * 2; // a swarm or a wave is not only rats
		if (hold_heavy && event && dtypes[i].tier >= 2)
			w[i] = w[i] * 5; // extraction finale: yeti, mechs, and vores lead the resistance
		total += w[i];
	}
	if (!total)
		return -1;
	int r = (int)(Rnd () % (uint32_t)total);
	for (int i = 0; i < NUM_TYPES; ++i)
	{
		if (r < w[i])
			return i;
		r -= w[i];
	}
	return -1;
}

static float SkillFactor (void)
{
	const int s = CLAMP (0, (int)skill.value, 3);
	return 0.7f + 0.3f * (float)s; // skill 1 is 1.0
}

/*
Difficulty. Hard is the pacing round's numbers, which S found "a good hard mode" over 13 missions: the cvars
above unchanged. Normal is a more restful mission of the same shape (S, 2026-12-21: x0.7 and 40 s were still
"quite aggressive": the 40 s ran while the last peak was still being fought):
- the threat target x0.65: the director stops adding groups sooner;
- RELAX x1.8 (25 s -> 45 s), and its clock stands still, for up to RELAX_WAIT, until the fight is nearly over;
- the quiet start x1.75 (35 s) and the swarm clock x1.67 (300 s); the swarm waits while another beat or fight is on;
- beats (swarm, wave, return leg, chase) x0.75 on top of the lower target, so about half the hard burst:
  a solo swarm is 2 groups instead of 5, the first wave 2 instead of 3.
Spawn rules, types and tiers are the same at both levels.
*/
static const struct
{
	const char *name;
	float		target, relax, burst, quiet, swarm;
	float		rest; // the breather starts once the pressure is under this share of the target; 0: at once, fight or no fight
} difficulties[] = {
	{"normal", 0.65f, 1.35f, 0.75f, 1.75f, 1.67f, 0.4f},
	{"hard", 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f},
};

#define RELAX_WAIT 18.0 // seconds a breather's clock waits for the fight to end, at most

static int Difficulty (void)
{
	const char *s = director_difficulty.string;
	if (!q_strcasecmp (s, "hard") || !strcmp (s, "1"))
		return 1;
	return 0; // "normal", "0" and anything else
}

const char *SV_Director_DifficultyName (void)
{
	return difficulties[Difficulty ()].name;
}

static void Director_Difficulty_cb (cvar_t *var)
{
	(void)var;
	Con_Printf ("director: difficulty %s (threat target x%.2f, relax x%.2f, bursts x%.2f)\n", difficulties[Difficulty ()].name,
		difficulties[Difficulty ()].target, difficulties[Difficulty ()].relax, difficulties[Difficulty ()].burst);
}

static double SwarmPeriod (void)
{
	return q_max (director_swarm.value * difficulties[Difficulty ()].swarm, 40.0f);
}

static float TargetThreat (void)
{
	// Smooth across momentary teammate deaths in co-op so a single down does not halve a hold's threat budget
	const int floor_n = dir.nplayers >= 2 ? dir.nplayers : 1;
	const int n = q_max (1, q_max (LivePlayers (), (LivePlayers () + floor_n + 1) / 2));
	return q_max (director_budget.value, 0.0f) * difficulties[Difficulty ()].target * SkillFactor () * (55.0f + 28.0f * (float)(n - 1));
}

/* ---------------------------------------------------------------------------------------------
 * Phases and beats
 * ------------------------------------------------------------------------------------------ */

static void SetPhase (int phase, const char *why)
{
	if (phase == dir.phase)
		return;
	dir.phase_secs[dir.phase] += qcvm->time - dir.phase_t;
	J_Begin ("phase");
	J_Str ("from", phase_names[dir.phase]);
	J_Str ("to", phase_names[phase]);
	J_Str ("why", why);
	J_Num ("pressure", dir.pressure, 1);
	J_Num ("threat", dir.threat, 1); // the awake monsters' part of the pressure (the rest is recent damage)
	J_Num ("target", dir.target, 1);
	J_Int ("live", dir.live);
	J_End ();
	if (dir.phase == PH_RELAX && phase == PH_BUILD)
		++dir.cycles;
	dir.phase = phase;
	dir.phase_t = qcvm->time;
	if (phase == PH_BUILD)
		dir.build_since = qcvm->time;
	if (phase == PH_PEAK)
		dir.peak_end = qcvm->time + director_peak.value;
	if (phase == PH_RELAX)
	{
		dir.relax_end = qcvm->time + director_relax.value * difficulties[Difficulty ()].relax;
		dir.relax_wait = RELAX_WAIT;
	}
}

static void AddBurst (const char *reason, float cost, int side)
{
	if (dir.nbursts >= MAX_BURSTS)
		return;
	burst_t *b = &dir.bursts[dir.nbursts++];
	memset (b, 0, sizeof (*b));
	cost *= difficulties[Difficulty ()].burst;
	q_strlcpy (b->reason, reason, sizeof (b->reason));
	b->groups_left = q_max (2, (int)ceilf (cost / 30.0f));
	b->side = side;
	b->next = qcvm->time;
	b->expire = qcvm->time + 25.0;
	J_Begin ("burst");
	J_Str ("reason", reason);
	J_Int ("groups", b->groups_left);
	J_Num ("cost", cost, 0);
	J_End ();
}

static void AddBurstLane (const char *reason, float cost, int side, int lane)
{
	const int before = dir.nbursts;
	AddBurst (reason, cost, side);
	if (dir.nbursts > before)
		dir.bursts[dir.nbursts - 1].lane = lane;
}

static void CenterPrintAll (const char *text)
{
	for (int i = 0; i < svs.maxclients; ++i)
	{
		client_t *c = &svs.clients[i];
		if (!c->active || !c->spawned || c->message.overflowed || c->message.cursize + (int)strlen (text) + 4 > c->message.maxsize / 2)
			continue;
		MSG_WriteByte (&c->message, svc_centerprint);
		MSG_WriteString (&c->message, text);
	}
}

static const char *warn_sound;

static void SoundAll (const char *sample)
{
	if (!sample)
		return;
	for (int i = 0; i < dir.nplayers; ++i)
	{
		const int vol = SoundVolume (1.0f, snd_warn_volume.value);
		if (vol)
		{
			SV_StartSound (dir.pl[i].ent, NULL, 0, sample, vol, 0.0f);
			++snd_count[3];
		}
	}
}

static void SwarmWarn (void)
{
	CenterPrintAll ("Something is coming\nGet ready");
	SoundAll (warn_sound);
	J_Begin ("swarm_warn");
	J_Num ("due", dir.next_swarm - dir.t0, 1);
	J_End ();
	dir.warned = true;
}

static void SwarmGo (void)
{
	++dir.swarms;
	J_Begin ("swarm");
	J_Int ("n", dir.swarms);
	J_End ();
	AddBurst ("swarm", 2.2f * dir.target, 2); // one group from each side, alternating
	SetPhase (PH_PEAK, "swarm");
	dir.peak_end = qcvm->time + director_peak.value + 8.0;
}


/* ---------------------------------------------------------------------------------------------
 * Holdout pacing (see hold_t)
 * ------------------------------------------------------------------------------------------ */

static const char *const lane_names[2][2] = {{"west", "east"}, {"south", "north"}};

static const char *LaneName (int lane)
{
	if (!hold.lanes_ok || lane <= 0)
		return "any";
	return lane == 3 ? "both" : lane_names[hold.axis][lane - 1];
}

static qboolean HoldLaneOk (const float centre[3], int lane)
{
	if (!hold.lanes_ok || lane < 1 || lane > 2)
		return true;
	const float d = centre[hold.axis] - hold.drill[hold.axis];
	return lane == 1 ? d <= -128.0f : d >= 128.0f;
}

static qboolean HoldOwns (void)
{
	return hold.on || hold.pursuit_wait || (hold.seen && qcvm->time < hold.end_t + q_max (holdout_recover.value, 0.0f));
}

static void HoldLog (const char *what, const char *why)
{
	J_Begin ("hold_sched");
	J_Str ("what", what);
	J_Str ("why", why);
	J_Num ("active", hold.active, 1);
	J_Int ("stage", hold.stage);
	J_Int ("wave", hold.nwaves);
	J_Str ("lane", LaneName (hold.lane));
	J_End ();
}

// The two lanes: of the walkable cells the party's near field reaches at the spawn distances, the two sides of the
// drill (on the x axis, else y) that both have approaches. A lane needs a few cells or the waves go to any side.
static void HoldPickLanes (terrain_nav_t *nav)
{
	terrain_navfield_t *f = &dir.near_f[0];
	int					cnt[2][2] = {{0, 0}, {0, 0}};
	hold.lanes_done = true;
	hold.lanes_ok = false;
	if (f->num_touched && f->dist)
	{
		const float lo = director_min.value / DIR_PATH_UNIT, hi = q_min (director_max.value, holdout_path_max.value) / DIR_PATH_UNIT;
		for (int i = 0; i < f->num_touched; ++i)
		{
			const int	cell = f->touched[i];
			const float cost = (float)f->dist[cell];
			if (cost < lo || cost > hi || cost >= TERRAIN_NAV_FAR || !(nav->flags[cell] & TERRAIN_NAV_STAND))
				continue;
			float c[3];
			Terrain_NavCellCenter (nav, cell, c);
			for (int ax = 0; ax < 2; ++ax)
			{
				const float d = c[ax] - hold.drill[ax];
				if (d <= -128.0f)
					++cnt[ax][0];
				else if (d >= 128.0f)
					++cnt[ax][1];
			}
		}
	}
	const int m0 = q_min (cnt[0][0], cnt[0][1]), m1 = q_min (cnt[1][0], cnt[1][1]);
	hold.axis = m1 > m0 ? 1 : 0;
	hold.lane_cells[0] = cnt[hold.axis][0];
	hold.lane_cells[1] = cnt[hold.axis][1];
	hold.lanes_ok = q_max (m0, m1) >= 6;
	J_Begin ("hold_lanes");
	J_Str ("axis", hold.axis ? "y" : "x");
	J_Int ("ok", hold.lanes_ok);
	J_Int ("cells_neg", hold.lane_cells[0]);
	J_Int ("cells_pos", hold.lane_cells[1]);
	J_Add (",\"x_neg_pos\":[%d,%d],\"y_neg_pos\":[%d,%d]", cnt[0][0], cnt[0][1], cnt[1][0], cnt[1][1]);
	J_Str ("lane_a", lane_names[hold.axis][0]);
	J_Str ("lane_b", lane_names[hold.axis][1]);
	J_End ();
}

static void HoldPlan (int kind, double at, float mult)
{
	hold.pending = true;
	hold.warned = false;
	hold.kind = kind;
	hold.at = at;
	hold.mult = mult;
	hold.lane = 1 + (hold.stage - 1) % 3; // west, east, both by stage: a top-up comes from the side its stage's wave did
	hold.warn_at = q_max (at - q_max (holdout_warn.value, 0.0f), hold.active);
	q_snprintf (hold.reason, sizeof (hold.reason), "hold%d_%s_%s", hold.stage, kind ? "top" : "wave", LaneName (hold.lane));
	HoldLog ("planned", kind ? va ("top-up %.0f s of drill time after the last wave", at - hold.active) :
						 va ("stage wave %.0f s after the stage change", at - hold.stage_t0));
}

static void HoldWarn (void)
{
	const char *lname = LaneName (hold.lane);
	const char *from = !strcmp (lname, "both") ? "from both sides" : !strcmp (lname, "any") ? "from all sides" : va ("from the %s", lname);
	q_snprintf (hold.warn_text, sizeof (hold.warn_text), "INCOMING %s", from);
	CenterPrintAll (va ("Wave %d of %d\n%s", hold.stage, hold.stages, hold.warn_text));
	SoundAll (warn_sound);
	hold.warned = true;
	hold.warn_shown = qcvm->time;
	J_Begin ("hold_warn");
	J_Str ("reason", hold.reason);
	J_Str ("lane", LaneName (hold.lane));
	J_Num ("lead", hold.at - hold.active, 1);
	J_Int ("stage", hold.stage);
	J_End ();
}

static void HoldFire (void)
{
	if (dir.nbursts)
	{
		if (hold.active < hold.at + 8.0)
		{
			if (!hold.due_since)
			{
				hold.due_since = 1;
				HoldLog ("deferred", "an earlier burst is still placing its groups");
			}
			return;
		}
		HoldLog ("cleared", "an earlier burst still unfinished 8 s after the next wave was due");
		dir.nbursts = 0;
	}
	hold.due_since = 0;
	++dir.waves;
	++hold.nwaves;
	AddBurstLane (hold.reason, hold.mult * q_max (dir.target, TargetThreat ()), 1, hold.lane);
	HoldLog ("fired", hold.kind ? "top-up due" : "stage wave due");
	hold.pending = false;
	hold.warn_text[0] = 0;
	// the next top-up: one gap after this wave, but not within a few seconds of the stage's end or of the drill's
	const double gap = Cvar_VariableValue ("mission_hold_topup");
	if (gap <= 0)
		return;
	const double cand = hold.active + q_max (gap, 5.0), stage_end = hold.stage_t0 + hold.stage_len, settle = q_max (holdout_settle.value, 0.0f);
	if (cand > stage_end - settle)
		HoldLog ("topup dropped", va ("it would land within %.0f s of the stage change", settle));
	else if (hold.end_active - cand < 6.0)
		HoldLog ("topup dropped", "the drill is nearly through");
	else
		HoldPlan (1, cand, 0.8f * (float)q_max (Cvar_VariableValue ("mission_hold_waves"), 0.0));
}

static void HoldRun (terrain_nav_t *nav)
{
	if (!hold.on)
		return;
	if (!hold.lanes_done)
		HoldPickLanes (nav);
	if (hold.need_main)
	{
		hold.need_main = false;
		const double at = hold.stage_t0 + q_max (holdout_settle.value, 0.0f);
		if (hold.stage_size <= 0)
			HoldLog ("skipped", "no wave size (mission_hold_waves 0)");
		else if (hold.end_active - at < 6.0)
			HoldLog ("skipped", "the drill is nearly through");
		else
			HoldPlan (0, at, hold.stage_size);
	}
	if (!hold.pending)
		return;
	if (!hold.warned && hold.active >= hold.warn_at)
		HoldWarn ();
	if (hold.warned && hold.active >= hold.at)
		HoldFire ();
}

// The mission: a hold begins (the drill started). True when the pacing owns the defense from here.
qboolean SV_Director_HoldBegin (const float drill[3])
{
	if (!dir.active || dir.ended || !holdout_pacing.value)
		return false;
	memset (&hold, 0, sizeof (hold));
	hold.on = hold.seen = true;
	VectorCopy (drill, hold.drill);
	J_Begin ("hold_sched");
	J_Str ("what", "begin");
	J_Str ("why", "one scheduler: swarm, build groups and mission top-ups held; waves by drill seconds");
	J_Add (",\"drill\":[%.0f,%.0f,%.0f]", drill[0], drill[1], drill[2]);
	J_Num ("swarm_due_in", dir.next_swarm > 0 ? dir.next_swarm - qcvm->time : -1.0, 1);
	J_End ();
	return true;
}

// The mission: a stage begins. size is the stage's wave in threat targets.
void SV_Director_HoldStage (int stage, int stages, double total, double left, float size)
{
	if (!hold.on)
		return;
	if (hold.pending)
		HoldLog ("dropped", "the stage changed");
	hold.pending = hold.warned = false;
	hold.warn_text[0] = 0;
	hold.stage = stage;
	hold.stages = stages;
	hold.stage_len = total / (double)q_max (stages, 1);
	hold.stage_t0 = hold.active;
	hold.end_active = hold.active + left;
	hold.stage_size = size;
	hold.need_main = true;
	HoldLog ("stage", "stage change");
}

// The mission, every frame the hold runs: the drill seconds that passed (0 while stalled) and the seconds left.
void SV_Director_HoldTick (double active_dt, double left)
{
	if (!hold.on)
		return;
	hold.active += active_dt;
	hold.end_active = hold.active + left;
}

// The warning line for the countdown, empty when no wave is announced.
const char *SV_Director_HoldWarning (void)
{
	return hold.on && hold.warned ? hold.warn_text : "";
}

// The mission: the hold is over (the drill is through).
void SV_Director_HoldEnd (const char *why)
{
	if (!hold.on)
		return;
	hold.on = false;
	hold.pending = hold.warned = false;
	hold.warn_text[0] = 0;
	hold.end_t = qcvm->time;
	const double rec = q_max (holdout_recover.value, 0.0f);
	if (dir.next_swarm > 0 && dir.next_swarm < qcvm->time + rec + 20.0)
		dir.next_swarm = qcvm->time + rec + 20.0;
	HoldLog ("end", va ("%s: recovery %.0f s before the return and the chase", why, rec));
}

/* ---------------------------------------------------------------------------------------------
 * The tick
 * ------------------------------------------------------------------------------------------ */

static void Reclaim (mon_t *m, const char *why)
{
	edict_t *ed = m->ent;
	J_Begin ("reclaim");
	J_Int ("id", m->managed ? m->id : 0);
	J_Str ("kind", m->managed ? dtypes[m->type].name : MonsterClass (ed));
	J_Str ("class", MonsterClass (ed));
	J_Str ("why", why);
	J_Num ("alive", m->managed ? qcvm->time - m->born : 0.0, 1);
	{
		vec3_t d;
		VectorSubtract (ed->v.origin, m->spawn_pos, d);
		J_Num ("moved", m->managed ? VectorLength (d) : -1.0, 0);
	}
	J_Str ("stop", m->stop);
	if (m->managed && dtypes[m->type].habitat == HAB_CRAWL)
	{
		char dump[200];
		SV_Terrain_CrawlerDump (ed, dump, sizeof (dump));
		J_Str ("crawler", dump);
	}
	J_Int ("woken", m->woken);
	J_Int ("onground", ((int)ed->v.flags & FL_ONGROUND) != 0);
	J_Int ("exposed", 0);
	J_Int ("roster", !m->managed);
	J_End ();
	if (m->managed)
	{
		--dir.live;
		--dir.live_by_type[m->type];
		++dir.reclaimed[m->type];
	}
	++dir.reclaim_reason[!strcmp (why, "stuck") ? 0 : !strcmp (why, "far") ? 1 : 2];
	pr_global_struct->total_monsters -= 1.0f; // it was never killed: it leaves the count it joined
	SV_Terrain_CrawlerForget (ed);
	SV_Terrain_StuckClear (ed);
	ED_Free (ed);
	memset (m, 0, sizeof (*m)); // the slot may be handed out again
}

static qboolean RangedClass (const char *cls)
{
	return !strcmp (cls, "monster_army") || !strcmp (cls, "monster_enforcer") || !strcmp (cls, "monster_wizard") || !strcmp (cls, "monster_ogre") ||
		   !strcmp (cls, "monster_hell_knight") || !strcmp (cls, "monster_shambler") || !strcmp (cls, "monster_shalrath");
}

static const char *const stop_names[12] = {"", "lost_enemy", "off_grid", "no_field", "no_route", "at_goal_cell", "blocked_by_monster", "ledge_drop", "ledge_climb", "wedged", "route_idle",
	"crawler"};

// Why a monster that has stopped is not getting to the players: the stop classes of docs/director.md.
static int ClassifyStop (mon_t *m, edict_t *ed, char *detail, int dsize)
{
	detail[0] = 0;
	edict_t *enemy = PROG_TO_EDICT (ed->v.enemy);
	if (enemy == qcvm->edicts || enemy->free || !((int)enemy->v.flags & FL_CLIENT))
		return 1;
	if (m->managed && dtypes[m->type].habitat == HAB_CRAWL)
	{
		SV_Terrain_CrawlerDump (ed, detail, dsize);
		return 11;
	}
	terrain_walkprobe_t pr;
	if (!SV_Terrain_WalkProbe (ed, enemy, &pr))
		return 10;
	q_snprintf (detail, dsize, "cell %d field %d step %d stock %d", pr.cell, pr.field, pr.step, pr.stock);
	if (pr.cell < 0)
		return 2;
	if (pr.field < 0)
		return 3;
	if (pr.field == 0xffff)
		return 4;
	if (pr.field <= 3)
		return 5;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *o = EDICT_NUM (e);
		if (o == ed || o->free || o->v.health <= 0 || !((int)o->v.flags & FL_MONSTER))
			continue;
		vec3_t d;
		VectorSubtract (o->v.origin, ed->v.origin, d);
		if (VectorLength (d) < 56.0f)
			return 6;
	}
	if (pr.step == 2)
		return 7;
	if (pr.step == 3)
		return 8;
	if (pr.stuck_for > 0.0)
		return 9;
	return 10;
}

static void ScanMonsters (terrain_nav_t *nav)
{
	const float	  reclaim_s = q_max (director_reclaim.value, 1.0f);
	const float	  ring = director_max.value;
	float		  threat = 0.0f;
	int			  live = 0;
	int			  live_by[NUM_TYPES] = {0};
	edict_t		 *ranged[64];
	float		  ranged_d[64];
	int			  nranged = 0;
	static int	  attack_ofs = -2;
	if (attack_ofs == -2)
		attack_ofs = ED_FindFieldOffset ("attack_finished");
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		if (ed->free)
		{
			if (e < mons_cap && mons[e].ent == ed)
				mons[e].ent = NULL;
			continue;
		}
		mon_t *m = (e < mons_cap && mons[e].ent == ed) ? &mons[e] : NULL;
		const qboolean is_mon = ((int)ed->v.flags & FL_MONSTER) != 0;
		if (!m && !is_mon)
			continue;
		if (!m)
			m = MonOf (ed);
		if (m->reclaimed)
			continue;
		if (m->managed && !m->woken && qcvm->time > m->born + 0.4)
		{
			if (((int)ed->v.flags & FL_MONSTER) && ed->v.health > 0)
				Wake (m);
			else if (qcvm->time > m->born + 4.0 && ed->v.health > 0)
				Wake (m); // the progs never set its flag: wake it anyway
		}
		const qboolean dead = ed->v.health <= 0;
		if (dead && !m->dropped)
		{
			m->dropped = true;
			KillDrop (m, ed);
		}
		else if (!dead && !m->managed && ed->v.health > m->health0)
			m->health0 = ed->v.health; // a roster monster's health as first seen (a corpse seen first, e.g. after a reload, drops nothing)
		if (m->managed && dead)
		{
			if (!m->dead_logged)
			{
				m->dead_logged = true;
				m->died = qcvm->time;
				--dir.live;
				--dir.live_by_type[m->type];
				++dir.died[m->type];
				J_Begin ("death");
				J_Int ("id", m->id);
				J_Str ("kind", dtypes[m->type].name);
				J_Num ("alive", qcvm->time - m->born, 1);
				J_Num ("from_hit", m->first_hit > 0 ? qcvm->time - m->first_hit : -1.0, 1);
				J_Int ("arrived", m->arrived);
				J_End ();
			}
			else if (qcvm->time > m->died + 40.0 && !Exposed (ed->v.origin, ed->v.mins, ed->v.maxs))
			{
				SV_Terrain_CrawlerForget (ed);
				ED_Free (ed); // a corpse nobody sees: the entity list is finite
				memset (m, 0, sizeof (*m));
			}
			continue;
		}
		if (dead || !is_mon)
			continue;
		if (m->managed)
		{
			++live;
			++live_by[m->type];
			if (m->first_hit <= 0 && ed->v.health < m->health0 - 0.5f)
				m->first_hit = qcvm->time;
		}
		const float npd = NearestPlayer (ed->v.origin);
		const qboolean awake = ed->v.enemy != 0;
		// a flyer arrives at its firing distance: it hovers off and shoots rather than closing in
		const float arrive_at = m->managed && dtypes[m->type].habitat == HAB_FLY ? 800.0f : DIR_ARRIVE;
		if (m->managed && !m->arrived && npd < arrive_at)
		{
			m->arrived = true;
			dir.arrive_sum[m->type] += qcvm->time - m->born;
			++dir.arrived[m->type];
			J_Begin ("arrive");
			J_Int ("id", m->id);
			J_Str ("kind", dtypes[m->type].name);
			J_Num ("secs", qcvm->time - m->born, 1);
			if (hold.seen)
			{
				J_Add (",\"pos\":[%.0f,%.0f,%.0f]", ed->v.origin[0], ed->v.origin[1], ed->v.origin[2]);
				J_Int ("hold_d", (long)M_DistToDrill (ed->v.origin));
				J_Str ("reason", m->reason);
			}
			J_End ();
		}
		// where it is on the grid: threat counts the awake ones within the threat ring, reclaim the ones past the ring
		int cell = -1;
		float path = -1.0f;
		if (nav && dir.near_f[0].dist)
		{
			cell = StandCell (nav, 0, ed->v.origin, ed->v.mins, 2);
			if (cell >= 0 && dir.near_f[0].dist[cell] != TERRAIN_NAV_FAR)
				path = (float)dir.near_f[0].dist[cell] * DIR_PATH_UNIT;
		}
		if (director_trace.value && m->managed && qcvm->time >= m->trace_at + 1.0)
		{
			m->trace_at = qcvm->time;
			terrain_walkprobe_t pr = {-1, -1, 0, 0, 0.0, 0};
			if (dtypes[m->type].habitat == HAB_WALK || dtypes[m->type].habitat == HAB_WIDE)
				SV_Terrain_WalkProbe (ed, PROG_TO_EDICT (ed->v.enemy), &pr);
			J_Begin ("trace");
			J_Int ("id", m->id);
			J_Str ("kind", dtypes[m->type].name);
			J_Add (",\"pos\":[%.0f,%.0f,%.0f]", ed->v.origin[0], ed->v.origin[1], ed->v.origin[2]);
			J_Int ("npd", (long)npd);
			J_Int ("path", (long)path);
			J_Int ("cell", pr.cell);
			J_Int ("field", pr.field);
			J_Int ("step", pr.step);
			J_Int ("stock", pr.stock);
			J_Num ("stuck", pr.stuck_for, 1);
			J_Int ("onground", ((int)ed->v.flags & FL_ONGROUND) != 0);
			J_Int ("enemy", ed->v.enemy != 0);
			J_End ();
		}
		if (awake && (path >= 0.0f ? path : npd * 1.4f) <= DIR_THREAT_RING)
			threat += ThreatCost (m, ed);
		if (awake && nranged < 64 && ed->v.health > 0 && RangedClass (PR_GetString (ed->v.classname)) && npd < 1600.0f)
		{
			ranged[nranged] = ed;
			ranged_d[nranged++] = npd;
		}
		// reclaim: stuck, or past the ring from everybody, and in nobody's sight
		if (!awake || IsObjective (ed))
		{
			m->still_since = qcvm->time;
			m->far_since = 0;
			VectorCopy (ed->v.origin, m->anchor);
			continue;
		}
		if (!m->managed && !m->awake_since)
			m->awake_since = qcvm->time;
		vec3_t moved;
		VectorSubtract (ed->v.origin, m->anchor, moved);
		if (VectorLength (moved) > 48.0f)
		{
			VectorCopy (ed->v.origin, m->anchor);
			m->still_since = qcvm->time;
			m->stuck_first = 0.0;
		}
		double stuck = qcvm->time - m->still_since;
		if (npd < 160.0f || (m->managed && dtypes[m->type].habitat == HAB_FLY && npd < 800.0f))
			stuck = 0.0; // standing at somebody to hit them is not stuck, nor is a flyer hovering at its firing distance
		stuck = q_max (stuck, SV_Terrain_StuckFor (ed));
		stuck = q_max (stuck, SV_Terrain_CrawlerStall (ed) > 12.0 ? SV_Terrain_CrawlerStall (ed) : 0.0);
		const qboolean far = npd > ring || (cell >= 0 && dir.near_f[0].dist[cell] == TERRAIN_NAV_FAR && npd > ring * 0.7f);
		if (far)
		{
			if (!m->far_since)
				m->far_since = qcvm->time;
		}
		else
			m->far_since = 0;
		const double far_for = m->far_since ? qcvm->time - m->far_since : 0.0;
		// the generated roster is touched only for a real stall, and a far one only after a long while awake
		const qboolean want_stuck = stuck >= reclaim_s;
		const qboolean want_far = far_for >= (m->managed ? 10.0 : 25.0);
		if (!want_stuck && !want_far)
			continue;
		if (!m->managed && qcvm->time < m->awake_since + reclaim_s)
			continue;
		char detail[160];
		if (want_stuck && !m->stuck_first)
			m->stuck_first = qcvm->time;
		if (want_stuck && !m->stop_logged)
		{
			const int sc = ClassifyStop (m, ed, detail, sizeof (detail));
			q_strlcpy (m->stop, stop_names[sc], sizeof (m->stop));
			m->stop_logged = true;
			if (m->managed)
				++dir.stop_count[m->type][sc];
		}
		const qboolean seen = Exposed (ed->v.origin, ed->v.mins, ed->v.maxs);
		if (want_stuck && m->managed && (dtypes[m->type].habitat == HAB_WALK || dtypes[m->type].habitat == HAB_WIDE) && qcvm->time >= m->nudge_at + 2.5 &&
			m->nudges < (seen ? 8 : 2) && !(seen && RangedClass (PR_GetString (ed->v.classname)) && npd < 1500.0f))
		{
			// a hop toward the next route cell before anything is given up on
			m->nudge_at = qcvm->time;
			if (SV_Terrain_WalkNudge (ed, PROG_TO_EDICT (ed->v.enemy)))
			{
				++m->nudges;
				++dir.nudged;
				m->still_since = qcvm->time - reclaim_s + 1.5; // judged again soon
				VectorCopy (ed->v.origin, m->anchor);
				continue;
			}
		}
		if (seen)
		{
			if (!want_stuck)
				continue;
			// seen and stuck: never taken away. A shooter that can see them is fighting, which is not the failure;
			// the rest are given a hop toward the next route cell every few seconds.
			if (RangedClass (PR_GetString (ed->v.classname)) && npd < 1500.0f)
			{
				if (!m->stuck_visible_logged)
				{
					m->stuck_visible_logged = true;
					++dir.stuck_fighting;
					J_Begin ("stuck_fighting");
					J_Int ("id", m->managed ? m->id : 0);
					J_Str ("class", MonsterClass (ed));
					J_Num ("stuck", stuck, 1);
					J_End ();
				}
				continue;
			}
			if (!m->stuck_visible_logged && (qcvm->time - m->stuck_first) >= reclaim_s + 8.0 && m->nudges >= 2)
			{
				m->stuck_visible_logged = true;
				++dir.stuck_visible;
				J_Begin ("stuck_visible");
				J_Int ("id", m->managed ? m->id : 0);
				J_Str ("class", MonsterClass (ed));
				J_Str ("kind", m->managed ? dtypes[m->type].name : "roster");
				J_Str ("stop", m->stop);
				J_Int ("nudges", m->nudges);
				J_Num ("stuck", stuck, 1);
				J_End ();
			}
			continue;
		}
		Reclaim (m, want_stuck ? "stuck" : "far");
	}
	dir.live = 0;
	for (int i = 0; i < NUM_TYPES; ++i)
	{
		dir.live_by_type[i] = live_by[i];
		dir.live += live_by[i];
	}
	dir.threat = threat;
	// attack tokens: only the nearest few ranged monsters may start an attack; the rest are held back a
	// moment (attack_finished is the progs' own "not before" time, which CheckAttack honours)
	dir.token_holders = 0;
	const int tokens = (int)director_tokens.value;
	if (tokens > 0 && attack_ofs >= 0)
	{
		for (int i = 1; i < nranged; ++i) // insertion sort by distance
			for (int j = i; j > 0 && ranged_d[j] < ranged_d[j - 1]; --j)
			{
				float td = ranged_d[j];
				edict_t *te = ranged[j];
				ranged_d[j] = ranged_d[j - 1];
				ranged[j] = ranged[j - 1];
				ranged_d[j - 1] = td;
				ranged[j - 1] = te;
			}
		// the holders rotate: a different one of the near few leads every few seconds
		const int rot = nranged ? (int)(qcvm->time / 2.5) % nranged : 0;
		for (int i = 0; i < nranged; ++i)
		{
			const int rank = (i + nranged - rot) % nranged;
			if (rank < tokens)
			{
				++dir.token_holders;
				continue;
			}
			eval_t *val = GetEdictFieldValue (ranged[i], attack_ofs);
			if (val && val->_float < qcvm->time + 0.5f)
				val->_float = (float)qcvm->time + 0.5f;
		}
	}
}

static void DamageFlush (void)
{
	for (int i = 0; i < dir.ndmg; ++i)
	{
		J_Begin ("dmg");
		J_Int ("pid", dir.dmg[i].pid);
		J_Str ("by", dir.dmg[i].cls);
		J_Num ("take", dir.dmg[i].take, 0);
		J_End ();
	}
	dir.ndmg = 0;
}

static void PlayersWatch (void)
{
	static struct
	{
		edict_t *ent;
		qboolean dead;
	} seen[DIR_MAX_PLAYERS];
	for (int i = 0; i < dir.nplayers; ++i)
	{
		dplayer_t *p = &dir.pl[i];
		if (dir.test && p->ent->v.health > 0 && p->ent->v.health < 1000.0f)
			p->ent->v.health = 1000.0f;
		if (seen[i].ent != p->ent)
		{
			seen[i].ent = p->ent;
			seen[i].dead = p->ent->v.health <= 0;
		}
		if (!seen[i].dead && p->ent->v.health <= 0)
		{
			++dir.player_deaths;
			J_Begin ("player_death");
			J_Int ("pid", p->slot + 1);
			J_End ();
		}
		seen[i].dead = p->ent->v.health <= 0;
	}
}

static void ProcessBursts (terrain_nav_t *nav)
{
	for (int i = 0; i < dir.nbursts;)
	{
		burst_t *b = &dir.bursts[i];
		if (b->groups_left <= 0 || qcvm->time > b->expire)
		{
			dir.bursts[i] = dir.bursts[--dir.nbursts];
			continue;
		}
		++i;
		if (qcvm->time < b->next || dir.live >= (int)director_max_live.value)
			continue;
		if (dir.spawn_second_t + 1.0 <= qcvm->time)
		{
			dir.spawn_second_t = qcvm->time;
			dir.spawn_second_n = 0;
		}
		if (dir.spawn_second_n >= (int)q_max (director_rate.value, 1.0f))
			continue;
		const int side = b->side == 2 ? (b->made & 1) : b->side == -1 ? (Frand () < (dir.return_leg ? q_max (director_behind.value, 0.6f) : director_behind.value) ? 1 : 0) : b->side;
		const int type = ChooseType (1e9f, true);
		if (type < 0)
		{
			b->next = qcvm->time + 1.0;
			continue;
		}
		hold_lane_cur = hold.lanes_ok && b->lane ? (b->lane == 3 ? 1 + (b->made & 1) : b->lane) : 0;
		const int made = SpawnGroup (nav, type, side, b->reason);
		hold_lane_cur = 0;
		b->next = qcvm->time + (made ? 0.8 : 0.4);
		if (made)
		{
			++b->made;
			--b->groups_left;
		}
		else if (--b->groups_left < -20)
			b->groups_left = 0;
	}
}

static void Finish (const char *reason)
{
	if (!dir.active || dir.ended)
		return;
	dir.t_end = !strcmp (reason, "map_change") ? dir.last_tick : qcvm->time;
	dir.ended = true;
	dir.phase_secs[dir.phase] += dir.t_end - dir.phase_t;
	DamageFlush ();
	J_Begin ("footer");
	J_Str ("reason", reason);
	J_Num ("duration", MissionTime (), 1);
	J_Int ("cycles", dir.cycles);
	J_Int ("swarms", dir.swarms);
	J_Int ("waves", dir.waves);
	J_Int ("player_deaths", dir.player_deaths);
	J_Num ("damage", dir.dmg_total, 0);
	J_Int ("stuck_visible", dir.stuck_visible);
	J_Int ("stuck_fighting", dir.stuck_fighting);
	J_Int ("nudged", dir.nudged);
	J_Add (",\"phase_secs\":{\"build\":%.1f,\"peak\":%.1f,\"relax\":%.1f}", dir.phase_secs[0], dir.phase_secs[1], dir.phase_secs[2]);
	J_Add (",\"reclaim\":{\"stuck\":%d,\"far\":%d,\"other\":%d}", dir.reclaim_reason[0], dir.reclaim_reason[1], dir.reclaim_reason[2]);
	J_Add (",\"types\":{");
	for (int i = 0; i < NUM_TYPES; ++i)
		J_Add ("%s\"%s\":{\"spawned\":%d,\"arrived\":%d,\"died\":%d,\"reclaimed\":%d}", i ? "," : "", dtypes[i].name, dir.spawned[i], dir.arrived[i], dir.died[i],
			dir.reclaimed[i]);
	J_Add ("}");
	J_Add (",\"stops\":{");
	for (int i = 0; i < NUM_TYPES; ++i)
	{
		J_Add ("%s\"%s\":{", i ? "," : "", dtypes[i].name);
		int first = 1;
		for (int k = 1; k < 12; ++k)
			if (dir.stop_count[i][k])
			{
				J_Add ("%s\"%s\":%d", first ? "" : ",", stop_names[k], dir.stop_count[i][k]);
				first = 0;
			}
		J_Add ("}");
	}
	J_Add ("}");
	J_Add (",\"sounds\":{\"steps\":%d,\"idles\":%d,\"cues\":%d,\"warnings\":%d}", snd_count[0], snd_count[1], snd_count[2], snd_count[3]);
	J_Add (",\"drops\":{\"n\":%d,\"shells\":%d,\"nails\":%d,\"rockets\":%d,\"cells\":%d}", drops_made, drops_units[0], drops_units[1], drops_units[2], drops_units[3]);
	J_Add (",\"damage_by\":{");
	for (int i = 0; i < dir.ndmg_cls; ++i)
		J_Add ("%s\"%s\":%.0f", i ? "," : "", dir.dmg_cls[i].cls, dir.dmg_cls[i].take);
	J_Add ("}");
	J_Num ("frame_ms_mean", dir.frames ? dir.frame_sum * 1000.0 / (double)dir.frames : 0.0, 4);
	J_Num ("frame_ms_max", dir.frame_max * 1000.0, 3);
	J_Num ("flood_ms_mean", dir.floods ? dir.flood_ms / dir.floods : 0.0, 3);
	J_Num ("flood_ms_max", dir.flood_max, 3);
	J_Num ("objective_ms", dir.obj_ms, 3);
	J_End ();
	if (dir.file)
	{
		fclose (dir.file);
		dir.file = NULL;
	}
	Con_Printf ("director: mission ended (%s), telemetry in %s\n", reason, dir.path);
}

static void Begin (void)
{
	dir.active = true;
	dir.t0 = qcvm->time;
	dir.begun = Sys_DoubleTime ();
	dir.phase = PH_BUILD;
	dir.phase_t = qcvm->time;
	dir.build_since = qcvm->time;
	dir.next_group = qcvm->time + director_quiet.value * difficulties[Difficulty ()].quiet;
	dir.next_swarm = director_swarm.value > 0 ? qcvm->time + SwarmPeriod () : 0.0;
	dir.warned = false;
	memset (&hold, 0, sizeof (hold));
	dir.dead_seen = 0;
	if (dir.from_save)
	{
		// a reloaded save: the targets already down are not news, so their waves are not bought again
		unsigned dead = 0;
		SV_Terrain_KarstState (&dead, NULL, NULL);
		dir.dead_seen = dead;
		dir.return_leg = (dead & 3) == 3;
	}
	dir.rng = (terrain_active ? terrain_active->seed : 1u) * 2654435761u + 0x9e3779b9u;
	if (!dir.rng)
		dir.rng = 1;
	// the files: <gamedir>/flight/director-<seed>-<time>.jsonl, the flights' directory and one JSON object a line
	char dirpath[MAX_OSPATH], stamp[32];
	const time_t now = time (NULL);
	struct tm *tmv = localtime (&now);
	if (!tmv || !strftime (stamp, sizeof (stamp), "%Y%m%d-%H%M%S", tmv))
		q_strlcpy (stamp, "00000000-000000", sizeof (stamp));
	q_snprintf (dirpath, sizeof (dirpath), "%s/flight", com_gamedir);
	Sys_mkdir (dirpath);
	q_snprintf (dir.path, sizeof (dir.path), "%s/director-%u-%s.jsonl", dirpath, terrain_active ? terrain_active->seed : 0u, stamp);
	dir.file = Sys_fopen (dir.path, "wb");
	jlen = 0;
	J_Add ("{\"type\":\"header\",\"t\":0,\"schema\":1,\"kind\":\"director\"");
	J_Str ("engine", "vkQuake " VKQUAKE_VER_STRING " (Under the Workshop)");
	J_Str ("map", sv.name);
	J_Int ("seed", terrain_active ? (long)terrain_active->seed : 0);
	J_Int ("recipe", SV_Terrain_KarstState (NULL, NULL, NULL));
	J_Int ("skill", (int)skill.value);
	J_Int ("players", dir.nplayers);
	J_Int ("from_save", dir.from_save);
	J_Int ("dead_at_start", (long)dir.dead_seen);
	J_Str ("date", stamp);
	J_Str ("difficulty", difficulties[Difficulty ()].name);
	J_Add (",\"cvars\":{\"min\":%g,\"max\":%g,\"behind\":%g,\"relax\":%g,\"peak\":%g,\"swarm\":%g,\"reclaim\":%g,\"max_live\":%g,\"budget\":%g,\"tokens\":%g,\"rate\":%g,\"quiet\":%g,\"near\":%g}",
		director_min.value, director_max.value, director_behind.value, director_relax.value, director_peak.value, director_swarm.value,
		director_reclaim.value, director_max_live.value, director_budget.value, director_tokens.value, director_rate.value, director_quiet.value,
		director_near.value);
	J_Add (",\"types\":[");
	for (int i = 0; i < NUM_TYPES; ++i)
		J_Add ("%s{\"name\":\"%s\",\"cost\":%d,\"available\":%d}", i ? "," : "", dtypes[i].name, dtypes[i].cost, dir.avail[i]);
	J_Add ("]");
	J_End ();
	if (!dir.file)
		Con_Printf ("director: cannot write %s\n", dir.path);
	else
		Con_Printf ("director: mission started, telemetry in %s\n", dir.path);
}

static void Tick (void)
{
	unsigned	   version = 0;
	terrain_nav_t *nav = SV_Terrain_DirectorNav (&version);
	if (!nav)
		return;
	Players (nav);
	PlayersWatch (); // before the return below: a solo player's death leaves no live player, and must still be seen
	if (!LivePlayers ())
		return;
	if (!dir.active)
	{
		Begin ();
		dir.have_start = true;
		VectorCopy (dir.pl[0].ent->v.origin, dir.start);
	}
	const double dt = qcvm->time - dir.last_tick;
	dir.last_tick = qcvm->time;
	FieldsRefresh (nav, version, false);
	ObjectiveRefresh (nav, false);
	ScanMonsters (nav);
	MonsterSounds ();
	DamageFlush ();
	if (dt > 0 && dt < 5.0)
		dir.dmg_acc *= expf ((float)(-dt / 10.0));
	dir.target = TargetThreat ();
	dir.pressure = dir.dmg_acc * 0.6f + dir.threat;

	// beats from the mission: a target going down
	unsigned dead = 0;
	SV_Terrain_KarstState (&dead, NULL, NULL);
	if ((dead & 3) != (dir.dead_seen & 3))
	{
		const int was = __builtin_popcount (dir.dead_seen & 3), now = __builtin_popcount (dead & 3);
		dir.dead_seen = dead;
		J_Begin ("objective");
		J_Int ("down", now);
		J_Int ("mask", (int)(dead & 3));
		J_End ();
		ObjectiveRefresh (nav, true);
		if (now == 1 && was == 0)
		{
			++dir.waves;
			AddBurst ("wave1", 1.5f * dir.target, 1); // from behind
		}
		else if (now == 2)
		{
			++dir.waves;
			if (hold.seen)
			{
				hold.pursuit_wait = true; // a paced hold: the return and the chase come after the recovery window (below)
				HoldLog ("pursuit waits", "the drill's recovery window");
			}
			else
			{
				dir.return_leg = true;
				AddBurst ("return", 2.2f * dir.target, 0); // the galleries and tunnels toward the beacon fill up, unseen
				AddBurst ("chase", 1.2f * dir.target, 1);
				J_Begin ("return_leg");
				J_End ();
			}
		}
	}
	if (hold.pursuit_wait && !hold.on && qcvm->time >= hold.end_t + q_max (holdout_recover.value, 0.0f))
	{
		hold.pursuit_wait = false;
		dir.return_leg = true;
		AddBurst ("return", 2.2f * dir.target, 0);
		AddBurst ("chase", 1.2f * dir.target, 1);
		J_Begin ("return_leg");
		J_End ();
		HoldLog ("pursuit", "recovery over");
	}
	HoldRun (nav);

	// a swarm: the warning six seconds before, then the burst
	if (dir.next_swarm > 0 && HoldOwns ())
	{
		dir.next_swarm += dt; // the swarm clock stands still while the hold's scheduler (and the recovery after) owns the pacing
		dir.warned = false;
	}
	else if (dir.next_swarm > 0 && !dir.warned && difficulties[Difficulty ()].rest > 0.0f && (dir.nbursts || dir.pressure > 0.5f * dir.target))
		dir.next_swarm += dt; // one fight at a time
	else if (dir.next_swarm > 0)
	{
		if (!dir.warned && qcvm->time >= dir.next_swarm - 6.0)
			SwarmWarn ();
		if (dir.warned && qcvm->time >= dir.next_swarm)
		{
			SwarmGo ();
			dir.warned = false;
			dir.next_swarm = director_swarm.value > 0 ? qcvm->time + SwarmPeriod () : 0.0;
		}
	}

	const qboolean quiet = qcvm->time < dir.t0 + director_quiet.value * difficulties[Difficulty ()].quiet;
	switch (dir.phase)
	{
	case PH_BUILD:
		if (!quiet && qcvm->time >= dir.build_since + 5.0 && (dir.pressure >= dir.target || dir.live >= (int)director_max_live.value))
			SetPhase (PH_PEAK, dir.live >= (int)director_max_live.value ? "cap" : "target");
		else if (!quiet && qcvm->time >= dir.build_since + 60.0)
			SetPhase (PH_PEAK, "timeout");
		else if (!quiet && !HoldOwns () && qcvm->time >= dir.next_group && dir.live < (int)director_max_live.value)
		{
			if (dir.spawn_second_t + 1.0 <= qcvm->time)
			{
				dir.spawn_second_t = qcvm->time;
				dir.spawn_second_n = 0;
			}
			const float room = dir.target * 1.3f - dir.pressure;
			const int	type = ChooseType (room, false);
			const float share = dir.return_leg ? q_max (director_behind.value, 0.6f) : director_behind.value;
			if (type >= 0 && dir.spawn_second_n < (int)q_max (director_rate.value, 1.0f))
			{
				const int made = SpawnGroup (nav, type, Frand () < share ? 1 : 0, "build");
				dir.next_group = qcvm->time + (made ? 2.0 + 2.5 * Frand () : 0.6);
			}
			else
				dir.next_group = qcvm->time + 1.0;
		}
		break;
	case PH_PEAK:
		if (qcvm->time >= dir.peak_end && !dir.nbursts)
			SetPhase (PH_RELAX, "held");
		break;
	case PH_RELAX:
		if (dir.relax_wait > 0 && dir.pressure > difficulties[Difficulty ()].rest * dir.target && difficulties[Difficulty ()].rest > 0.0f)
		{
			dir.relax_end += dt;
			dir.relax_wait -= dt;
		}
		if (qcvm->time >= dir.relax_end)
			SetPhase (PH_BUILD, "relaxed");
		break;
	}
	if (!quiet)
		ProcessBursts (nav);
}

/*
Test only (director_walk): the first player is carried along the objective's distance field at a walking
pace, a cell centre at a time, so the monsters chasing it are not left behind by a jump. It is not physics.
Stops, and says so, within a few cells of the objective.
*/
static edict_t *FirstPlayer (void);

static void WalkStep (void)
{
	if (!dir.walk)
		return;
	edict_t *pl = FirstPlayer ();
	terrain_nav_t *nav = SV_Terrain_DirectorNav (NULL);
	static double said;
	const qboolean say_now = qcvm->time > said + 3.0;
	if (say_now)
		said = qcvm->time;
	if (!pl || !nav || !dir.obj || dir.obj_count != nav->count)
	{
		if (say_now)
			Con_Printf ("director_walk: waiting (player %d nav %d obj %d)\n", pl != NULL, nav != NULL, dir.obj != NULL);
		return;
	}
	if (dir.walk_cell < 0 || dir.walk_cell >= nav->count)
		dir.walk_cell = StandCell (nav, 0, pl->v.origin, pl->v.mins, 4);
	int cell = dir.walk_cell;
	if (say_now)
		Con_Printf ("director_walk: at %.0f %.0f %.0f cell %d objective cost %d\n", pl->v.origin[0], pl->v.origin[1], pl->v.origin[2], cell, cell >= 0 ? (int)dir.obj[cell] : -1);
	if (cell < 0)
		return;
	if (dir.obj[cell] != TERRAIN_NAV_FAR && dir.obj[cell] <= 4)
	{
		dir.walk = false;
		Con_Printf ("director_walk: at objective %d (cost %d)\n", ++dir.walk_n, dir.obj[cell]);
		return;
	}
	const int next = Terrain_NavNext (nav, 0, dir.obj, cell);
	if (next < 0)
	{
		dir.walk = false;
		Con_Printf ("director_walk: no route (cell %d)\n", cell);
		return;
	}
	float c[3];
	Terrain_NavCellCenter (nav, next, c);
	if (say_now)
	{
		float here[3];
		Terrain_NavCellCenter (nav, cell, here);
		Con_Printf ("director_walk: cell %d at %.0f %.0f %.0f next %d at %.0f %.0f %.0f drop %d climb %d obj %d -> %d\n", cell, here[0], here[1], here[2], next, c[0], c[1], c[2],
			Terrain_NavIsDrop (nav, cell, next), Terrain_NavIsClimb (nav, cell, next), dir.obj[cell], dir.obj[next]);
	}
	float to[3] = {c[0] - pl->v.origin[0], c[1] - pl->v.origin[1], 0};
	const float len = sqrtf (to[0] * to[0] + to[1] * to[1]);
	const float step = dir.walk_speed * (float)host_frametime;
	float		xy[2] = {c[0], c[1]};
	if (len > step && len > 0.01f)
	{
		xy[0] = pl->v.origin[0] + to[0] / len * step;
		xy[1] = pl->v.origin[1] + to[1] / len * step;
	}
	// the cell's own floor, not a trace: the grid's idea of the floor is what the monsters walk by
	const float tz = c[2] - TERRAIN_NAV_CELL * 0.5f - pl->v.mins[2] + 1.0f;
	float		dz = tz - pl->v.origin[2];
	dz = CLAMP (-step * 1.5f, dz, step * 1.5f);
	float to_pos[3] = {xy[0], xy[1], pl->v.origin[2] + dz};
	VectorCopy (to_pos, pl->v.origin);
	if (len <= step && fabsf (tz - to_pos[2]) < 2.0f)
		dir.walk_cell = next;
	pl->v.velocity[0] = pl->v.velocity[1] = pl->v.velocity[2] = 0;
	pl->v.flags = (int)pl->v.flags | FL_ONGROUND;
	SV_LinkEdict (pl, false);
}

static void Director_Walk_f (void)
{
	if (!sv.active || !dir.armed)
	{
		Con_Printf ("director_walk [speed|stop]: needs a Karst mission\n");
		return;
	}
	if (Cmd_Argc () > 1 && !strcmp (Cmd_Argv (1), "stop"))
		dir.walk = false;
	else
	{
		dir.walk = true;
		dir.walk_cell = -1;
		dir.walk_speed = Cmd_Argc () > 1 ? q_max (40.0f, (float)atof (Cmd_Argv (1))) : 240.0f;
	}
	Con_Printf ("director_walk: %s\n", dir.walk ? "walking along the objective field" : "stopped");
}

void SV_Director_Frame (void)
{
	if (!dir.armed || dir.ended || !terrain_director.value || !sv.active || sv.state != ss_active || sv_flight_phase)
		return;
	if (SV_Terrain_KarstComplete ())
	{
		if (dir.active)
			Finish ("complete");
		return;
	}
	WalkStep ();
	if (qcvm->time < dir.next_tick)
		return;
	dir.next_tick = qcvm->time + DIR_TICK;
	const double began = Sys_DoubleTime ();
	Tick ();
	const double spent = Sys_DoubleTime () - began;
	dir.frame_sum += spent;
	dir.frame_max = q_max (dir.frame_max, spent);
	++dir.frames;
}

void SV_Director_Damage (edict_t *ent)
{
	if (!dir.active || dir.ended || !sv.active)
		return;
	const int slot = NUM_FOR_EDICT (ent) - 1;
	if (slot < 0 || slot >= svs.maxclients)
		return;
	edict_t *a = PROG_TO_EDICT (ent->v.dmg_inflictor);
	for (int hop = 0; hop < 3; ++hop)
	{
		if ((int)a->v.flags & (FL_MONSTER | FL_CLIENT))
			break;
		edict_t *owner = PROG_TO_EDICT (a->v.owner);
		if (owner == qcvm->edicts || owner->free)
			break;
		a = owner;
	}
	const char *cls = ((int)a->v.flags & FL_CLIENT) ? "player" : a->v.classname ? MonsterClass (a) : "world";
	const float take = ent->v.dmg_take;
	dir.dmg_acc += take;
	dir.dmg_total += take;
	int i;
	for (i = 0; i < dir.ndmg_cls && strcmp (dir.dmg_cls[i].cls, cls); ++i)
		;
	if (i == dir.ndmg_cls && i < 24)
	{
		q_strlcpy (dir.dmg_cls[i].cls, cls, sizeof (dir.dmg_cls[i].cls));
		dir.dmg_cls[i].take = 0;
		++dir.ndmg_cls;
	}
	if (i < dir.ndmg_cls)
		dir.dmg_cls[i].take += take;
	for (i = 0; i < dir.ndmg && (strcmp (dir.dmg[i].cls, cls) || dir.dmg[i].pid != slot + 1); ++i)
		;
	if (i == dir.ndmg && i < 16)
	{
		q_strlcpy (dir.dmg[i].cls, cls, sizeof (dir.dmg[i].cls));
		dir.dmg[i].pid = slot + 1;
		dir.dmg[i].take = 0;
		++dir.ndmg;
	}
	if (i < dir.ndmg)
		dir.dmg[i].take += take;
}

/* ---------------------------------------------------------------------------------------------
 * Map hooks
 * ------------------------------------------------------------------------------------------ */

void SV_Director_NewMap (void)
{
	if (dir.active && !dir.ended)
		Finish ("map_change");
	if (dir.file)
		fclose (dir.file);
	FieldsFree ();
	free (mons);
	mons = NULL;
	mons_cap = 0;
	memset (&dir, 0, sizeof (dir));
	memset (&hold, 0, sizeof (hold));
	hold_heavy = false;
	warn_sound = NULL;
	memset (drops, 0, sizeof (drops));
	drops_next = drops_made = 0;
	memset (drops_units, 0, sizeof (drops_units));
}

// While the mission's entities spawn: the monsters the director may need are made once and removed, so their
// models and sounds are in the precache list before the level is running (a late precache is sent to the
// clients as an extra and logs a warning).
void SV_Director_MapLoad (void)
{
	if (!terrain_active || !terrain_director.value || !SV_Terrain_KarstState (NULL, NULL, NULL))
		return;
	dir.armed = true;
	dir.obj_key = -1;
	drop_rng = (terrain_active->seed ^ 0x5bd1e995u) * 2246822519u + 1u;
	if (!drop_rng)
		drop_rng = 1;
	if (!ModelPrecached ("progs/backpack.mdl") && COM_FileExists ("progs/backpack.mdl", NULL))
		SV_Precache_Model ("progs/backpack.mdl"); // the progs' worldspawn has it already
	for (int i = 0; i < NUM_TYPES; ++i)
	{
		const dtype_t *ty = &dtypes[i];
		dir.avail[i] = false;
		if (IsElf (ty))
			continue;
		dfunction_t *func = ED_FindFunction (ty->classname);
		if (!func)
			continue;
		if (!ModelPrecached (ty->model))
		{
			// spawn one and take it away again: its spawn function precaches what it needs
			const float total = pr_global_struct->total_monsters;
			int self, other;
			SaveSelf (&self, &other);
			edict_t *ed = ED_Alloc ();
			ed->v.classname = PR_SetEngineString (func->s_name ? PR_GetString (func->s_name) : ty->classname);
			pr_global_struct->self = EDICT_TO_PROG (ed);
			PR_ExecuteProgram (func - qcvm->functions);
			RestoreSelf (self, other);
			if (!ed->free)
				ED_Free (ed);
			pr_global_struct->total_monsters = total;
		}
		dir.avail[i] = ModelPrecached (ty->model);
		if (dir.avail[i] && ty->adopt >= 0)
		{
			// the engine's own looks need their models (SV_Enemies_Precache made the list while the map loaded)
			static const char *const look[] = {"progs/workshop/saucer.mdl", "progs/workshop/yeti.mdl", "progs/workshop/santabot.mdl",
											   "progs/workshop/santawalker.mdl", "progs/workshop/elf_centurion.mdl"};
			dir.avail[i] = ty->adopt <= 4 && ModelPrecached (look[ty->adopt]);
		}
	}
	PrecacheSounds ();
	memset (snd_count, 0, sizeof (snd_count));
	memset (snd_reported, 0, sizeof (snd_reported));
	static const char *const sounds[] = {"boss1/sight1.wav", "misc/talk.wav"};
	for (size_t i = 0; i < sizeof (sounds) / sizeof (*sounds) && !warn_sound; ++i)
		if (COM_FileExists (va ("sound/%s", sounds[i]), NULL))
		{
			SV_Precache_Sound (sounds[i]);
			warn_sound = sounds[i];
		}
	int n = 0;
	for (int i = 0; i < NUM_TYPES; ++i)
		n += dir.avail[i];
	Con_Printf ("director: armed, %d of %d types available\n", n, NUM_TYPES);
}

// A saved game is being loaded over this map (Host_Loadgame_f, after the map spawned): the mission's
// targets may already be down, which Begin must not take as news.
void SV_Director_LoadingSave (void)
{
	dir.from_save = true;
}

// Mission variants (sv_mission.c): is a mission's director running?
qboolean SV_Director_Active (void)
{
	return dir.active && !dir.ended;
}

// Mission variants: a scripted beat, bought from the threat target like the waves above (side 0 ahead of the party
// toward the objective, 1 behind it, 2 alternating). It is a wave in the footer's count.
void SV_Director_Beat (const char *reason, float target_mult, int side)
{
	if (!dir.active || dir.ended || target_mult <= 0)
		return;
	++dir.waves;
	AddBurst (reason, target_mult * q_max (dir.target, TargetThreat ()), side);
}

// Mission variants: a "mission" record (variant, phase, detail) in the director's file and the session telemetry.
void SV_Director_MissionNote (const char *variant, const char *phase, const char *detail)
{
	if (!dir.active || dir.ended)
		return;
	J_Begin ("mission");
	J_Str ("variant", variant);
	J_Str ("phase", phase);
	if (detail)
		J_Str ("detail", detail);
	J_End ();
}

// Telemetry (telemetry.c): the director's type name for a monster it spawned, NULL for any other edict.
const char *SV_Director_MonsterKind (const edict_t *ent)
{
	const int e = NUM_FOR_EDICT ((edict_t *)ent);
	if (e < mons_cap && mons[e].ent == ent && mons[e].managed)
		return dtypes[mons[e].type].name;
	return NULL;
}

// Telemetry: the director's state, 0 when no mission runs.
int SV_Director_TelState (const char **phase, int *live, float *pressure, float *target, double *mission_t)
{
	if (!dir.active)
		return 0;
	*phase = dir.ended ? "ended" : phase_names[dir.phase];
	*live = dir.live;
	*pressure = dir.pressure;
	*target = dir.target;
	*mission_t = MissionTime ();
	return 1;
}

/* ---------------------------------------------------------------------------------------------
 * Console
 * ------------------------------------------------------------------------------------------ */

static void Director_Status_f (void)
{
	if (!dir.armed)
	{
		Con_Printf ("director: not armed (needs a Karst mission and terrain_director 1)\n");
		return;
	}
	Con_Printf ("director: mission time %.1f s, difficulty %s\n", dir.active ? MissionTime () : 0.0, difficulties[Difficulty ()].name);
	Con_Printf ("director: %s, phase %s for %.1f s, cycle %d, pressure %.1f, target %.1f, threat %.1f\n", dir.active ? (dir.ended ? "ended" : "running") : "waiting",
		phase_names[dir.phase], sv.qcvm.time - dir.phase_t, dir.cycles, dir.pressure, dir.target, dir.threat);
	Con_Printf ("director: live %d of %d, spawned", dir.live, (int)director_max_live.value);
	for (int i = 0; i < NUM_TYPES; ++i)
		Con_Printf (" %s %d", dtypes[i].name, dir.spawned[i]);
	{
		int top = 0;
		for (int c = 0; c < 2; ++c)
		{
			top = 0;
			for (int i = 0; i < dir.near_f[c].num_touched; ++i)
				top = q_max (top, (int)dir.near_f[c].dist[dir.near_f[c].touched[i]]);
			Con_Printf ("\ndirector: class %d field touches %d cells, farthest %d cost units (%d path units)", c, dir.near_f[c].num_touched, top, (int)(top * DIR_PATH_UNIT));
		}
	}
	Con_Printf ("\ndirector: anchor search: %d calls, %d cells; refused: no field %d, ring %d, stand %d, side %d, near %d, start %d, spot %d, exposed %d\n", anchor_why[9], anchor_why[8], anchor_why[0], anchor_why[1], anchor_why[2], anchor_why[3], anchor_why[4], anchor_why[5], anchor_why[6], anchor_why[7]);
	Con_Printf ("director: swarms %d, waves %d, reclaims %d/%d/%d (stuck/far/other), bursts %d, return leg %d\n", dir.swarms, dir.waves, dir.reclaim_reason[0],
		dir.reclaim_reason[1], dir.reclaim_reason[2], dir.nbursts, dir.return_leg);
	Con_Printf ("director: frame cost mean %.4f ms, worst %.3f ms over %ld ticks; field flood mean %.3f ms worst %.3f ms (%d); objective flood %.3f ms\n",
		dir.frames ? dir.frame_sum * 1000.0 / (double)dir.frames : 0.0, dir.frame_max * 1000.0, dir.frames, dir.floods ? dir.flood_ms / dir.floods : 0.0, dir.flood_max,
		dir.floods, dir.obj_ms);
	if (dir.token_holders || director_tokens.value > 0)
		Con_Printf ("director: attack tokens %g, held now %d\n", director_tokens.value, dir.token_holders);
	Con_Printf ("director: stuck seen fighting %d, seen idle %d, nudged %d times\n", dir.stuck_fighting, dir.stuck_visible, dir.nudged);
	if (Cmd_Argc () > 1 && !strcmp (Cmd_Argv (1), "verbose"))
	{
		PR_SwitchQCVM (&sv.qcvm);
		for (int e = svs.maxclients + 1; e < qcvm->num_edicts && e < mons_cap; ++e)
		{
			mon_t *m = &mons[e];
			if (!m->managed || m->ent != EDICT_NUM (e) || m->ent->free || m->ent->v.health <= 0)
				continue;
			edict_t *ed = m->ent;
			vec3_t	 d;
			VectorSubtract (ed->v.origin, m->spawn_pos, d);
			char detail[200];
			const int sc = ClassifyStop (m, ed, detail, sizeof (detail));
			Con_Printf ("director: #%d %s age %.0f moved %.0f npd %.0f at %.0f %.0f %.0f ground %d enemy %d arrived %d class %s [%s]\n", m->id, dtypes[m->type].name,
				qcvm->time - m->born, VectorLength (d), NearestPlayer (ed->v.origin), ed->v.origin[0], ed->v.origin[1], ed->v.origin[2], ((int)ed->v.flags & FL_ONGROUND) != 0,
				ed->v.enemy != 0, m->arrived, stop_names[sc], detail);
		}
		PR_SwitchQCVM (NULL);
	}
}

static void Director_Swarm_f (void)
{
	if (!dir.active || dir.ended)
	{
		Con_Printf ("director_swarm: no mission is running\n");
		return;
	}
	dir.next_swarm = sv.qcvm.time + 6.0;
	dir.warned = false;
	Con_Printf ("director: swarm in 6 seconds\n");
}

// Debug, for the tests: director_test 1 keeps the players' health topped up (damage still counts).
static void Director_Test_f (void)
{
	dir.test = Cmd_Argc () < 2 || atoi (Cmd_Argv (1)) != 0;
	Con_Printf ("director_test %d\n", dir.test);
}

static edict_t *FirstPlayer (void)
{
	for (int i = 0; i < svs.maxclients; ++i)
	{
		client_t *c = &svs.clients[i];
		if (c->active && c->spawned && c->edict && !c->edict->free && c->edict->v.health > 0)
			return c->edict;
	}
	return NULL;
}

// director_goto <start|target0|target1|beacon>: puts the first player by the thing (a debug aid for tests)
static void Director_Goto_f (void)
{
	unsigned dead;
	int		 targets[2], beacon;
	if (!sv.active || !SV_Terrain_KarstState (&dead, targets, &beacon) || Cmd_Argc () < 2)
	{
		Con_Printf ("director_goto <start|target0|target1|beacon>: needs a Karst mission\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	edict_t *pl = FirstPlayer ();
	const char *where = Cmd_Argv (1);
	if (pl)
	{
		vec3_t spot;
		qboolean ok = false;
		if (!strcmp (where, "beacon"))
		{
			VectorCopy (EDICT_NUM (beacon)->v.origin, spot);
			ok = true;
		}
		else if (!strcmp (where, "start") && dir.have_start)
		{
			VectorCopy (dir.start, spot);
			ok = true;
		}
		else if (!strncmp (where, "target", 6))
		{
			edict_t *t = EDICT_NUM (targets[atoi (where + 6) & 1]);
			for (int k = 0; k < 16 && !ok; ++k)
			{
				const float a = (float)k * (float)M_PI / 8.0f, r = 110.0f + 40.0f * (float)(k / 8);
				vec3_t		p = {t->v.origin[0] + cosf (a) * r, t->v.origin[1] + sinf (a) * r, t->v.origin[2] + 4.0f};
				trace_t		tr = SV_Move (p, pl->v.mins, pl->v.maxs, p, MOVE_NOMONSTERS, pl);
				if (!tr.startsolid && !tr.allsolid)
				{
					VectorCopy (p, spot);
					ok = true;
				}
			}
		}
		if (ok)
		{
			VectorCopy (spot, pl->v.origin);
			dir.walk_cell = -1;
			pl->v.velocity[0] = pl->v.velocity[1] = pl->v.velocity[2] = 0;
			SV_LinkEdict (pl, false);
			Con_Printf ("director_goto: %s at %.0f %.0f %.0f\n", where, spot[0], spot[1], spot[2]);
		}
		else
			Con_Printf ("director_goto: no place for '%s'\n", where);
	}
	PR_SwitchQCVM (NULL);
}

static void Director_TDamage (edict_t *targ, edict_t *by, float damage)
{
	dfunction_t *f = ED_FindFunction ("T_Damage");
	if (!f)
		return;
	int self, other;
	SaveSelf (&self, &other);
	G_INT (OFS_PARM0) = EDICT_TO_PROG (targ);
	G_INT (OFS_PARM1) = EDICT_TO_PROG (by);
	G_INT (OFS_PARM2) = EDICT_TO_PROG (by);
	G_FLOAT (OFS_PARM3) = damage;
	pr_global_struct->time = qcvm->time;
	pr_global_struct->self = EDICT_TO_PROG (targ); // T_Damage writes to self when targ is invulnerable; world is fatal
	PR_ExecuteProgram (f - qcvm->functions);
	RestoreSelf (self, other);
}

// director_kill <n|target0|target1>: the first player "kills" the n nearest director monsters, or a survey target (a debug aid)
static void Director_Kill_f (void)
{
	unsigned dead;
	int		 targets[2], beacon;
	if (!sv.active || !SV_Terrain_KarstState (&dead, targets, &beacon))
		return;
	PR_SwitchQCVM (&sv.qcvm);
	edict_t *pl = FirstPlayer ();
	if (pl)
	{
		if (Cmd_Argc () > 1 && !strncmp (Cmd_Argv (1), "target", 6))
			Director_TDamage (EDICT_NUM (targets[atoi (Cmd_Argv (1) + 6) & 1]), pl, 9999.0f);
		else
		{
			const int n = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : 1;
			for (int k = 0; k < n; ++k)
			{
				edict_t *best = NULL;
				float	 best_d = 1e30f;
				for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
				{
					edict_t *ed = EDICT_NUM (e);
					if (ed->free || e >= mons_cap || mons[e].ent != ed || !mons[e].managed || ed->v.health <= 0)
						continue;
					vec3_t d;
					VectorSubtract (ed->v.origin, pl->v.origin, d);
					if (VectorLength (d) < best_d && VectorLength (d) < 420.0f) // the ones that have come to the player
					{
						best_d = VectorLength (d);
						best = ed;
					}
				}
				if (!best)
					break;
				Director_TDamage (best, pl, 9999.0f);
			}
		}
	}
	PR_SwitchQCVM (NULL);
}

/*
director_roster: lists every monster of the level with its path distance from the player start (class 0
walking grid), its straight distance, whether the start room can see it (terrain line) and whether it is
awake, then totals. For checking the start clearing (terrain_start_clear) at load.
*/
static void Director_Roster_f (void)
{
	if (!sv.active || !terrain_active)
	{
		Con_Printf ("director_roster: needs a cave\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	terrain_nav_t *nav = SV_Terrain_DirectorNav (NULL);
	edict_t		  *start = NULL;
	for (int e = 1; e < qcvm->num_edicts && !start; ++e)
		if (!EDICT_NUM (e)->free && !strcmp (PR_GetString (EDICT_NUM (e)->v.classname), "info_player_start"))
			start = EDICT_NUM (e);
	uint16_t *dist = NULL;
	if (start && nav)
	{
		dist = (uint16_t *)malloc ((size_t)nav->count * sizeof (*dist));
		const int cell = StandCell (nav, 0, start->v.origin, start->v.mins, 4);
		if (dist && cell >= 0)
			Terrain_NavFlood (nav, 0, &cell, 1, dist);
		else
		{
			free (dist);
			dist = NULL;
		}
	}
	extern cvar_t *Cvar_FindVar (const char *);
	const cvar_t *clear_cv = Cvar_FindVar ("terrain_start_clear");
	const float	  clear = clear_cv ? clear_cv->value : 0.0f;
	int			  total = 0, army = 0, inside = 0, near_straight = 0, seen = 0, awake = 0, unreachable = 0;
	float		  min_path = 1e9f;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts && start; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		if (ed->free || strncmp (PR_GetString (ed->v.classname), "monster_", 8))
			continue;
		const char *cls = PR_GetString (ed->v.classname);
		vec3_t		d;
		VectorSubtract (ed->v.origin, start->v.origin, d);
		const float straight = VectorLength (d);
		float		path = -1.0f;
		if (dist)
		{
			const int cell = StandCell (nav, 0, ed->v.origin, ed->v.mins, 3);
			if (cell >= 0 && dist[cell] != TERRAIN_NAV_FAR)
				path = (float)dist[cell] * DIR_PATH_UNIT;
		}
		const vec3_t eye = {start->v.origin[0], start->v.origin[1], start->v.origin[2] + 40.0f}, pt = {ed->v.origin[0], ed->v.origin[1], ed->v.origin[2] + 24.0f};
		terrain_hit_t hit;
		const int	  los = !Terrain_TraceBox (terrain_active, eye, vec3_origin, vec3_origin, pt, &hit);
		const int	  awk = ed->v.enemy != 0;
		const int	  is_target = ed->v.targetname && !strncmp (PR_GetString (ed->v.targetname), "karst_", 6) && strstr (PR_GetString (ed->v.targetname), "_target"); // the marked survey targets must always get a place, so they may fall back
		Con_Printf ("director_roster: %s path %.0f straight %.0f los %d awake %d%s\n", cls, path, straight, los, awk, is_target ? " target" : "");
		++total;
		army += !strcmp (cls, "monster_army");
		inside += path >= 0.0f && clear > 0.0f && path < clear;
		unreachable += path < 0.0f;
		near_straight += straight < 900.0f;
		seen += los && !is_target;
		awake += awk;
		if (path >= 0.0f)
			min_path = q_min (min_path, path);
	}
	Con_Printf ("director_roster: total %d army %d inside_clear(%.0f) %d straight_under_900 %d seen_from_start %d awake %d off_grid %d nearest_path %.0f\n", total, army,
		clear, inside, near_straight, seen, awake, unreachable, min_path > 1e8f ? -1.0f : min_path);
	free (dist);
	PR_SwitchQCVM (NULL);
}

void SV_Director_Init (void)
{
	Cmd_AddCommand ("director_roster", Director_Roster_f);
	Cvar_RegisterVariable (&terrain_director);
	Cvar_RegisterVariable (&director_min);
	Cvar_RegisterVariable (&holdout_pacing);
	Cvar_RegisterVariable (&holdout_warn);
	Cvar_RegisterVariable (&holdout_settle);
	Cvar_RegisterVariable (&holdout_recover);
	Cvar_RegisterVariable (&holdout_path_max);
	Cvar_RegisterVariable (&director_max);
	Cvar_RegisterVariable (&director_behind);
	Cvar_RegisterVariable (&director_relax);
	Cvar_RegisterVariable (&director_peak);
	Cvar_RegisterVariable (&director_swarm);
	Cvar_RegisterVariable (&director_reclaim);
	Cvar_RegisterVariable (&director_max_live);
	Cvar_RegisterVariable (&director_budget);
	Cvar_RegisterVariable (&director_tokens);
	Cvar_RegisterVariable (&director_rate);
	Cvar_RegisterVariable (&director_quiet);
	Cvar_RegisterVariable (&director_near);
	Cvar_RegisterVariable (&director_difficulty);
	Cvar_SetCallback (&director_difficulty, Director_Difficulty_cb);
	Cvar_RegisterVariable (&director_trace);
	Cvar_RegisterVariable (&snd_steps);
	Cvar_RegisterVariable (&snd_steps_volume);
	Cvar_RegisterVariable (&snd_steps_interval);
	Cvar_RegisterVariable (&snd_steps_max);
	Cvar_RegisterVariable (&snd_cues);
	Cvar_RegisterVariable (&snd_cue_volume);
	Cvar_RegisterVariable (&snd_warn_volume);
	Cvar_RegisterVariable (&drop_chance);
	Cvar_RegisterVariable (&drop_ratio);
	Cmd_AddCommand ("director_walk", Director_Walk_f);
	Cmd_AddCommand ("director_status", Director_Status_f);
	Cmd_AddCommand ("director_swarm", Director_Swarm_f);
	Cmd_AddCommand ("director_test", Director_Test_f);
	Cmd_AddCommand ("director_goto", Director_Goto_f);
	Cmd_AddCommand ("director_kill", Director_Kill_f);
}

// A fixed BSP has no terrain walk grid. Use the same monster factory with
// authored approaches, a live cap and a short grace zone at each door.
void SV_Director_RigRaid (int players)
{
	if (!terrain_director.value)
		return;
	int type = 0;
	while (type < NUM_TYPES && strcmp (dtypes[type].classname, "monster_knight"))
		++type;
	if (type == NUM_TYPES)
		return;
	static const vec3_t rig_doors[] = {{1632,-2304,544},{1648,512,544},{1920,-2256,544},{1940,768,544}};
	const vec3_t *doors = rig_doors;
	const int door_count = countof (rig_doors);
	if (!players)
	{
		const float total = pr_global_struct->total_monsters;
		edict_t *ed = SpawnOne (type, doors[0], 90);
		if (ed)
			ED_Free (ed);
		pr_global_struct->total_monsters = total;
		return;
	}
	int alive = 0;
	for (int i = svs.maxclients+1; i < qcvm->num_edicts; ++i)
	{
		const edict_t *ed = EDICT_NUM (i);
		if (!ed->free && ed->v.health > 0 && ((int)ed->v.flags & FL_MONSTER))
			++alive;
	}
	int budget = q_min (players, q_min (6, 2*players) - alive), made = 0;
	for (int i = 0; i < door_count && made < budget; ++i)
	{
		const int side = (i + ((int)qcvm->time & 1)) % door_count;
		vec3_t spot, mins, maxs;
		VectorCopy (doors[side], spot);
		VectorCopy (dtypes[type].mins, mins);
		VectorCopy (dtypes[type].maxs, maxs);
		edict_t *best = NULL;
		float closest = 1e9f;
		for (int c = 0; c < svs.maxclients; ++c)
		{
			edict_t *p = svs.clients[c].edict;
			if (!svs.clients[c].spawned || !p || p->free || p->v.health <= 0)
				continue;
			vec3_t d;
			VectorSubtract (p->v.origin, spot, d);
			if (VectorLength (d) < closest)
				closest = VectorLength (d), best = p;
		}
		if (!best || closest < 320)
			continue;
		trace_t tr = SV_Move (spot, mins, maxs, spot, MOVE_NORMAL, NULL);
		if (tr.startsolid || tr.allsolid)
			continue;
		edict_t *ed = SpawnOne (type, spot, spot[1] < -1000 ? 90 : 270);
		if (!ed)
			continue;
		// Let walkmonster_start finish before acquisition. Calling
		// FoundTarget immediately replaces its scheduled initialization.
		++made;
	}
	Con_Printf ("rig: raid players %d spawned %d alive %d\n", players, made, alive);
}

/* ---------------------------------------------------------------------------------------------
 * The duel arena (giant_duel). Ledges at many heights and players on grapples: monsters come in close to
 * a player, on the level that player is on, and one that can no longer get to anybody is taken away, so
 * the pit does not fill up with knights looking at the ceiling.
 * ------------------------------------------------------------------------------------------ */
static cvar_t duel_cull = {"duel_cull", "5", CVAR_NONE}; // seconds a monster may stay out of the fight
static cvar_t duel_trace = {"duel_trace", "0", CVAR_NONE};

#define DUEL_MONSTERS 40
#define DUEL_LEVEL	  170.0f // a walker reaches players this far above or below it
static struct
{
	edict_t *ent;
	int		 type;
	float	 born, hope; // hope: when it last had somebody to fight
	vec3_t	 was;
} duel_mon[DUEL_MONSTERS];
static qboolean duel_avail[NUM_TYPES];

// Weights of dtypes for each bank of sockets.
static const int duel_mix[4][NUM_TYPES] = {
	// dog knight fiend hellknight saucer robot2 robot0 robot1 yeti
	{4, 6, 0, 0, 2, 1, 0, 0, 0},
	{3, 4, 0, 1, 4, 3, 1, 0, 0},
	{2, 3, 2, 2, 4, 3, 2, 0, 0},
	{1, 2, 2, 3, 5, 3, 2, 1, 1},
};

void SV_Director_DuelPrecache (void)
{
	if (!Cvar_FindVar ("duel_cull"))
	{
		Cvar_RegisterVariable (&duel_cull);
		Cvar_RegisterVariable (&duel_trace);
	}
	memset (duel_mon, 0, sizeof (duel_mon));
	dir.rng = (uint32_t)COM_Rand () | 1; // no mission seeds it here, and zero stays zero
	SV_Enemies_Precache ();
	SV_Precache_Sound ("misc/r_tele2.wav");
	const float total = pr_global_struct->total_monsters;
	const vec3_t spot = {0, -2810, 1352};
	for (int i = 0; i < NUM_TYPES; ++i)
	{
		edict_t *ed = COM_FileExists (dtypes[i].model, NULL) ? SpawnOne (i, spot, 90) : NULL;
		duel_avail[i] = ed != NULL;
		if (ed)
			ED_Free (ed);
	}
	pr_global_struct->total_monsters = total;
}

static void Duel_Puff (const vec3_t at)
{
	if (sv.datagram.maxsize - sv.datagram.cursize < 24)
		return;
	MSG_WriteByte (&sv.datagram, svc_temp_entity);
	MSG_WriteByte (&sv.datagram, TE_TELEPORT);
	for (int k = 0; k < 3; ++k)
		MSG_WriteCoord (&sv.datagram, at[k], sv.protocolflags);
}

static void Duel_Remove (int slot)
{
	edict_t *ed = duel_mon[slot].ent;
	Duel_Puff (ed->v.origin);
	pr_global_struct->total_monsters -= 1.0f; // never killed: it leaves the count it joined
	SV_Terrain_StuckClear (ed);
	ED_Free (ed);
	memset (&duel_mon[slot], 0, sizeof (duel_mon[slot]));
}

int SV_Director_DuelClear (void)
{
	int n = 0;
	for (int i = 0; i < DUEL_MONSTERS; ++i)
		if (duel_mon[i].ent && !duel_mon[i].ent->free && duel_mon[i].ent->v.health > 0)
			Duel_Remove (i), ++n;
	return n;
}

static edict_t *DuelPlayer (int c)
{
	edict_t *p = svs.clients[c].edict;
	return svs.clients[c].active && svs.clients[c].spawned && p && !p->free && p->v.health > 0 ? p : NULL;
}

static qboolean DuelSees (edict_t *from, edict_t *to)
{
	vec3_t a, b;
	VectorAdd (from->v.origin, from->v.view_ofs, a);
	VectorAdd (to->v.origin, to->v.view_ofs, b);
	return SV_Move (a, vec3_origin, vec3_origin, b, MOVE_NOMONSTERS, from).fraction == 1.0f;
}

// The player this monster can fight from where it is, or NULL.
static edict_t *DuelPrey (int slot)
{
	edict_t		  *ed = duel_mon[slot].ent, *best = NULL;
	const dtype_t *ty = &dtypes[duel_mon[slot].type];
	const qboolean shoots = ty->adopt >= 0;
	vec3_t		   moved;
	VectorSubtract (ed->v.origin, duel_mon[slot].was, moved);
	const qboolean walked = VectorLength (moved) > 20;
	float closest = 1e9f;
	for (int c = 0; c < svs.maxclients; ++c)
	{
		edict_t *p = DuelPlayer (c);
		if (!p)
			continue;
		vec3_t d;
		VectorSubtract (p->v.origin, ed->v.origin, d);
		const float dist = VectorLength (d);
		if (dist >= closest)
			continue;
		if (ty->habitat == HAB_FLY ? dist > 2600 : fabsf (d[2]) > DUEL_LEVEL || dist > 1700)
			if (!shoots || dist > 1800 || !DuelSees (ed, p))
				continue;
		// On the right ledge but going nowhere, behind a crate or at a gap: only counts if it can attack.
		if (!walked && ty->habitat != HAB_FLY && dist > 260 && !(shoots && DuelSees (ed, p)))
			continue;
		closest = dist;
		best = p;
	}
	return best;
}

static void DuelHunt (edict_t *ed, edict_t *prey)
{
	dfunction_t *found = ED_FindFunction ("FoundTarget");
	if (!found || ed->v.enemy == EDICT_TO_PROG (prey))
		return;
	int self, other;
	SaveSelf (&self, &other);
	ed->v.enemy = EDICT_TO_PROG (prey);
	pr_global_struct->self = EDICT_TO_PROG (ed);
	pr_global_struct->time = qcvm->time;
	PR_ExecuteProgram (found - qcvm->functions);
	RestoreSelf (self, other);
}

// A place near a player where the body fits: on that player's level, or in the air for a saucer.
static qboolean DuelSpot (edict_t *p, const dtype_t *ty, vec3_t spot)
{
	vec3_t mins, maxs;
	VectorCopy (ty->mins, mins);
	VectorCopy (ty->maxs, maxs);
	for (int tries = 0; tries < 20; ++tries)
	{
		const float a = (Rnd () % 6283) * .001f, r = 420 + Rnd () % 800;
		vec3_t from = {p->v.origin[0] + r * cosf (a), p->v.origin[1] + r * sinf (a), p->v.origin[2] + 90}, to;
		if (ty->habitat == HAB_FLY)
		{
			from[2] += (float)(Rnd () % 400) - 60;
			trace_t clear = SV_Move (from, mins, maxs, from, MOVE_NORMAL, NULL);
			if (clear.startsolid || clear.allsolid || hypotf (from[0], from[1]) > 3700 || from[2] > 3700)
				continue;
			VectorCopy (from, spot);
			return true;
		}
		VectorCopy (from, to);
		to[2] -= 90 + DUEL_LEVEL;
		trace_t tr = SV_Move (from, mins, maxs, to, MOVE_NORMAL, NULL);
		if (tr.startsolid || tr.allsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f || !tr.ent || tr.ent->v.solid != SOLID_BSP ||
			hypotf (from[0], from[1]) > 3750)
			continue;
		VectorCopy (tr.endpos, spot);
		spot[2] += 1;
		return true;
	}
	return false;
}

// Once a second. tier is the bank of sockets in play, intensity how much of the full pressure to keep up.
void SV_Director_DuelTick (int players, int tier, float intensity)
{
	if (!terrain_director.value)
		return;
	const float now = qcvm->time;
	int live[NUM_TYPES] = {0}, alive = 0, made = 0, culled = 0, room = 0;
	for (int n = svs.maxclients + 1; n < qcvm->num_edicts; ++n) // after a load the table is empty: take them back
	{
		edict_t *ed = EDICT_NUM (n);
		if (ed->free || ed->v.health <= 0 || !((int)ed->v.flags & FL_MONSTER))
			continue;
		int slot = -1, empty = -1;
		for (int i = 0; i < DUEL_MONSTERS; ++i)
			if (duel_mon[i].ent == ed)
				slot = i;
			else if (!duel_mon[i].ent && empty < 0)
				empty = i;
		if (slot >= 0 || empty < 0)
			continue;
		for (int t = 0; t < NUM_TYPES; ++t)
			if (!strcmp (PR_GetString (ed->v.classname), dtypes[t].classname))
			{
				duel_mon[empty].ent = ed;
				duel_mon[empty].type = t;
				duel_mon[empty].born = duel_mon[empty].hope = now;
				VectorCopy (ed->v.origin, duel_mon[empty].was);
				break;
			}
	}
	for (int i = 0; i < DUEL_MONSTERS; ++i)
	{
		edict_t *ed = duel_mon[i].ent;
		if (!ed)
			continue;
		if (ed->free || ed->v.health <= 0 || !((int)ed->v.flags & FL_MONSTER))
		{
			memset (&duel_mon[i], 0, sizeof (duel_mon[i]));
			continue;
		}
		edict_t *prey = DuelPrey (i);
		VectorCopy (ed->v.origin, duel_mon[i].was);
		if (prey)
		{
			duel_mon[i].hope = now;
			if (now - duel_mon[i].born > 1)
				DuelHunt (ed, prey);
		}
		else if (now - duel_mon[i].hope > q_max (1.0f, duel_cull.value) || ed->v.origin[2] < -200)
		{
			if (duel_trace.value)
				Con_Printf ("duel: cull %s at %.0f %.0f %.0f\n", dtypes[duel_mon[i].type].name, ed->v.origin[0], ed->v.origin[1], ed->v.origin[2]);
			Duel_Remove (i);
			++culled;
			continue;
		}
		++alive;
		++live[duel_mon[i].type];
	}
	tier = CLAMP (0, tier, 3);
	const int target = q_min (28, (int)ceilf ((7 + 2 * tier + (4 + tier) * (players - 1)) * intensity));
	const int burst = q_min (target - alive, 2 + players);
	for (int tries = 0; made < burst && tries < burst * 3; ++tries)
	{
		int total = 0, type = -1;
		for (int t = 0; t < NUM_TYPES; ++t)
			total += duel_avail[t] && live[t] < dtypes[t].live ? duel_mix[tier][t] : 0;
		if (!total)
			break;
		int pick = Rnd () % total;
		for (int t = 0; t < NUM_TYPES && type < 0; ++t)
			if (duel_avail[t] && live[t] < dtypes[t].live && (pick -= duel_mix[tier][t]) < 0)
				type = t;
		edict_t *p = NULL;
		for (int c = Rnd () % svs.maxclients, k = 0; k < svs.maxclients && !p; ++k)
			p = DuelPlayer ((c + k) % svs.maxclients);
		for (room = 0; room < DUEL_MONSTERS && duel_mon[room].ent;)
			++room;
		vec3_t spot;
		if (!p || type < 0 || room == DUEL_MONSTERS || !DuelSpot (p, &dtypes[type], spot))
			continue;
		vec3_t d;
		VectorSubtract (p->v.origin, spot, d);
		edict_t *ed = SpawnOne (type, spot, atan2f (d[1], d[0]) * 180 / M_PI);
		if (!ed)
			continue;
		duel_mon[room].ent = ed;
		duel_mon[room].type = type;
		duel_mon[room].born = duel_mon[room].hope = now;
		VectorCopy (spot, duel_mon[room].was);
		Duel_Puff (spot);
		SV_StartSound (ed, NULL, 0, "misc/r_tele2.wav", 200, 1);
		++live[type];
		++made;
	}
	if (made || culled)
		Con_Printf ("duel: raid players %d tier %d spawned %d culled %d alive %d of %d\n", players, tier, made, culled, alive + made, target);
}
