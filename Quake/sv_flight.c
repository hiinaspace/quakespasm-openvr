/*
 * The tasting flight: a scripted run of short fights ("cells") that come in pairs differing in one
 * thing, with a vote after each pair and a JSON-lines log of what happened. Engine side only: it
 * drives the console (cvars, `map`, `record`), the player edict's fields and the progs' own
 * T_Damage/W_SetCurrentAmmo/PutClientInServer, and needs no QuakeC. See docs/flight.md.
 *
 * Everything here is inert while no flight runs: the hooks (SV_Flight_Frame, _PreThink, _Damage)
 * return on the first line. State lives in this file's statics, so it survives the `map` commands
 * the flight itself issues; a map change the flight did not make ends the flight.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"
#include "sv_hub.h"
#include <time.h>

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif

#define FLIGHT_SCHEMA	 2
#define FLIGHT_MAX_PAIRS 16
#define FLIGHT_MAX_CMDS	 24
#define FLIGHT_MAX_SAVED 96
#define FLIGHT_MAX_MON	 96
#define FLIGHT_MAX_POS	 1024
#define FLIGHT_MAX_CLASS 24
#define FLIGHT_LOOKUP	 65536
#define FLIGHT_SLOTS	 MAX_SCOREBOARD
#define FLIGHT_JOIN_WAIT 25.0 // seconds a cell waits for a client that has not finished loading it

enum
{
	FP_IDLE = 0,
	FP_LOADING,	  // `map` issued, waiting for the player to spawn
	FP_STEP,	  // an action is queued on the command buffer (flight_step)
	FP_COUNTDOWN, // spawned, loadout given, "Fight N of M"
	FP_FIGHT,
	FP_AFTER, // the cell is over; a short pause before the next step
	FP_VOTE,
	FP_TAG
};

enum
{
	ACT_NONE = 0,
	ACT_SPAWNED, // the player is in: purge, post commands, loadout, countdown
	ACT_FIGHT,	 // the countdown is over: free the player, wake the monsters
	ACT_NEXT,	 // a cell ended: the pair's other cell, or the vote
	ACT_NEXTPAIR // the tag is in: the next pair, or the end
};

int sv_flight_phase;
int sv_flight_cell;

/* ---------------------------------------------------------------------------------------------
 * Manifest
 * ------------------------------------------------------------------------------------------ */

typedef struct
{
	char *line[FLIGHT_MAX_CMDS];
	int	  count;
} flight_cmds_t;

typedef struct
{
	char		  id[40];
	char		  question[200];
	char		  shell[3][32]; // [0] both variants, [1] A, [2] B (the last two override the first)
	int			  cap;
	flight_cmds_t pre[3], post[3]; // [0] common, [1] A only, [2] B only
} flight_pair_t;

typedef struct
{
	char		  name[48];
	flight_pair_t pairs[FLIGHT_MAX_PAIRS];
	int			  num_pairs;
} flight_manifest_t;

static flight_manifest_t man;

static const char flight_builtin_first[] =
	"# The first tasting flight: seven pairs. Seeds, counts and radii are provisional.\n"
	"flight first\n"
	"\n"
	"pair fiend_life\n"
	"question Did the fiends in one fight feel smarter, or just harder?\n"
	"shell drgbox\n"
	"pre terrain_seed 4\n"
	"pre terrain_crawlers 5\n"
	"pre.a terrain_crawler_types monster_demon1:1:60:0.5\n"
	"pre.b terrain_crawler_types monster_demon1:1:120:0.5\n"
	"post terrain_wake\n"
	"\n"
	"pair pounce\n"
	"question Which crawlers were fairer to fight?\n"
	"shell drgbox\n"
	"pre terrain_seed 4\n"
	"pre terrain_crawlers 5\n"
	"pre.a terrain_crawler_pounce 360\n"
	"pre.b terrain_crawler_pounce 0\n"
	"post terrain_wake\n"
	"\n"
	"pair grunts\n"
	"question Which squad was more fun to fight?\n"
	"shell drgarena\n"
	"post.a flight_spawn monster_army 6 350 800\n"
	"post.b flight_spawn monster_army 2 350 800\n"
	"post.b flight_spawn monster_enforcer 4 350 800\n"
	"post terrain_wake\n"
	"\n"
	"pair pathing\n"
	"question In which fight did the monsters come at you better?\n"
	"shell drgbox\n"
	"pre terrain_seed 9\n"
	"pre.a terrain_pathfind 1\n"
	"pre.b terrain_pathfind 0\n"
	"post flight_spawn monster_ogre 2 400 900\n"
	"post flight_spawn monster_knight 3 400 900\n"
	"post terrain_wake\n"
	"\n"
	"pair yeti_room\n"
	"question Where was the yeti a better fight?\n"
	"cap 120\n"
	"shell.a drgarena\n"
	"shell.b drgbox\n"
	"pre.b terrain_seed 18\n"
	"post flight_spawn yeti 1 450 700\n"
	"post terrain_wake\n"
	"\n"
	"pair saucer_room\n"
	"question Where was the saucer a better fight?\n"
	"shell.a drgarena\n"
	"shell.b drgbox\n"
	"pre.b terrain_seed 8\n"
	"post flight_spawn saucer 2 350 600\n"
	"post terrain_wake\n"
	"\n"
	"pair robots\n"
	"question Which was the better fight?\n"
	"cap 120\n"
	"shell drgarena\n"
	"post.a flight_spawn robot0 1 400 800\n"
	"post.a flight_spawn robot1 1 400 800\n"
	"post.b flight_spawn robot0 2 400 800\n"
	"post.b flight_spawn robot1 2 400 800\n"
	"post.b flight_spawn robot2 1 400 800\n"
	"post terrain_wake\n";

static const char flight_builtin_smoke[] =
	"# Two pairs with short caps, for tests/flight_smoke.gdb.\n"
	"flight smoke\n"
	"\n"
	"pair s_arena\n"
	"question Smoke one: which fight was better?\n"
	"shell drgarena\n"
	"cap 8\n"
	"post.a flight_spawn monster_army 2 250 450\n"
	"post.b flight_spawn monster_knight 1 250 450\n"
	"post terrain_wake\n"
	"\n"
	"pair s_cave\n"
	"question Smoke two: which fight was better?\n"
	"shell drgbox\n"
	"cap 8\n"
	"pre terrain_seed 3\n"
	"pre.a terrain_crawlers 2\n"
	"post.b flight_spawn monster_ogre 1 300 600\n"
	"post terrain_wake\n";

static char *Flight_Dup (const char *s)
{
	const size_t n = strlen (s) + 1;
	char		*p = (char *)malloc (n);
	if (p)
		memcpy (p, s, n);
	return p;
}

static void Flight_FreeManifest (void)
{
	for (int i = 0; i < FLIGHT_MAX_PAIRS; ++i)
		for (int k = 0; k < 3; ++k)
		{
			for (int j = 0; j < man.pairs[i].pre[k].count; ++j)
				free (man.pairs[i].pre[k].line[j]);
			for (int j = 0; j < man.pairs[i].post[k].count; ++j)
				free (man.pairs[i].post[k].line[j]);
		}
	memset (&man, 0, sizeof (man));
}

// Adds a console line to a list; `;` separates commands.
static qboolean Flight_AddCmds (flight_cmds_t *list, const char *text)
{
	char  copy[256];
	char *p, *next;
	q_strlcpy (copy, text, sizeof (copy));
	for (p = copy; p; p = next)
	{
		next = strchr (p, ';');
		if (next)
			*next++ = 0;
		while (*p == ' ' || *p == '\t')
			++p;
		for (size_t n = strlen (p); n && (p[n - 1] == ' ' || p[n - 1] == '\t'); --n)
			p[n - 1] = 0;
		if (!*p)
			continue;
		if (list->count >= FLIGHT_MAX_CMDS)
			return false;
		list->line[list->count++] = Flight_Dup (p);
	}
	return true;
}

static qboolean Flight_Sane (const char *s)
{
	for (; *s; ++s)
		if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '-'))
			return false;
	return true;
}

// Parses a manifest into `man`. Returns NULL, or a message with the line number that was wrong.
static const char *Flight_Parse (const char *text, const char *fallback_name)
{
	static char error[200];
	Flight_FreeManifest ();
	q_strlcpy (man.name, fallback_name, sizeof (man.name));
	flight_pair_t *pair = NULL;
	int			   lineno = 0;
	for (const char *p = text; *p;)
	{
		char line[400];
		int	 n = 0;
		++lineno;
		while (*p && *p != '\n')
		{
			if (*p != '\r' && n < (int)sizeof (line) - 1)
				line[n++] = *p;
			++p;
		}
		if (*p == '\n')
			++p;
		line[n] = 0;
		char *s = line;
		while (*s == ' ' || *s == '\t')
			++s;
		if (!*s || *s == '#')
			continue;
		char *rest = s;
		while (*rest && *rest != ' ' && *rest != '\t')
			++rest;
		if (*rest)
			*rest++ = 0;
		while (*rest == ' ' || *rest == '\t')
			++rest;
		const char *key = s;
		int			variant = 0; // key suffix .a / .b
		char	   *dot = strchr (s, '.');
		if (dot)
		{
			if ((dot[1] != 'a' && dot[1] != 'b') || dot[2])
			{
				q_snprintf (error, sizeof (error), "line %d: only .a and .b suffixes exist (%s)", lineno, key);
				return error;
			}
			variant = dot[1] == 'a' ? 1 : 2;
			*dot = 0;
		}
		if (!strcmp (key, "flight") && !variant)
		{
			q_strlcpy (man.name, rest, sizeof (man.name));
			if (!man.name[0] || !Flight_Sane (man.name))
			{
				q_snprintf (error, sizeof (error), "line %d: flight name must be letters, digits, _ or -", lineno);
				return error;
			}
		}
		else if (!strcmp (key, "pair") && !variant)
		{
			if (man.num_pairs == FLIGHT_MAX_PAIRS)
			{
				q_snprintf (error, sizeof (error), "line %d: at most %d pairs", lineno, FLIGHT_MAX_PAIRS);
				return error;
			}
			if (!*rest || !Flight_Sane (rest))
			{
				q_snprintf (error, sizeof (error), "line %d: pair id must be letters, digits, _ or -", lineno);
				return error;
			}
			pair = &man.pairs[man.num_pairs++];
			q_strlcpy (pair->id, rest, sizeof (pair->id));
			q_strlcpy (pair->shell[0], "drgbox", sizeof (pair->shell[0]));
			pair->cap = 90;
		}
		else if (!pair)
		{
			q_snprintf (error, sizeof (error), "line %d: '%s' before the first pair", lineno, key);
			return error;
		}
		else if (!strcmp (key, "question") && !variant)
			q_strlcpy (pair->question, rest, sizeof (pair->question));
		else if (!strcmp (key, "shell"))
		{
			if (strncmp (rest, "drg", 3) || !Flight_Sane (rest))
			{
				q_snprintf (error, sizeof (error), "line %d: shell must be a drg* map (drgarena, drgbox)", lineno);
				return error;
			}
			q_strlcpy (pair->shell[variant], rest, sizeof (pair->shell[variant]));
		}
		else if (!strcmp (key, "cap") && !variant)
		{
			pair->cap = atoi (rest);
			if (pair->cap < 3 || pair->cap > 900)
			{
				q_snprintf (error, sizeof (error), "line %d: cap is 3 to 900 seconds", lineno);
				return error;
			}
		}
		else if (!strcmp (key, "pre") || !strcmp (key, "post"))
		{
			flight_cmds_t *list = key[1] == 'r' ? &pair->pre[variant] : &pair->post[variant];
			if (!Flight_AddCmds (list, rest))
			{
				q_snprintf (error, sizeof (error), "line %d: too many commands (%d)", lineno, FLIGHT_MAX_CMDS);
				return error;
			}
		}
		else
		{
			q_snprintf (error, sizeof (error), "line %d: unknown directive '%s'", lineno, key);
			return error;
		}
	}
	if (!man.num_pairs)
		return "no pairs";
	for (int i = 0; i < man.num_pairs; ++i)
		if (!man.pairs[i].question[0])
			q_strlcpy (man.pairs[i].question, "Which fight was better?", sizeof (man.pairs[i].question));
	return NULL;
}

/* ---------------------------------------------------------------------------------------------
 * State
 * ------------------------------------------------------------------------------------------ */

typedef struct
{
	int	   ent;
	char   classname[48], kind[16];
	float  health0, last_health, dist, closest;
	double born, first_dmg, death; // seconds since the fight start / since it was first seen (-1: none)
	double stuck_total, stuck_run, stuck_longest;
	vec3_t last_pos, ring[11];
	int	   ring_n, ring_head;
	qboolean dead, hurt_player, written;
	int		 name_idx;
} flight_mon_t;

typedef struct
{
	char  name[40];
	float take;
} flight_class_t;

// One record per player of the flight, indexed by server slot. A slot whose client changes (a leaver
// replaced by a joiner) gets a new record and a new pid; pids are never reused within a flight.
typedef struct
{
	qboolean	 tracked, present;		 // has a record; is connected and in the world right now
	qboolean	 in_cell, end_written;	 // took part in the current fight; its player_end is already written
	qboolean	 elig, voted, tagged;	 // asked this pair's vote; has answered the vote / the tag
	qboolean	 fire_up, dead;			 // the fire button was seen up since the vote opened; died in this fight
	int			 pid, num_class, num_pos, digs;
	char		 name[40], last_attacker[48];
	const void	*conn; // the client's connection when it was first seen (a different one means another player)
	double		 death_t, last_hit_t;
	float		 dmg_total, health;
	flight_class_t cls[FLIGHT_MAX_CLASS];
	float		 pos[FLIGHT_MAX_POS][3];
} flight_pl_t;

static struct
{
	qboolean running, multi;
	int		 action, ci, total;
	FILE	*file;
	char	 path[MAX_OSPATH], base[96], player[40], return_map[MAX_QPATH];
	flight_pl_t pl[FLIGHT_SLOTS];
	int			next_pid, ops_seen;
	qboolean	roster_set;
	double		gone_since;
	double	 wall0, load_wall0, load_s;
	unsigned seed;
	int		 first_b[FLIGHT_MAX_PAIRS];
	int		 variant;
	char	 shell[32];
	// the cell
	qboolean cell_started, cell_ended, demo_on, wake_pending;
	double	 t0, phase_t, next_print, last_t, tick_acc, pos_acc, vote_t0;
	int		 target[3];		// edict numbers of the vote targets (0 = none)
	int		 ops0;
	int		 kills, total_mon, num_mon;
	char	 demo[96];
	unsigned rng;
	flight_mon_t   mon[FLIGHT_MAX_MON];
	char		   reason[16];
} fl;

static short flight_lookup[FLIGHT_LOOKUP];

static cvar_t flight_seed = {"flight_seed", "0", CVAR_NONE};
static cvar_t flight_demos = {"flight_demos", "1", CVAR_NONE};
static cvar_t flight_vote_style = {"flight_vote_style", "1", CVAR_NONE}; // 0 keys only, 1 keys and shootable targets
static cvar_t flight_vote_timeout = {"flight_vote_timeout", "30", CVAR_NONE}; // coop: seconds before a vote closes without the players who have not answered

typedef struct
{
	char  name[48];
	char *old;
} flight_saved_t;
static flight_saved_t flight_saved[FLIGHT_MAX_SAVED];
static int			  flight_num_saved;

// What a cell starts from, so a cell never inherits another's settings: the mod's own random
// population off, and everything else a pair is likely to touch at its default.
static const char *const flight_baseline[] = {
	"terrain_karst 0", "terrain_seed 1", "terrain_crawlers 0", "terrain_crawler_types monster_demon1:1:60:0.5", "terrain_crawler_pounce 360",
	"terrain_worm 0", "terrain_saucers 0", "terrain_yetis 0", "terrain_santabots 0", "terrain_ruins 0",
	"terrain_pathfind 1", "deathmatch 0", "coop 0", NULL};

// A coop flight keeps the server's own coop and deathmatch settings: the players are spawned as coop players.
static qboolean Flight_BaselineApplies (const char *line)
{
	return !fl.multi || (strncmp (line, "coop ", 5) && strncmp (line, "deathmatch ", 11));
}

/* ---------------------------------------------------------------------------------------------
 * JSON lines
 * ------------------------------------------------------------------------------------------ */

static char jbuf[24576];
static int	jlen;

static void J_Add (const char *fmt, ...) FUNC_PRINTF (1, 2);
static void J_Add (const char *fmt, ...)
{
	va_list ap;
	int		room = (int)sizeof (jbuf) - jlen - 4;
	if (room <= 0)
		return;
	va_start (ap, fmt);
	int n = q_vsnprintf (jbuf + jlen, (size_t)room, fmt, ap);
	va_end (ap);
	jlen += CLAMP (0, n, room - 1);
}

static void J_Escaped (const char *s)
{
	J_Add ("\"");
	for (; s && *s; ++s)
	{
		const unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\')
			J_Add ("\\%c", c);
		else if (c < 0x20)
			J_Add ("\\u%04x", c);
		else
			J_Add ("%c", c);
	}
	J_Add ("\"");
}

static void J_Begin (const char *type)
{
	jlen = 0;
	J_Add ("{\"type\":\"%s\"", type);
}

static void J_Str (const char *key, const char *value)
{
	J_Add (",\"%s\":", key);
	if (value)
		J_Escaped (value);
	else
		J_Add ("null");
}

static void J_Num (const char *key, double value, int decimals)
{
	if (value != value || value > 1e12 || value < -1e12)
		value = 0;
	J_Add (",\"%s\":%.*f", key, decimals, value);
}

static void J_Opt (const char *key, double value, int decimals) // a time that may not have happened (-1)
{
	if (value < 0)
		J_Add (",\"%s\":null", key);
	else
		J_Num (key, value, decimals);
}

static void J_Int (const char *key, int value)
{
	J_Add (",\"%s\":%d", key, value);
}

static void J_Bool (const char *key, qboolean value)
{
	J_Add (",\"%s\":%s", key, value ? "true" : "false");
}

static void J_End (void)
{
	J_Add ("}\n");
	if (fl.file)
	{
		fwrite (jbuf, 1, (size_t)jlen, fl.file);
		fflush (fl.file);
	}
}

/* ---------------------------------------------------------------------------------------------
 * Small helpers
 * ------------------------------------------------------------------------------------------ */

static double Flight_Time (void)
{
	return sv.qcvm.time;
}

static void Flight_SetPhase (int phase)
{
	sv_flight_phase = phase;
	fl.phase_t = Flight_Time ();
}

static const char *Flight_PhaseName (void)
{
	static const char *const names[] = {"idle", "loading", "step", "countdown", "fight", "after", "vote", "tag"};
	return sv_flight_phase >= 0 && sv_flight_phase <= FP_TAG ? names[sv_flight_phase] : "?";
}

static qcvm_t *Flight_Enter (void)
{
	qcvm_t *old = qcvm;
	if (old != &sv.qcvm) // already inside the server (a think or a frame hook): nothing to switch
		PR_SwitchQCVM (&sv.qcvm);
	return old;
}

static void Flight_Leave (qcvm_t *old)
{
	if (old != &sv.qcvm)
		PR_SwitchQCVM (old);
}


// The slot is a connected client that has spawned into the level.
static qboolean Flight_Live (int slot)
{
	if (!sv.active || slot < 0 || slot >= svs.maxclients)
		return false;
	const client_t *c = &svs.clients[slot];
	return c->active && c->spawned && c->edict && !c->edict->free;
}

// The server slot of a player edict, or -1.
static int Flight_SlotOf (edict_t *ent)
{
	const int n = NUM_FOR_EDICT (ent) - 1;
	return n >= 0 && n < svs.maxclients && n < FLIGHT_SLOTS ? n : -1;
}

// The first player in the world: what flight_spawn and the debug commands measure from.
static edict_t *Flight_Anchor (void)
{
	for (int i = 0; i < svs.maxclients; ++i)
		if (Flight_Live (i))
			return svs.clients[i].edict;
	return NULL;
}

static void Flight_Center (int slot, const char *text)
{
	if (!Flight_Live (slot))
		return;
	client_t *c = &svs.clients[slot];
	if (c->message.overflowed || c->message.cursize + (int)strlen (text) + 4 > c->message.maxsize / 2)
		return;
	MSG_WriteChar (&c->message, svc_centerprint);
	MSG_WriteString (&c->message, text);
}

static void Flight_CenterAll (const char *text)
{
	for (int i = 0; i < svs.maxclients; ++i)
		Flight_Center (i, text);
}

static unsigned Flight_Rand (void)
{
	fl.rng ^= fl.rng << 13;
	fl.rng ^= fl.rng >> 17;
	fl.rng ^= fl.rng << 5;
	return fl.rng;
}

static float Flight_Frand (void)
{
	return (float)(Flight_Rand () & 0xffffff) / (float)0x1000000;
}

static const char *Flight_Class (const edict_t *ed)
{
	return PR_GetString (ed->v.classname);
}

// "saucer", "yeti", "robotN", "crawler" or NULL
static const char *Flight_Kind (edict_t *ed)
{
	const char *k = SV_Enemies_KindName (ed);
	if (k)
		return k;
	return SV_Terrain_IsCrawlerEnt (ed) ? "crawler" : NULL;
}

// The first word of a console line, if it names a cvar: remembered, with its value, to restore.
static void Flight_ScanCmd (const char *line)
{
	char name[48];
	int	 n = 0;
	while (*line && *line != ' ' && *line != '\t' && n < (int)sizeof (name) - 1)
		name[n++] = *line++;
	name[n] = 0;
	cvar_t *var = n ? Cvar_FindVar (name) : NULL;
	if (!var)
		return;
	for (int i = 0; i < flight_num_saved; ++i)
		if (!strcmp (flight_saved[i].name, name))
			return;
	if (flight_num_saved == FLIGHT_MAX_SAVED)
		return;
	q_strlcpy (flight_saved[flight_num_saved].name, name, sizeof (flight_saved[0].name));
	flight_saved[flight_num_saved++].old = Flight_Dup (var->string);
}


static void Flight_SaveCvars (void)
{
	flight_num_saved = 0;
	for (int i = 0; flight_baseline[i]; ++i)
		if (Flight_BaselineApplies (flight_baseline[i]))
			Flight_ScanCmd (flight_baseline[i]);
	for (int i = 0; i < man.num_pairs; ++i)
		for (int k = 0; k < 3; ++k)
		{
			for (int j = 0; j < man.pairs[i].pre[k].count; ++j)
				Flight_ScanCmd (man.pairs[i].pre[k].line[j]);
			for (int j = 0; j < man.pairs[i].post[k].count; ++j)
				Flight_ScanCmd (man.pairs[i].post[k].line[j]);
		}
}

static void Flight_RestoreCvars (void)
{
	for (int i = 0; i < flight_num_saved; ++i)
	{
		Cvar_Set (flight_saved[i].name, flight_saved[i].old);
	}
}

static void Flight_FreeSaved (void)
{
	for (int i = 0; i < flight_num_saved; ++i)
	{
		free (flight_saved[i].old);
		flight_saved[i].old = NULL;
	}
	flight_num_saved = 0;
}

static void Flight_Exec (const char *line)
{
	Cmd_ExecuteString (line, src_command);
}

static const char *Flight_FirstWord (const char *line, char *out, size_t size)
{
	size_t n = 0;
	while (*line && *line != ' ' && *line != '\t' && n + 1 < size)
		out[n++] = *line++;
	out[n] = 0;
	return out;
}

/* ---------------------------------------------------------------------------------------------
 * Player: loadout, safety, respawn
 * ------------------------------------------------------------------------------------------ */

static void Flight_SetAmmoFunc (edict_t *ent)
{
	dfunction_t *f = ED_FindFunction ("W_SetCurrentAmmo");
	if (!f)
		return;
	pr_global_struct->self = EDICT_TO_PROG (ent);
	pr_global_struct->time = qcvm->time;
	PR_ExecuteProgram (f - qcvm->functions);
}

// The same kit every cell: every weapon, 100 shells, 200 nails, 100 rockets, 200 cells, full
// health, no armor, the super shotgun in hand. Set from the engine's side (no impulse 9, which
// stock refuses in some modes and mods may repurpose).
static void Flight_Loadout (edict_t *ent)
{
	int items = (int)ent->v.items;
	items &= ~(IT_SHELLS | IT_NAILS | IT_ROCKETS | IT_CELLS | IT_ARMOR1 | IT_ARMOR2 | IT_ARMOR3);
	items |= IT_SHOTGUN | IT_SUPER_SHOTGUN | IT_NAILGUN | IT_SUPER_NAILGUN | IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER | IT_LIGHTNING | IT_AXE;
	ent->v.items = (float)items;
	ent->v.ammo_shells = 100;
	ent->v.ammo_nails = 200;
	ent->v.ammo_rockets = 100;
	ent->v.ammo_cells = 200;
	ent->v.armorvalue = 0;
	ent->v.armortype = 0;
	ent->v.health = 100;
	ent->v.weapon = IT_SUPER_SHOTGUN;
	Flight_SetAmmoFunc (ent);
}

static void Flight_Respawn (edict_t *ent)
{
	pr_global_struct->time = qcvm->time;
	pr_global_struct->self = EDICT_TO_PROG (ent);
	if (pr_global_struct->SetNewParms)
		PR_ExecuteProgram (pr_global_struct->SetNewParms);
	pr_global_struct->self = EDICT_TO_PROG (ent);
	PR_ExecuteProgram (pr_global_struct->PutClientInServer);
	// the dead body's water state (-1 or -2 for a tossed corpse) is not a living player's; the private
	// walk check reads it before the next physics frame recomputes it
	ent->v.waterlevel = 0;
	ent->v.watertype = CONTENTS_EMPTY;
}

static void Flight_Safe (edict_t *ent, qboolean safe)
{
	int flags = (int)ent->v.flags;
	if (safe)
		flags |= FL_GODMODE | FL_NOTARGET;
	else
		flags &= ~(FL_GODMODE | FL_NOTARGET);
	ent->v.flags = (float)flags;
}

/* ---------------------------------------------------------------------------------------------
 * Cell records
 * ------------------------------------------------------------------------------------------ */

static const char *Flight_VariantName (int v)
{
	return v ? "b" : "a";
}

static const flight_pair_t *Flight_Pair (void)
{
	return &man.pairs[fl.ci / 2];
}

static void Flight_WriteMonster (flight_mon_t *m)
{
	if (m->written)
		return;
	m->written = true;
	const flight_pair_t *pair = Flight_Pair ();
	J_Begin ("monster");
	J_Str ("pair", pair->id);
	J_Str ("variant", Flight_VariantName (fl.variant));
	J_Str ("class", m->classname);
	J_Str ("kind", m->kind[0] ? m->kind : NULL);
	J_Num ("health0", m->health0, 0);
	J_Num ("born", m->born, 2);
	J_Opt ("first_dmg", m->first_dmg, 2);
	J_Opt ("death", m->death, 2);
	J_Num ("stuck_total", m->stuck_total, 1);
	J_Num ("stuck_longest", m->stuck_longest, 1);
	J_Num ("dist", m->dist, 0);
	J_Bool ("hurt_player", m->hurt_player);
	J_Num ("closest", m->closest, 0);
	J_End ();
}

static void Flight_AddMonster (edict_t *ed, int index, double t)
{
	if (fl.num_mon >= FLIGHT_MAX_MON || index >= FLIGHT_LOOKUP)
		return;
	flight_mon_t *m = &fl.mon[fl.num_mon];
	memset (m, 0, sizeof (*m));
	m->ent = index;
	q_strlcpy (m->classname, Flight_Class (ed), sizeof (m->classname));
	const char *kind = Flight_Kind (ed);
	if (kind)
		q_strlcpy (m->kind, kind, sizeof (m->kind));
	m->name_idx = ed->v.classname;
	m->health0 = m->last_health = ed->v.health;
	m->born = t;
	m->first_dmg = m->death = -1;
	m->closest = 1e9f;
	VectorCopy (ed->v.origin, m->last_pos);
	VectorCopy (ed->v.origin, m->ring[0]);
	m->ring_n = 1;
	flight_lookup[index] = (short)fl.num_mon++;
	++fl.total_mon;
}

static void Flight_ScanMonsters (double t)
{
	const int limit = q_min (qcvm->num_edicts, FLIGHT_LOOKUP);
	for (int i = svs.maxclients + 1; i < limit; ++i)
	{
		if (flight_lookup[i] >= 0)
			continue;
		edict_t *ed = EDICT_NUM (i);
		if (ed->free || !((int)ed->v.flags & FL_MONSTER) || ed->v.health <= 0)
			continue;
		Flight_AddMonster (ed, i, t);
	}
}

static int Flight_Alive (void)
{
	int alive = 0;
	for (int i = 0; i < fl.num_mon; ++i)
		if (!fl.mon[i].dead)
			++alive;
	return alive;
}


static void Flight_AddClass (flight_class_t *list, int *num, const char *name, float take)
{
	for (int i = 0; i < *num; ++i)
		if (!strcmp (list[i].name, name))
		{
			list[i].take += take;
			return;
		}
	if (*num == FLIGHT_MAX_CLASS)
		return;
	q_strlcpy (list[*num].name, name, sizeof (list[0].name));
	list[(*num)++].take = take;
}

static void Flight_WriteClasses (const flight_class_t *list, int num)
{
	J_Add (",\"dmg_by_class\":{");
	for (int i = 0; i < num; ++i)
	{
		J_Add (i ? "," : "");
		J_Escaped (list[i].name);
		J_Add (":%.0f", list[i].take);
	}
	J_Add ("}");
}

/* ---------------------------------------------------------------------------------------------
 * The players of the flight
 * ------------------------------------------------------------------------------------------ */

// ,"pid":N,"name":"..." for a record that is about one player
static void Flight_PlayerFields (int slot)
{
	J_Int ("pid", fl.pl[slot].pid);
	J_Str ("name", fl.pl[slot].name);
}

static void Flight_ResetCellPlayer (flight_pl_t *pl)
{
	pl->in_cell = pl->end_written = pl->dead = false;
	pl->num_class = pl->num_pos = pl->digs = 0;
	pl->dmg_total = 0;
	pl->last_attacker[0] = 0;
	pl->last_hit_t = -1000;
	pl->death_t = -1;
	pl->health = 0;
}

static void Flight_PlayerJoined (int slot)
{
	flight_pl_t *pl = &fl.pl[slot];
	const client_t *c = &svs.clients[slot];
	memset (pl, 0, sizeof (*pl));
	Flight_ResetCellPlayer (pl);
	pl->tracked = true;
	pl->pid = ++fl.next_pid;
	q_strlcpy (pl->name, c->name, sizeof (pl->name));
	pl->conn = c->netconnection;
	J_Begin ("player_join");
	Flight_PlayerFields (slot);
	J_Int ("slot", slot);
	J_Int ("cell", fl.ci + 1);
	J_Str ("phase", sv_flight_phase == FP_IDLE ? "start" : sv_flight_phase == FP_LOADING ? "loading" : Flight_PhaseName ());
	J_End ();
	Con_Printf ("flight: player %d (%s) joined the flight\n", pl->pid, pl->name);
	if (fl.multi && sv_flight_phase >= FP_COUNTDOWN)
	{
		// arrived while the flight was running: the same kit, safe, and in the next fight
		qcvm_t	*old = Flight_Enter ();
		edict_t *ent = svs.clients[slot].edict;
		Flight_Loadout (ent);
		Flight_Safe (ent, true);
		Flight_Leave (old);
		if (sv_flight_phase != FP_COUNTDOWN)
			Flight_Center (slot, "A tasting flight is running.\nYou join at the next fight.");
	}
}

static void Flight_PlayerEnd (int slot, qboolean left);

static void Flight_PlayerLeft (int slot)
{
	flight_pl_t *pl = &fl.pl[slot];
	if (fl.cell_started && !fl.cell_ended)
		Flight_PlayerEnd (slot, true);
	J_Begin ("player_leave");
	Flight_PlayerFields (slot);
	J_Int ("cell", fl.ci + 1);
	J_Str ("phase", Flight_PhaseName ());
	J_End ();
	Con_Printf ("flight: player %d (%s) left the flight\n", pl->pid, pl->name);
	pl->tracked = pl->present = false;
}

// Every server frame: notice joiners and leavers, and who is in the world right now. A slot whose client
// connection changed is another player. (A solo flight keeps its one player across the map commands it
// issues, which build a new server; only a coop flight tells players apart.)
static void Flight_Sync (void)
{
	for (int i = 0; i < svs.maxclients && i < FLIGHT_SLOTS; ++i)
	{
		flight_pl_t	   *pl = &fl.pl[i];
		const client_t *c = &svs.clients[i];
		if (pl->tracked && fl.multi && (!c->active || c->netconnection != pl->conn))
			Flight_PlayerLeft (i);
		if (!pl->tracked && Flight_Live (i))
			Flight_PlayerJoined (i);
		pl->present = pl->tracked && Flight_Live (i);
	}
}

// Who takes part in the current fight: whoever is in the world when it begins (or is skipped).
static void Flight_SetRoster (void)
{
	if (fl.roster_set)
		return;
	fl.roster_set = true;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		fl.pl[i].in_cell = fl.pl[i].tracked && fl.pl[i].present;
}

static int Flight_OpCount (void)
{
	const terrain_op_t *ops;
	return SV_Terrain_OpLog (&ops);
}

static void Flight_CellContext (void)
{
	const flight_pair_t *pair = Flight_Pair ();
	J_Str ("pair", pair->id);
	J_Str ("variant", Flight_VariantName (fl.variant));
	J_Int ("order", fl.ci % 2 + 1);
}


static void Flight_WriteCellStart (void)
{
	if (fl.cell_started)
		return;
	fl.cell_started = true;
	Flight_SetRoster ();
	const flight_pair_t *pair = Flight_Pair ();
	J_Begin ("cell_start");
	Flight_CellContext ();
	J_Int ("cell", fl.ci + 1);
	J_Str ("shell", fl.shell);
	J_Int ("cap", pair->cap);
	J_Num ("load_s", fl.load_s, 2);
	J_Add (",\"players\":[");
	qboolean first_player = true;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		if (fl.pl[i].tracked && fl.pl[i].in_cell)
		{
			J_Add ("%s%d", first_player ? "" : ",", fl.pl[i].pid);
			first_player = false;
		}
	J_Add ("]");
	J_Add (",\"commands\":[");
	qboolean first = true;
	for (int k = 0; k < 4; ++k)
	{
		const flight_cmds_t *list = k < 2 ? &pair->pre[k ? 1 + fl.variant : 0] : &pair->post[k == 2 ? 0 : 1 + fl.variant];
		for (int j = 0; j < list->count; ++j)
		{
			J_Add (first ? "" : ",");
			J_Escaped (list->line[j]);
			first = false;
		}
	}
	J_Add ("]");
	J_Int ("monsters", fl.total_mon);
	J_Add (",\"roster\":{");
	char names[FLIGHT_MAX_CLASS][48];
	int	 counts[FLIGHT_MAX_CLASS], num = 0;
	for (int i = 0; i < fl.num_mon; ++i)
	{
		const char *label = fl.mon[i].kind[0] ? fl.mon[i].kind : fl.mon[i].classname;
		int			j;
		for (j = 0; j < num; ++j)
			if (!strcmp (names[j], label))
				break;
		if (j == num && num < FLIGHT_MAX_CLASS)
		{
			q_strlcpy (names[num], label, sizeof (names[0]));
			counts[num++] = 0;
		}
		if (j < num)
			++counts[j];
	}
	for (int j = 0; j < num; ++j)
	{
		J_Add (j ? "," : "");
		J_Escaped (names[j]);
		J_Add (":%d", counts[j]);
	}
	J_Add ("}");
	J_End ();
}

// One player's numbers for the fight that is ending (or that they are leaving).
static void Flight_PlayerEnd (int slot, qboolean left)
{
	flight_pl_t *pl = &fl.pl[slot];
	if (!pl->tracked || !pl->in_cell || pl->end_written || !fl.cell_started)
		return;
	pl->end_written = true;
	if (Flight_Live (slot))
		pl->health = svs.clients[slot].edict->v.health;
	J_Begin ("player_end");
	Flight_CellContext ();
	Flight_PlayerFields (slot);
	J_Bool ("left", left);
	J_Bool ("died", pl->dead);
	J_Opt ("death_t", pl->dead ? pl->death_t : -1.0, 2);
	J_Num ("dmg_total", pl->dmg_total, 0);
	Flight_WriteClasses (pl->cls, pl->num_class);
	J_Int ("terrain_digs", pl->digs);
	J_Add (",\"pos\":[");
	for (int i = 0; i < pl->num_pos; ++i)
		J_Add ("%s[%d,%d,%d]", i ? "," : "", (int)floorf (pl->pos[i][0] + 0.5f), (int)floorf (pl->pos[i][1] + 0.5f), (int)floorf (pl->pos[i][2] + 0.5f));
	J_Add ("]");
	J_Num ("player_health", pl->health, 0);
	J_End ();
}


static void Flight_EndCell (const char *reason, double delay)
{
	if (fl.cell_ended)
		return;
	Flight_WriteCellStart (); // a cell skipped in its countdown still gets both records
	fl.cell_ended = true;
	q_strlcpy (fl.reason, reason, sizeof (fl.reason));
	const double t = sv_flight_phase == FP_FIGHT ? Flight_Time () - fl.t0 : 0.0;
	for (int i = 0; i < fl.num_mon; ++i)
		Flight_WriteMonster (&fl.mon[i]);
	// every player's own numbers, then the fight's: the sum over the players
	flight_class_t sum[FLIGHT_MAX_CLASS];
	int			   num_sum = 0;
	float		   dmg_total = 0;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
	{
		flight_pl_t *pl = &fl.pl[i];
		if (!pl->tracked || !pl->in_cell)
			continue;
		Flight_PlayerEnd (i, false);
		dmg_total += pl->dmg_total;
		for (int k = 0; k < pl->num_class; ++k)
			Flight_AddClass (sum, &num_sum, pl->cls[k].name, pl->cls[k].take);
	}
	J_Begin ("cell_end");
	Flight_CellContext ();
	J_Str ("reason", reason);
	J_Num ("duration", t, 2);
	J_Int ("kills", fl.kills);
	J_Int ("total", fl.total_mon);
	J_Num ("dmg_total", dmg_total, 0);
	Flight_WriteClasses (sum, num_sum);
	J_Int ("terrain_ops", Flight_OpCount () - fl.ops0);
	J_Str ("demo", fl.demo_on ? fl.demo : NULL);
	J_End ();
	if (fl.demo_on && cls.demorecording)
		Cbuf_AddText ("stop\n");
	Flight_SetPhase (FP_AFTER);
	fl.phase_t = Flight_Time () + delay - 1.0; // AFTER waits one second past this; see Flight_Frame
	Con_Printf ("flight: cell %d of %d ended (%s, %.1f s, %d of %d down)\n", fl.ci + 1, fl.total, reason, t, fl.kills, fl.total_mon);
}

/* ---------------------------------------------------------------------------------------------
 * Damage taken by the player
 * ------------------------------------------------------------------------------------------ */

static edict_t *Flight_Attacker (edict_t *inflictor)
{
	edict_t *a = inflictor;
	for (int hop = 0; hop < 3; ++hop)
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


void SV_Flight_Damage (edict_t *ent)
{
	if (sv_flight_phase != FP_FIGHT || !sv.active)
		return;
	const int slot = Flight_SlotOf (ent);
	if (slot < 0 || !fl.pl[slot].in_cell)
		return;
	flight_pl_t *pl = &fl.pl[slot];
	edict_t		*inflictor = PROG_TO_EDICT (ent->v.dmg_inflictor);
	edict_t		*attacker = Flight_Attacker (inflictor);
	const char	*kind = Flight_Kind (attacker);
	const char	*aclass = Flight_Class (attacker);
	const double t = Flight_Time () - fl.t0;
	J_Begin ("dmg");
	Flight_CellContext ();
	Flight_PlayerFields (slot);
	J_Num ("t", t, 2);
	J_Num ("take", ent->v.dmg_take, 0);
	J_Num ("save", ent->v.dmg_save, 0);
	J_Str ("inflictor", Flight_Class (inflictor));
	J_Str ("attacker", aclass);
	J_Str ("kind", kind);
	J_Num ("health", ent->v.health, 0);
	J_End ();
	pl->dmg_total += ent->v.dmg_take;
	Flight_AddClass (pl->cls, &pl->num_class, kind ? kind : aclass, ent->v.dmg_take);
	q_strlcpy (pl->last_attacker, kind ? kind : aclass, sizeof (pl->last_attacker));
	pl->last_hit_t = t;
	const int index = NUM_FOR_EDICT (attacker);
	if (index < FLIGHT_LOOKUP && flight_lookup[index] >= 0)
		fl.mon[flight_lookup[index]].hurt_player = true;
}

/* ---------------------------------------------------------------------------------------------
 * The fight: per-frame tracking
 * ------------------------------------------------------------------------------------------ */


// The player that a terrain op most likely came from: the nearest one in the fight within reach. The
// engine does not record who dug, so this is a guess; a worm's or a monster's digs near a player count too.
static void Flight_AttributeDigs (void)
{
	const terrain_op_t *ops;
	const int			n = SV_Terrain_OpLog (&ops);
	if (n < fl.ops_seen)
		fl.ops_seen = n;
	for (; fl.ops_seen < n; ++fl.ops_seen)
	{
		const terrain_op_t *op = &ops[fl.ops_seen];
		if (op->kind != TERRAIN_OP_DIG || !terrain_active)
			continue;
		vec3_t at;
		for (int k = 0; k < 3; ++k)
			at[k] = (float)terrain_active->origin[k] + (float)op->center[k] * (float)TERRAIN_CELL / (float)TERRAIN_SUB;
		int	  best = -1;
		float best_d = 768.0f;
		for (int i = 0; i < FLIGHT_SLOTS; ++i)
		{
			if (!fl.pl[i].tracked || !fl.pl[i].in_cell || !fl.pl[i].present)
				continue;
			vec3_t d;
			VectorSubtract (svs.clients[i].edict->v.origin, at, d);
			if (VectorLength (d) < best_d)
			{
				best_d = VectorLength (d);
				best = i;
			}
		}
		if (best >= 0)
			++fl.pl[best].digs;
	}
}

static void Flight_Track (double t)
{
	Flight_ScanMonsters (t);
	fl.tick_acc += host_frametime;
	const qboolean tick = fl.tick_acc >= 0.1;
	if (tick)
		fl.tick_acc -= 0.1;
	for (int i = 0; i < fl.num_mon; ++i)
	{
		flight_mon_t *m = &fl.mon[i];
		if (m->dead)
			continue;
		edict_t *ed = EDICT_NUM (m->ent);
		if (ed->free || ed->v.classname != m->name_idx)
		{
			// gone without dying (removed, or the slot was reused)
			m->dead = true;
			m->death = t - m->born;
			++fl.kills;
			flight_lookup[m->ent] = -1;
			Flight_WriteMonster (m);
			continue;
		}
		if (!m->kind[0])
		{
			const char *kind = Flight_Kind (ed);
			if (kind)
				q_strlcpy (m->kind, kind, sizeof (m->kind));
		}
		const float health = ed->v.health;
		if (health < m->last_health - 0.01f && m->first_dmg < 0)
			m->first_dmg = t - m->born;
		m->last_health = health;
		vec3_t step;
		VectorSubtract (ed->v.origin, m->last_pos, step);
		const float moved = VectorLength (step);
		if (moved < 256.0f)
			m->dist += moved;
		VectorCopy (ed->v.origin, m->last_pos);
		for (int p = 0; p < FLIGHT_SLOTS; ++p)
		{
			if (!fl.pl[p].tracked || !fl.pl[p].in_cell || !fl.pl[p].present)
				continue;
			vec3_t to_player;
			VectorSubtract (ed->v.origin, svs.clients[p].edict->v.origin, to_player);
			m->closest = q_min (m->closest, VectorLength (to_player));
		}
		if (health <= 0)
		{
			m->dead = true;
			m->death = t - m->born;
			++fl.kills;
			Flight_WriteMonster (m);
			continue;
		}
		if (tick)
		{
			m->ring_head = (m->ring_head + 1) % 11;
			VectorCopy (ed->v.origin, m->ring[m->ring_head]);
			if (m->ring_n < 11)
				++m->ring_n;
			const qboolean hunting = ed->v.enemy != 0 && PROG_TO_EDICT (ed->v.enemy) != qcvm->edicts;
			if (hunting && m->ring_n == 11)
			{
				vec3_t d;
				VectorSubtract (ed->v.origin, m->ring[(m->ring_head + 1) % 11], d); // the oldest sample: 1.0 s back
				if (VectorLength (d) < 16.0f)
				{
					m->stuck_total += 0.1;
					m->stuck_run += 0.1;
					m->stuck_longest = q_max (m->stuck_longest, m->stuck_run);
				}
				else
					m->stuck_run = 0;
			}
			else
				m->stuck_run = 0;
		}
	}
	fl.pos_acc += host_frametime;
	const qboolean sample = fl.pos_acc >= 1.0;
	if (sample)
		fl.pos_acc -= 1.0;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
	{
		flight_pl_t *pl = &fl.pl[i];
		if (!pl->tracked || !pl->in_cell || !pl->present)
			continue;
		edict_t *ent = svs.clients[i].edict;
		pl->health = ent->v.health;
		if (!pl->dead && (ent->v.health <= 0 || ent->v.deadflag != DEAD_NO))
		{
			pl->dead = true;
			pl->death_t = t;
			J_Begin ("death");
			Flight_CellContext ();
			Flight_PlayerFields (i);
			J_Num ("t", t, 2);
			J_Str ("last_attacker", pl->last_attacker[0] ? pl->last_attacker : NULL);
			J_Add (",\"pos\":[%.0f,%.0f,%.0f]", ent->v.origin[0], ent->v.origin[1], ent->v.origin[2]);
			J_End ();
		}
		if (sample && !pl->dead && pl->num_pos < FLIGHT_MAX_POS)
		{
			VectorCopy (ent->v.origin, pl->pos[pl->num_pos]);
			++pl->num_pos;
		}
	}
	Flight_AttributeDigs ();
}

/* ---------------------------------------------------------------------------------------------
 * Flight lifecycle
 * ------------------------------------------------------------------------------------------ */

static void Flight_StartCell (int ci);
static void Flight_FreeTargets (void);

static void Flight_Queue (int action)
{
	fl.action = action;
	Flight_SetPhase (FP_STEP);
	Cbuf_AddText ("flight_step\n");
}


static void Flight_Finish (qboolean completed, const char *why)
{
	if (!fl.running)
		return;
	if (fl.cell_started && !fl.cell_ended && sv.active && fl.total > 0)
		Flight_EndCell ("stopped", 0);
	J_Begin ("footer");
	J_Bool ("completed", completed);
	J_Num ("duration", Sys_DoubleTime () - fl.wall0, 1);
	J_Int ("cells", fl.ci + (completed ? 1 : 0));
	J_Str ("note", why);
	J_End ();
	if (fl.file)
		fclose (fl.file);
	fl.file = NULL;
	Flight_FreeTargets ();
	Flight_RestoreCvars ();
	Flight_FreeSaved ();
	if (fl.demo_on && cls.demorecording)
		Cbuf_AddText ("stop\n");
	if (sv.active)
	{
		qcvm_t *old = Flight_Enter ();
		for (int i = 0; i < svs.maxclients; ++i)
			if (Flight_Live (i) && svs.clients[i].edict->v.health > 0)
				Flight_Safe (svs.clients[i].edict, false);
		Flight_Leave (old);
	}
	fl.running = false;
	fl.action = ACT_NONE;
	sv_flight_phase = FP_IDLE;
	if (completed)
	{
		Con_Printf ("flight: finished. Results: %s\n", fl.path);
		if (!fl.multi)
			Flight_CenterAll (va ("Flight complete\n\n%s", fl.path));
		else
			Flight_CenterAll ("Flight complete.\nBack to the hub.");
	}
	else
		Con_Printf ("flight: ended early (%s). Partial results: %s\n", why, fl.path);
	// a coop flight ends with everyone back where the portal was
	qboolean anyone = false;
	for (int i = 0; i < svs.maxclients; ++i)
		anyone = anyone || svs.clients[i].active;
	if (fl.multi && fl.return_map[0] && sv.active && anyone)
	{
		Con_Printf ("flight: back to %s\n", fl.return_map);
		Cbuf_AddText (va ("changelevel %s\n", fl.return_map));
	}
}


static void Flight_ResetCvars (void)
{
	Flight_RestoreCvars ();
	for (int i = 0; flight_baseline[i]; ++i)
		if (Flight_BaselineApplies (flight_baseline[i]))
			Flight_Exec (flight_baseline[i]);
}


static void Flight_StartCell (int ci)
{
	fl.ci = sv_flight_cell = ci;
	const int			 pair_index = ci / 2;
	const flight_pair_t *pair = &man.pairs[pair_index];
	const qboolean		 first = ci % 2 == 0;
	fl.variant = (first ? fl.first_b[pair_index] : !fl.first_b[pair_index]) ? 1 : 0;
	const char *shell = pair->shell[1 + fl.variant][0] ? pair->shell[1 + fl.variant] : pair->shell[0];
	q_strlcpy (fl.shell, shell, sizeof (fl.shell));
	memset (flight_lookup, 0xff, sizeof (flight_lookup));
	fl.num_mon = fl.total_mon = fl.kills = 0;
	fl.cell_started = fl.cell_ended = fl.demo_on = fl.wake_pending = fl.roster_set = false;
	fl.demo[0] = 0;
	fl.tick_acc = fl.pos_acc = 0;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		Flight_ResetCellPlayer (&fl.pl[i]);
	char path[MAX_QPATH];
	q_snprintf (path, sizeof (path), "maps/%s.bsp", shell);
	if (!COM_FileExists (path, NULL))
	{
		Flight_Finish (false, va ("the server has no map %s", shell));
		return;
	}
	Flight_ResetCvars ();
	for (int k = 0; k < 2; ++k)
	{
		const flight_cmds_t *list = &pair->pre[k ? 1 + fl.variant : 0];
		for (int j = 0; j < list->count; ++j)
			Flight_Exec (list->line[j]);
	}
	char cmd[200];
	if (fl.multi)
		q_snprintf (cmd, sizeof (cmd), "changelevel %s", shell); // `map` would drop every client
	else if (flight_demos.value)
	{
		q_snprintf (fl.demo, sizeof (fl.demo), "flight/%s-c%02d", fl.base, ci + 1);
		q_snprintf (cmd, sizeof (cmd), "record %s %s", fl.demo, shell);
	}
	else
		q_snprintf (cmd, sizeof (cmd), "map %s", shell);
	Flight_SetPhase (FP_LOADING);
	fl.load_wall0 = Sys_DoubleTime ();
	Flight_Exec (cmd);
	if (!sv.active || strcmp (sv.name, shell))
	{
		Flight_Finish (false, va ("could not load map %s", shell));
		return;
	}
	fl.demo_on = !fl.multi && flight_demos.value && cls.demorecording;
	fl.last_t = 0;
	fl.phase_t = Flight_Time (); // the new server's clock starts over
}

// The player is in the new map: tidy the cave, run the cell's post commands, give the loadout and
// start the countdown. Runs from the command buffer (flight_step).

static void Flight_Spawned (void)
{
	const flight_pair_t *pair = Flight_Pair ();
	fl.load_s = Sys_DoubleTime () - fl.load_wall0;
	fl.rng = fl.seed * 2654435761u + (unsigned)(fl.ci / 2 + 1) * 0x9E3779B1u;
	if (!fl.rng)
		fl.rng = 1;
	qcvm_t *old = Flight_Enter ();
	int		purged = 0;
	if (!(int)Cvar_VariableValue ("terrain_karst"))
	{
		// The map's own monsters are not part of the cell; the engine's (crawlers, saucers, yetis,
		// robots, which the manifest asked for with cvars) stay.
		for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
		{
			edict_t *ed = EDICT_NUM (i);
			if (ed->free || strncmp (Flight_Class (ed), "monster_", 8) || Flight_Kind (ed))
				continue;
			ED_Free (ed);
			++purged;
		}
	}
	Flight_Leave (old);
	for (int k = 0; k < 2; ++k)
	{
		const flight_cmds_t *list = &pair->post[k ? 1 + fl.variant : 0];
		for (int j = 0; j < list->count; ++j)
		{
			char word[48];
			if (!strcmp (Flight_FirstWord (list->line[j], word, sizeof (word)), "terrain_wake"))
				fl.wake_pending = true; // runs when the fight starts, not before
			else
				Flight_Exec (list->line[j]);
		}
	}
	old = Flight_Enter ();
	for (int i = 0; i < svs.maxclients; ++i)
		if (Flight_Live (i))
		{
			Flight_Loadout (svs.clients[i].edict);
			Flight_Safe (svs.clients[i].edict, true);
		}
	Flight_Leave (old);
	fl.last_t = Flight_Time ();
	fl.next_print = 0;
	Flight_SetPhase (FP_COUNTDOWN);
	Con_Printf ("flight: cell %d of %d loaded in %.2f s (%d map monsters removed)\n", fl.ci + 1, fl.total, fl.load_s, purged);
}


static void Flight_BeginFight (void)
{
	const flight_pair_t *pair = Flight_Pair ();
	qcvm_t				*old = Flight_Enter ();
	Flight_Sync ();
	Flight_SetRoster ();
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		if (fl.pl[i].tracked && fl.pl[i].in_cell && Flight_Live (i))
			Flight_Safe (svs.clients[i].edict, false);
	fl.t0 = Flight_Time ();
	fl.ops0 = fl.ops_seen = Flight_OpCount ();
	Flight_ScanMonsters (0);
	Flight_Leave (old);
	Flight_WriteCellStart ();
	if (fl.wake_pending)
		for (int k = 0; k < 2; ++k)
		{
			const flight_cmds_t *list = &pair->post[k ? 1 + fl.variant : 0];
			for (int j = 0; j < list->count; ++j)
			{
				char word[48];
				if (!strcmp (Flight_FirstWord (list->line[j], word, sizeof (word)), "terrain_wake"))
					Flight_Exec (list->line[j]);
			}
		}
	fl.last_t = Flight_Time ();
	Flight_SetPhase (FP_FIGHT);
}

/* ---------------------------------------------------------------------------------------------
 * Vote targets: three labelled balls in front of the player, shot to vote (no keys needed in VR).
 * The server makes the entities (stock model, no QuakeC); the labels are drawn by the renderer from
 * SV_Flight_TargetLabel. The aim is the weapon hand's pose when the command carries one, else the view.
 * ------------------------------------------------------------------------------------------ */

#define FLIGHT_TARGETS		 3
#define FLIGHT_TARGET_MODEL	 "progs/lavaball.mdl"
#define FLIGHT_TARGET_RADIUS 28.0f
#define FLIGHT_TARGET_ARC	 38.0f // degrees between neighbours

static const char *const flight_target_label[FLIGHT_TARGETS] = {"1 FIRST", "2 SECOND", "3 SAME"};
static const char *const flight_target_raw[FLIGHT_TARGETS] = {"1", "2", "same"};
static float			 flight_label_origin[FLIGHT_TARGETS][3];
static int				 flight_label_count;

static void Flight_FreeTargets (void)
{
	flight_label_count = 0;
	if (!sv.active)
	{
		memset (fl.target, 0, sizeof (fl.target));
		return;
	}
	qcvm_t *old = Flight_Enter ();
	for (int i = 0; i < FLIGHT_TARGETS; ++i)
	{
		if (fl.target[i] > svs.maxclients && fl.target[i] < qcvm->num_edicts)
		{
			edict_t *ed = EDICT_NUM (fl.target[i]);
			if (!ed->free && !strcmp (PR_GetString (ed->v.classname), "flight_target"))
				ED_Free (ed);
		}
		fl.target[i] = 0;
	}
	Flight_Leave (old);
}

static void Flight_SpawnTargets (edict_t *player)
{
	flight_label_count = 0;
	if (flight_vote_style.value < 1)
		return;
	const int model = SV_Precache_Model (FLIGHT_TARGET_MODEL);
	vec3_t	  eye;
	VectorAdd (player->v.origin, player->v.view_ofs, eye);
	const float base = player->v.fixangle ? player->v.angles[1] : player->v.v_angle[1];
	for (int i = 0; i < FLIGHT_TARGETS; ++i)
	{
		const float yaw = (base + (1 - i) * FLIGHT_TARGET_ARC) * ((float)M_PI / 180.0f);
		vec3_t		dir = {cosf (yaw), sinf (yaw), 0.0f}, far, at;
		VectorMA (eye, 176.0f, dir, far);
		const trace_t tr = SV_Move (eye, vec3_origin, vec3_origin, far, MOVE_NOMONSTERS, player);
		const float	  dist = q_max (tr.fraction * 176.0f - 32.0f, 48.0f); // short of a wall, but never on top of the player
		VectorMA (eye, dist, dir, at);
		at[2] -= 30.0f; // below the centre of the view, where the prompt text is
		edict_t *ed = ED_Alloc ();
		ed->v.classname = PR_SetEngineString ("flight_target");
		ed->v.movetype = MOVETYPE_NONE;
		ed->v.solid = SOLID_NOT;
		ed->v.modelindex = (float)(sv.models[model] ? model : 0);
		if (ed->v.modelindex)
			ed->v.model = PR_SetEngineString (FLIGHT_TARGET_MODEL);
		ed->v.effects = i == 0 ? 64.0f : i == 1 ? 128.0f : 192.0f; // EF_BLUE, EF_RED, both
		VectorCopy (at, ed->v.origin);
		SV_LinkEdict (ed, false);
		fl.target[i] = NUM_FOR_EDICT (ed);
		VectorCopy (at, flight_label_origin[i]);
	}
	flight_label_count = FLIGHT_TARGETS;
}

// For the renderer, which only exists on the machine that hosts a listen server: where label `index` goes
// and what it says; false when no vote is showing it to the local player. A client of a dedicated server
// has no server state to read this from, so the coop prompt names the balls by colour instead.

qboolean SV_Flight_TargetLabel (int index, vec3_t origin, const char **label)
{
	if (!fl.running || sv_flight_phase != FP_VOTE || index < 0 || index >= flight_label_count)
		return false;
	if (fl.pl[0].voted || (fl.multi && !fl.pl[0].elig)) // the local player (slot 0 of a listen server) has answered
		return false;
	VectorCopy (flight_label_origin[index], origin);
	*label = flight_target_label[index];
	return true;
}

// Which target the player's aim passes through (the nearest along the ray), or -1.

static int Flight_TargetAimed (int slot)
{
	edict_t			*player = svs.clients[slot].edict;
	const usercmd_t *cmd = &svs.clients[slot].cmd;
	vec3_t			 angles, eye, forward, right, up;
	VectorCopy (player->v.v_angle, angles);
	VectorAdd (player->v.origin, player->v.view_ofs, eye);
	if (cmd->vr_active && cmd->vr_handpos_relative && VectorLength (cmd->vr_handpos) <= 96.0f && isfinite (cmd->vr_handrot[0]) && isfinite (cmd->vr_handrot[1]) &&
		isfinite (cmd->vr_handrot[2]) && isfinite (cmd->vr_handpos[0]) && isfinite (cmd->vr_handpos[1]) && isfinite (cmd->vr_handpos[2]))
	{
		VectorAdd (player->v.origin, cmd->vr_handpos, eye);
		VectorCopy (cmd->vr_handrot, angles);
	}
	AngleVectors (angles, forward, right, up);
	int	  best = -1;
	float best_t = 1e30f;
	for (int i = 0; i < FLIGHT_TARGETS && i < flight_label_count; ++i)
	{
		vec3_t to;
		VectorSubtract (flight_label_origin[i], eye, to);
		const float along = DotProduct (to, forward);
		if (along <= 0.0f)
			continue;
		const float off2 = DotProduct (to, to) - along * along;
		if (off2 > FLIGHT_TARGET_RADIUS * FLIGHT_TARGET_RADIUS || along >= best_t)
			continue;
		const trace_t tr = SV_Move (eye, vec3_origin, vec3_origin, flight_label_origin[i], MOVE_NOMONSTERS, player);
		if (tr.fraction < 1.0f)
			continue; // rock in the way
		best = i;
		best_t = along;
	}
	return best;
}


static void Flight_VotePrep (void)
{
	Flight_Exec ("terrain_clearmonsters all");
	qcvm_t *old = Flight_Enter ();
	int		eligible = 0;
	edict_t *anchor = NULL;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
	{
		flight_pl_t *pl = &fl.pl[i];
		pl->voted = pl->tagged = pl->fire_up = false;
		pl->elig = pl->tracked && pl->present && pl->in_cell;
		if (!Flight_Live (i))
			continue;
		edict_t *ent = svs.clients[i].edict;
		// A coop vote gathers everyone at the spawn points, where the three balls are in front of all of
		// them; a solo player stays where the fight left them unless they died (not the stock restart,
		// which re-runs the map).
		if (fl.multi || ent->v.health <= 0 || ent->v.deadflag != DEAD_NO)
			Flight_Respawn (ent);
		ent->v.health = 100;
		Flight_Safe (ent, true);
		if (pl->elig)
		{
			++eligible;
			if (!anchor)
				anchor = ent;
		}
	}
	if (!anchor)
		anchor = Flight_Anchor ();
	if (anchor)
		Flight_SpawnTargets (anchor);
	Flight_Leave (old);
	fl.vote_t0 = Flight_Time ();
	fl.next_print = 0;
	fl.last_t = Flight_Time ();
	Flight_SetPhase (FP_VOTE);
	Con_Printf ("flight: vote open for %s (%d players)\n", Flight_Pair ()->id, eligible);
}

static void Flight_Step_f (void)
{
	const int action = fl.action;
	fl.action = ACT_NONE;
	if (!fl.running || sv_flight_phase != FP_STEP || action == ACT_NONE)
		return;
	switch (action)
	{
	case ACT_SPAWNED:
		Flight_Spawned ();
		break;
	case ACT_FIGHT:
		Flight_BeginFight ();
		break;
	case ACT_NEXT:
		if (fl.ci % 2 == 0)
			Flight_StartCell (fl.ci + 1);
		else
			Flight_VotePrep ();
		break;
	case ACT_NEXTPAIR:
		if (fl.ci + 1 >= fl.total)
			Flight_Finish (true, NULL);
		else
			Flight_StartCell (fl.ci + 1);
		break;
	}
}


// Who still has to answer: players asked this pair's vote who are in the world and have not voted.
static int Flight_Waiting (int *asked)
{
	int waiting = 0, n = 0;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
	{
		const flight_pl_t *pl = &fl.pl[i];
		if (!pl->tracked || !pl->elig || !pl->present)
			continue;
		++n;
		if (!pl->voted)
			++waiting;
	}
	if (asked)
		*asked = n;
	return waiting;
}

static void Flight_CloseVote (const char *why)
{
	J_Begin ("vote_close");
	J_Str ("pair", man.pairs[fl.ci / 2].id);
	J_Str ("reason", why);
	J_Num ("seconds", Flight_Time () - fl.vote_t0, 1);
	J_Add (",\"voted\":[");
	qboolean first = true;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		if (fl.pl[i].tracked && fl.pl[i].elig && fl.pl[i].voted)
		{
			J_Add ("%s%d", first ? "" : ",", fl.pl[i].pid);
			first = false;
		}
	J_Add ("],\"missing\":[");
	first = true;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		if (fl.pl[i].tracked && fl.pl[i].elig && !fl.pl[i].voted)
		{
			J_Add ("%s%d", first ? "" : ",", fl.pl[i].pid);
			first = false;
		}
	J_Add ("]");
	J_End ();
	Flight_FreeTargets ();
	Con_Printf ("flight: vote for %s closed (%s)\n", man.pairs[fl.ci / 2].id, why);
	fl.vote_t0 = Flight_Time ();
	fl.next_print = 0;
	Flight_SetPhase (FP_TAG);
}

// Closes the vote when every player in the world has answered, or the time is up (coop only: a solo
// player has no limit).
static void Flight_CheckVote (void)
{
	if (sv_flight_phase != FP_VOTE)
		return;
	int asked;
	if (!Flight_Waiting (&asked))
		Flight_CloseVote (asked ? "all" : "nobody");
	else if (fl.multi && flight_vote_timeout.value > 0 && Flight_Time () - fl.vote_t0 >= flight_vote_timeout.value)
		Flight_CloseVote ("timeout");
}

static void Flight_Vote (int slot, const char *raw, const char *via)
{
	flight_pl_t			*pl = &fl.pl[slot];
	const flight_pair_t *pair = &man.pairs[fl.ci / 2];
	const int			 first_b = fl.first_b[fl.ci / 2];
	const char			*resolved = !strcmp (raw, "same") ? "same" : !strcmp (raw, "1") ? (first_b ? "b" : "a") : (first_b ? "a" : "b");
	pl->voted = true;
	J_Begin ("vote");
	J_Str ("pair", pair->id);
	Flight_PlayerFields (slot);
	J_Str ("raw", raw);
	J_Str ("variant", resolved);
	J_Num ("seconds", Flight_Time () - fl.vote_t0, 1);
	J_Str ("via", via);
	J_End ();
	Con_Printf ("flight: vote recorded for %s from player %d (%s)\n", pair->id, pl->pid, via);
	Flight_Center (slot, "Vote recorded.\n\nWaiting for the others...");
	Flight_CheckVote ();
}

static const char *const flight_tags[] = {"annoying", "unfair", "confusing", "great", "none"};


static void Flight_CheckTags (void)
{
	if (sv_flight_phase != FP_TAG)
		return;
	const double now = Flight_Time ();
	qboolean	 timeout = now - fl.vote_t0 >= 10.0, open = false;
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
	{
		flight_pl_t *pl = &fl.pl[i];
		if (!pl->tracked || !pl->elig || !pl->present || pl->tagged)
			continue;
		if (!timeout)
		{
			open = true;
			continue;
		}
		pl->tagged = true;
		J_Begin ("tag");
		J_Str ("pair", man.pairs[fl.ci / 2].id);
		Flight_PlayerFields (i);
		J_Str ("word", "none");
		J_End ();
	}
	if (!open)
		Flight_Queue (ACT_NEXTPAIR);
}

static void Flight_Tag (int slot, const char *word)
{
	flight_pl_t *pl = &fl.pl[slot];
	pl->tagged = true;
	J_Begin ("tag");
	J_Str ("pair", man.pairs[fl.ci / 2].id);
	Flight_PlayerFields (slot);
	J_Str ("word", word);
	J_End ();
	Flight_Center (slot, "Noted.\n\nWaiting for the others...");
	Flight_CheckTags ();
}


static void Flight_Prompt (void)
{
	int asked, waiting = Flight_Waiting (&asked);
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
	{
		const flight_pl_t *pl = &fl.pl[i];
		if (!pl->tracked || !pl->present)
			continue;
		if (!pl->elig)
			Flight_Center (i, "The others are answering.\n\nYou join at the next fight.");
		else if (sv_flight_phase == FP_VOTE && !pl->voted)
			Flight_Center (i, va ("%s\n\n1 = first fight   2 = second fight   3 = no difference%s", man.pairs[fl.ci / 2].question,
							  !flight_label_count ? "" : fl.multi ? "\n\nor shoot a ball: blue = first, red = second, purple = no difference" : "\n\nor shoot a labelled target"));
		else if (sv_flight_phase == FP_VOTE)
			Flight_Center (i, va ("Vote recorded.\n\nWaiting for the others (%d of %d answered)", asked - waiting, asked));
		else if (sv_flight_phase == FP_TAG && !pl->tagged)
			Flight_Center (i, "Anything to add about those two fights?\n\n1 annoying   2 unfair   3 confusing   4 great   5 nothing to add");
		else if (sv_flight_phase == FP_TAG)
			Flight_Center (i, "Noted.\n\nWaiting for the others...");
	}
}

/* ---------------------------------------------------------------------------------------------
 * Server hooks
 * ------------------------------------------------------------------------------------------ */


void SV_Flight_PreThink (edict_t *ent)
{
	if (!fl.running)
		return;
	const int slot = Flight_SlotOf (ent);
	if (slot < 0 || !fl.pl[slot].tracked)
		return;
	flight_pl_t *pl = &fl.pl[slot];
	const int	 impulse = (int)ent->v.impulse;
	if (ent->v.health <= 0 && (sv_flight_phase == FP_FIGHT || sv_flight_phase == FP_AFTER))
	{
		// the stock death think restarts the map (or, in coop, respawns the player where they died) on a
		// button; the flight moves on by itself. A dead coop player waits for the next fight.
		ent->v.button0 = ent->v.button1 = ent->v.button2 = 0;
		return;
	}
	const qboolean fire = ent->v.button0 != 0;
	if (sv_flight_phase == FP_COUNTDOWN || sv_flight_phase == FP_VOTE || sv_flight_phase == FP_TAG)
		ent->v.button0 = 0; // no shooting while it counts down or asks
	if (sv_flight_phase == FP_VOTE && flight_label_count && pl->elig && !pl->voted)
	{
		// shooting at a target votes; the fire button must have been up once since the vote opened (and the
		// vote open a moment), so a trigger still held from the fight casts nothing
		if (!fire)
			pl->fire_up = true;
		else if (pl->fire_up && Flight_Time () - fl.vote_t0 >= 0.8)
		{
			const int hit = Flight_TargetAimed (slot);
			if (hit >= 0)
			{
				Flight_Vote (slot, flight_target_raw[hit], "target");
				return;
			}
		}
	}
	if (!impulse)
		return;
	int pick = 0;
	if (sv_flight_phase == FP_VOTE && pl->elig && !pl->voted && impulse >= 1 && impulse <= 3)
		pick = impulse;
	else if (sv_flight_phase == FP_TAG && pl->elig && !pl->tagged && impulse >= 1 && impulse <= 5)
		pick = impulse;
	if (!pick)
		return;
	ent->v.impulse = 0; // the progs never see it
	svs.clients[slot].cmd.impulse = 0;
	svs.clients[slot].private_latched_impulse = 0;
	if (sv_flight_phase == FP_VOTE)
		Flight_Vote (slot, pick == 3 ? "same" : pick == 1 ? "1" : "2", "key");
	else
		Flight_Tag (slot, flight_tags[pick - 1]);
}


void SV_Flight_Frame (void)
{
	if (!fl.running || !sv.active)
		return;
	const double now = Flight_Time ();
	if (sv_flight_phase >= FP_COUNTDOWN && now < fl.last_t - 0.5)
	{
		Flight_Finish (false, "the map was reloaded by something else");
		return;
	}
	fl.last_t = now;
	Flight_Sync ();
	if (fl.multi)
	{
		// a coop flight with nobody connected has nothing to wait for
		int active = 0;
		for (int i = 0; i < svs.maxclients; ++i)
			active += svs.clients[i].active ? 1 : 0;
		if (active)
			fl.gone_since = 0;
		else if (!fl.gone_since)
			fl.gone_since = Sys_DoubleTime ();
		else if (Sys_DoubleTime () - fl.gone_since > 15.0)
		{
			Flight_Finish (false, "everyone left");
			return;
		}
	}
	switch (sv_flight_phase)
	{
	case FP_LOADING:
	{
		// the cell starts once every connected client is in the new level, or the stragglers have had
		// FLIGHT_JOIN_WAIT seconds (they join the flight when they arrive)
		int active = 0, ready = 0;
		for (int i = 0; i < svs.maxclients; ++i)
		{
			const client_t *c = &svs.clients[i];
			active += c->active ? 1 : 0;
			ready += c->active && c->spawned && c->knowntoqc ? 1 : 0;
		}
		const double waited = Sys_DoubleTime () - fl.load_wall0;
		if (sv.state == ss_active && !strcmp (sv.name, fl.shell) && ready && (isDedicated || (cls.state == ca_connected && cls.signon == SIGNONS)) &&
			now - fl.phase_t > 0.3 && (ready == active || waited > FLIGHT_JOIN_WAIT))
			Flight_Queue (ACT_SPAWNED);
		else if (waited > 90.0)
			Flight_Finish (false, "the map never finished loading");
		break;
	}
	case FP_COUNTDOWN:
		if (now >= fl.next_print)
		{
			Flight_CenterAll (va ("Fight %d of %d", fl.ci + 1, fl.total));
			fl.next_print = now + 1.0;
		}
		if (now - fl.phase_t >= 3.0)
			Flight_Queue (ACT_FIGHT);
		break;
	case FP_FIGHT:
	{
		const double t = now - fl.t0;
		Flight_Track (t);
		int in_fight = 0, alive = 0;
		for (int i = 0; i < FLIGHT_SLOTS; ++i)
			if (fl.pl[i].tracked && fl.pl[i].in_cell && fl.pl[i].present)
			{
				++in_fight;
				alive += fl.pl[i].dead ? 0 : 1;
			}
		if (in_fight == 0)
			Flight_EndCell ("empty", 0.5); // everyone who started it has left
		else if (alive == 0)
			Flight_EndCell ("death", 2.0); // the roster is dead (the only player, in a solo flight)
		else if (fl.total_mon == 0 ? t >= 1.0 : Flight_Alive () == 0)
			Flight_EndCell ("cleared", 1.0);
		else if (t >= man.pairs[fl.ci / 2].cap)
			Flight_EndCell ("cap", 0.5);
		break;
	}
	case FP_AFTER:
		if (now - fl.phase_t >= 1.0)
			Flight_Queue (ACT_NEXT);
		break;
	case FP_VOTE:
	case FP_TAG:
		if (sv_flight_phase == FP_VOTE)
			Flight_CheckVote ();
		else
			Flight_CheckTags ();
		if ((sv_flight_phase == FP_VOTE || sv_flight_phase == FP_TAG) && now >= fl.next_print)
		{
			Flight_Prompt ();
			fl.next_print = now + 1.0;
		}
		break;
	}
}

/* ---------------------------------------------------------------------------------------------
 * Commands
 * ------------------------------------------------------------------------------------------ */

static const char *Flight_LoadManifest (const char *name)
{
	if (!Flight_Sane (name) || !name[0])
		return "a flight name is letters, digits, _ and -";
	char	  path[MAX_QPATH];
	q_snprintf (path, sizeof (path), "flights/%s.flight", name);
	byte *file = COM_LoadFile (path, NULL);
	const char *error;
	if (file)
	{
		error = Flight_Parse ((const char *)file, name);
		Mem_Free (file);
		if (!error)
			Con_Printf ("flight: loaded %s\n", path);
		return error;
	}
	if (!strcmp (name, "first"))
		return Flight_Parse (flight_builtin_first, "first");
	if (!strcmp (name, "smoke"))
		return Flight_Parse (flight_builtin_smoke, "smoke");
	return va ("no flights/%s.flight, and no built-in of that name (first, smoke)", name);
}

static void Flight_Sanitize (char *dst, size_t size, const char *src)
{
	size_t n = 0;
	for (; *src && n + 1 < size; ++src)
		if (Flight_Sane (va ("%c", *src)) && *src)
			dst[n++] = *src;
	dst[n] = 0;
	if (!n)
		q_strlcpy (dst, "player", size);
}


static void Flight_f (void)
{
	if (Cmd_Argc () < 2 || Cmd_Argc () > 3)
	{
		Con_Printf ("flight <name> [return_map]: starts a tasting flight (built in: first, smoke; or flights/<name>.flight). flight_stop, flight_status\n"
					"  on a coop server (maxplayers above 1, coop 1) every player takes part, and everyone returns to return_map (default terrain_hub) at the end\n");
		return;
	}
	if (fl.running)
	{
		Con_Printf ("flight: one is already running (flight_stop ends it)\n");
		return;
	}
	if ((cls.state == ca_connected && !sv.active) || cls.demoplayback || !sv.active)
	{
		Con_Printf ("flight: needs a local server (a single-player game, a listen server or a dedicated one)\n");
		return;
	}
	const qboolean multi = svs.maxclients > 1;
	if (multi && (!coop.value || deathmatch.value))
	{
		Con_Printf ("flight: a flight on a server with several slots needs coop 1 and deathmatch 0\n");
		return;
	}
	char name[48];
	q_strlcpy (name, Cmd_Argv (1), sizeof (name));
	const char *error = Flight_LoadManifest (name);
	if (error)
	{
		Con_Printf ("flight: %s\n", error);
		Flight_FreeManifest ();
		return;
	}
	memset (&fl, 0, sizeof (fl));
	fl.multi = multi;
	if (multi)
	{
		const char *ret = Cmd_Argc () > 2 ? Cmd_Argv (2) : terrain_hub_name ();
		char		path[MAX_QPATH];
		q_snprintf (path, sizeof (path), "maps/%s.bsp", ret);
		if (ret[0] && Flight_Sane (ret) && COM_FileExists (path, NULL))
			q_strlcpy (fl.return_map, ret, sizeof (fl.return_map));
		else if (ret[0])
			Con_Printf ("flight: cannot return to \"%s\" afterwards (no such map)\n", ret);
	}
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		Flight_ResetCellPlayer (&fl.pl[i]);
	fl.seed = (unsigned)flight_seed.value;
	if (!fl.seed)
		fl.seed = ((unsigned)time (NULL) * 2654435761u) ^ (unsigned)(Sys_DoubleTime () * 1000.0);
	if (!fl.seed)
		fl.seed = 1;
	fl.total = man.num_pairs * 2;
	for (int i = 0; i < man.num_pairs; ++i)
	{
		unsigned h = fl.seed * 2654435761u + (unsigned)(i + 1) * 40503u;
		h ^= h >> 15;
		h *= 2246822519u;
		h ^= h >> 13;
		fl.first_b[i] = (h >> 7) & 1; // one order for everybody: they all play the same fights
	}
	char player[40];
	Flight_Sanitize (player, sizeof (player), multi ? "coop" : cl_name.string);
	q_strlcpy (fl.player, multi ? "coop" : cl_name.string, sizeof (fl.player));
	const time_t	now = time (NULL);
	char			stamp[32];
	struct tm		*tmv = localtime (&now);
	if (!tmv || !strftime (stamp, sizeof (stamp), "%Y%m%d-%H%M%S", tmv))
		q_strlcpy (stamp, "00000000-000000", sizeof (stamp));
	q_snprintf (fl.base, sizeof (fl.base), "%s-%s-%s", man.name, player, stamp);
	char dir[MAX_OSPATH];
	q_snprintf (dir, sizeof (dir), "%s/flight", com_gamedir);
	Sys_mkdir (dir);
	q_snprintf (fl.path, sizeof (fl.path), "%s/%s.jsonl", dir, fl.base);
	fl.file = Sys_fopen (fl.path, "wb");
	if (!fl.file)
	{
		Con_Printf ("flight: cannot write %s\n", fl.path);
		Flight_FreeManifest ();
		return;
	}
	fl.wall0 = Sys_DoubleTime ();
	fl.running = true;
	Flight_SaveCvars ();
	J_Begin ("header");
	J_Str ("flight", man.name);
	J_Int ("schema", FLIGHT_SCHEMA);
	J_Str ("mode", multi ? "coop" : "solo");
	J_Str ("engine", "vkQuake " VKQUAKE_VER_STRING " (Under the Workshop)");
	J_Str ("player", fl.player);
	if (tmv && strftime (stamp, sizeof (stamp), "%Y-%m-%dT%H:%M:%S", tmv))
		J_Str ("date", stamp);
	J_Int ("seed", (int)(fl.seed & 0x7fffffff));
	J_Int ("skill", (int)skill.value);
	{
		const char *games = COM_GetGameNames (false);
		J_Str ("gamedir", games && games[0] ? games : "id1");
	}
	J_Bool ("demos", !multi && flight_demos.value != 0);
	J_Add (",\"pairs\":[");
	for (int i = 0; i < man.num_pairs; ++i)
	{
		J_Add (i ? "," : "");
		J_Add ("{\"id\":");
		J_Escaped (man.pairs[i].id);
		J_Add (",\"question\":");
		J_Escaped (man.pairs[i].question);
		J_Add (",\"first\":\"%s\"}", fl.first_b[i] ? "b" : "a");
	}
	J_Add ("]");
	J_End ();
	Con_Printf ("flight: %s, %d fights in %d pairs, seed %u%s. Results: %s\n", man.name, fl.total, man.num_pairs, fl.seed, multi ? ", coop" : "", fl.path);
	Flight_Sync (); // the players who are here now
	Flight_StartCell (0);
}

static void Flight_Stop_f (void)
{
	if (!fl.running)
	{
		Con_Printf ("flight: none is running\n");
		return;
	}
	Flight_Finish (false, "stopped with flight_stop");
}


static void Flight_Status_f (void)
{
	if (!fl.running)
	{
		Con_Printf ("flight: none is running\n");
		return;
	}
	Con_Printf (
		"flight: %s, fight %d of %d (%s), phase %s, seed %u%s\n  results: %s\n", man.name, fl.ci + 1, fl.total, man.pairs[fl.ci / 2].id,
		Flight_PhaseName (), fl.seed, fl.multi ? ", coop" : "", fl.path);
	for (int i = 0; i < FLIGHT_SLOTS; ++i)
		if (fl.pl[i].tracked)
			Con_Printf ("  player %d %s: %s%s%s%s\n", fl.pl[i].pid, fl.pl[i].name, fl.pl[i].present ? "here" : "away", fl.pl[i].in_cell ? ", in this fight" : "",
				fl.pl[i].dead ? ", dead" : "", fl.pl[i].elig ? (fl.pl[i].voted ? ", voted" : ", asked") : "");
}

static void Flight_Skip_f (void)
{
	if (!fl.running || (sv_flight_phase != FP_FIGHT && sv_flight_phase != FP_COUNTDOWN))
	{
		Con_Printf ("flight_skip: no fight is running\n");
		return;
	}
	Flight_EndCell ("skip", 0.3);
}


// The player who typed a flight command: the client that sent it, or (for a command typed on a client)
// nobody, because it has been forwarded to the server.
static int Flight_Caller (void)
{
	if (cmd_source == src_client)
		return (int)(host_client - svs.clients);
	Cmd_ForwardToServer ();
	return -1;
}

static void Flight_Say (const char *text)
{
	SV_ClientPrintf ("%s\n", text); // to the client whose command this is
}

static void Flight_Mark_f (void)
{
	if (Cmd_Argc () != 2 || (strcmp (Cmd_Argv (1), "good") && strcmp (Cmd_Argv (1), "bad")))
	{
		if (cmd_source == src_client)
			Flight_Say ("flight_mark good|bad");
		else
			Con_Printf ("flight_mark good|bad\n");
		return;
	}
	const int slot = Flight_Caller ();
	if (slot < 0)
		return;
	flight_pl_t *pl = &fl.pl[slot];
	if (!fl.running || !fl.cell_started || !pl->tracked || !pl->in_cell || (sv_flight_phase != FP_FIGHT && sv_flight_phase != FP_AFTER))
	{
		Flight_Say ("flight_mark: no fight is running for you");
		return;
	}
	const char *kind = Cmd_Argv (1);
	edict_t	   *ent = svs.clients[slot].edict;
	const double t = Flight_Time () - fl.t0;
	J_Begin ("mark");
	Flight_CellContext ();
	Flight_PlayerFields (slot);
	J_Str ("kind", kind);
	J_Num ("t", t, 2);
	J_Add (",\"pos\":[%.0f,%.0f,%.0f]", ent->v.origin[0], ent->v.origin[1], ent->v.origin[2]);
	J_Add (",\"angles\":[%.1f,%.1f,%.1f]", ent->v.v_angle[0], ent->v.v_angle[1], ent->v.v_angle[2]);
	J_Str ("last_attacker", pl->last_attacker[0] ? pl->last_attacker : NULL);
	if (pl->last_attacker[0])
		J_Num ("last_hit_ago", t - pl->last_hit_t, 2);
	else
		J_Add (",\"last_hit_ago\":null");
	J_Num ("health", ent->v.health, 0);
	J_End ();
	Flight_Center (slot, va ("Marked: %s", kind));
	Con_Printf ("flight: player %d marked %s at %.1f s\n", pl->pid, kind, t);
}


static void Flight_Vote_f (void)
{
	const char *a = Cmd_Argv (1);
	if (strcmp (a, "1") && strcmp (a, "2") && strcmp (a, "same"))
	{
		if (cmd_source == src_client)
			Flight_Say ("flight_vote 1|2|same");
		else
			Con_Printf ("flight_vote 1|2|same\n");
		return;
	}
	const int slot = Flight_Caller ();
	if (slot < 0)
		return;
	if (!fl.running || sv_flight_phase != FP_VOTE || !fl.pl[slot].elig || fl.pl[slot].voted)
	{
		Flight_Say (fl.running && sv_flight_phase == FP_VOTE && fl.pl[slot].voted ? "flight_vote: you have voted already" : "flight_vote: no vote is open for you");
		return;
	}
	Flight_Vote (slot, a, "cmd");
}


static void Flight_Tag_f (void)
{
	const int slot = Flight_Caller ();
	if (slot < 0)
		return;
	if (!fl.running || sv_flight_phase != FP_TAG || !fl.pl[slot].elig || fl.pl[slot].tagged)
	{
		Flight_Say ("flight_tag: no tag is being asked of you");
		return;
	}
	char word[40];
	Flight_Sanitize (word, sizeof (word), Cmd_Argc () > 1 ? Cmd_Argv (1) : "none");
	if (Cmd_Argc () < 2)
		q_strlcpy (word, "none", sizeof (word));
	Flight_Tag (slot, word);
}

/*
flight_spawn <classname|saucer|yeti|robot0..2> [count] [mindist] [maxdist]
Puts monsters on free floor (the saucer in the air above it) around the player, at a distance in
[min, max], from the flight's own random sequence so both cells of a pair get the same places.
*/
static void Flight_Spawn_f (void)
{
	if (!sv.active || !Flight_Anchor () || Cmd_Argc () < 2)
	{
		Con_Printf ("flight_spawn <monster_x|saucer|yeti|robot0-2> [count] [min] [max]: needs a local server\n");
		return;
	}
	const char *what = Cmd_Argv (1);
	const int	count = CLAMP (1, Cmd_Argc () > 2 ? atoi (Cmd_Argv (2)) : 1, 16);
	float		mindist = Cmd_Argc () > 3 ? (float)atof (Cmd_Argv (3)) : 300.0f;
	float		maxdist = Cmd_Argc () > 4 ? (float)atof (Cmd_Argv (4)) : 700.0f;
	if (maxdist < mindist)
		maxdist = mindist;
	const qboolean plain = !strncmp (what, "monster_", 8);
	int			   kind = -1; // SV_Enemies_Adopt kind
	const char	  *host = what;
	if (!strcmp (what, "saucer"))
		kind = 0, host = "monster_wizard";
	else if (!strcmp (what, "yeti"))
		kind = 1, host = "monster_shambler";
	else if (!strncmp (what, "robot", 5) && what[5] >= '0' && what[5] <= '2' && !what[6])
		kind = 2 + (what[5] - '0'), host = "monster_enforcer";
	else if (!plain)
	{
		Con_Printf ("flight_spawn: '%s' is not a monster_* name, saucer, yeti or robot0-2\n", what);
		return;
	}
	const qboolean flying = kind == 0;
	qcvm_t		  *old = Flight_Enter ();
	dfunction_t	  *func = ED_FindFunction (host);
	edict_t		  *player = Flight_Anchor ();
	int			   placed = 0;
	vec3_t		   spots[16];
	if (!func)
		Con_Printf ("flight_spawn: this game has no %s\n", host);
	const vec3_t mins = {-32, -32, flying ? -16.0f : -24.0f}, maxs = {32, 32, flying ? 16.0f : 64.0f};
	for (int attempt = 0; func && placed < count && attempt < 600; ++attempt)
	{
		const float angle = Flight_Frand () * 2.0f * (float)M_PI;
		const float dist = mindist + (maxdist - mindist) * Flight_Frand ();
		vec3_t		top, bottom, spot;
		top[0] = bottom[0] = player->v.origin[0] + cosf (angle) * dist;
		top[1] = bottom[1] = player->v.origin[1] + sinf (angle) * dist;
		top[2] = player->v.origin[2] + 96.0f;
		bottom[2] = player->v.origin[2] - 512.0f;
		trace_t tr = SV_Move (top, (float *)mins, (float *)maxs, bottom, MOVE_NOMONSTERS, player);
		if (tr.startsolid || tr.allsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < 0.7f)
			continue;
		VectorCopy (tr.endpos, spot);
		spot[2] += flying ? 72.0f : 2.0f;
		if (flying)
		{
			tr = SV_Move (spot, (float *)mins, (float *)maxs, spot, MOVE_NOMONSTERS, player);
			if (tr.startsolid || tr.allsolid)
				continue;
		}
		qboolean crowded = false;
		for (int i = 0; i < placed; ++i)
		{
			vec3_t d;
			VectorSubtract (spot, spots[i], d);
			if (VectorLength (d) < 96.0f)
				crowded = true;
		}
		if (crowded)
			continue;
		edict_t *ed = ED_Alloc ();
		ed->v.classname = PR_SetEngineString (func->s_name ? PR_GetString (func->s_name) : host);
		VectorCopy (spot, ed->v.origin);
		ed->v.angles[1] = anglemod (angle * (180.0f / (float)M_PI) + 180.0f); // facing the player
		pr_global_struct->self = EDICT_TO_PROG (ed);
		pr_global_struct->time = qcvm->time;
		PR_ExecuteProgram (func - qcvm->functions);
		if (!ed->free && kind >= 0 && !SV_Enemies_Adopt (ed, kind))
			Con_Printf ("flight_spawn: no %s look here, it stays a %s\n", what, host);
		if (ed->free)
			continue;
		VectorCopy (spot, spots[placed]);
		++placed;
	}
	Flight_Leave (old);
	if (placed < count)
		Con_Printf ("flight_spawn: placed %d of %d %s\n", placed, count, what);
}

// T_Damage (targ, inflictor, attacker, damage) from the running progs
static void Flight_TDamage (edict_t *targ, edict_t *inflictor, edict_t *attacker, float damage)
{
	dfunction_t *f = ED_FindFunction ("T_Damage");
	if (!f || !targ->v.takedamage)
		return;
	const int self = pr_global_struct->self, other = pr_global_struct->other;
	G_INT (OFS_PARM0) = EDICT_TO_PROG (targ);
	G_INT (OFS_PARM1) = EDICT_TO_PROG (inflictor);
	G_INT (OFS_PARM2) = EDICT_TO_PROG (attacker);
	G_FLOAT (OFS_PARM3) = damage;
	pr_global_struct->time = qcvm->time;
	pr_global_struct->self = EDICT_TO_PROG (targ); // T_Damage writes to self when targ is invulnerable; world is fatal
	PR_ExecuteProgram (f - qcvm->functions);
	pr_global_struct->self = self;
	pr_global_struct->other = other;
}

static edict_t *Flight_Nearest (void)
{
	edict_t *player = Flight_Anchor (), *best = NULL;
	float	 best_d = 1e30f;
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free || !((int)ed->v.flags & FL_MONSTER) || ed->v.health <= 0)
			continue;
		vec3_t d;
		VectorSubtract (ed->v.origin, player->v.origin, d);
		if (VectorLength (d) < best_d)
		{
			best_d = VectorLength (d);
			best = ed;
		}
	}
	return best;
}

/*
flight_debug_kill [all]      kills the nearest live monster (or all of them) through the progs' T_Damage
flight_debug_hurtme <n> [slot]  damages that player (default the first) by n, as if the nearest monster had done it
For the smoke test.
*/
static void Flight_DebugKill_f (void)
{
	if (!sv.active)
		return;
	qcvm_t *old = Flight_Enter ();
	const qboolean all = Cmd_Argc () > 1 && !strcmp (Cmd_Argv (1), "all");
	int			   done = 0;
	for (edict_t *ed = Flight_Anchor () ? Flight_Nearest () : NULL; ed; ed = all ? Flight_Nearest () : NULL)
	{
		Flight_TDamage (ed, Flight_Anchor (), Flight_Anchor (), 10000.0f);
		if (++done > 64)
			break;
	}
	Flight_Leave (old);
	Con_Printf ("flight_debug_kill: %d hit\n", done);
}

static void Flight_DebugHurt_f (void)
{
	if (!sv.active || Cmd_Argc () < 2)
		return;
	edict_t *victim = Cmd_Argc () > 2 ? (Flight_Live (atoi (Cmd_Argv (2))) ? svs.clients[atoi (Cmd_Argv (2))].edict : NULL) : Flight_Anchor ();
	if (!victim)
		return;
	qcvm_t *old = Flight_Enter ();
	edict_t *m = Flight_Nearest ();
	if (!m)
		m = qcvm->edicts;
	Flight_TDamage (victim, m, m, (float)atof (Cmd_Argv (1)));
	Flight_Leave (old);
}

/*
flight_debug_lookat <n>
Turns the player's view toward vote target n (1-3), for the vote-by-shooting test.
*/
static void Flight_DebugLookAt_f (void)
{
	const int n = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) - 1 : -1;
	if (!sv.active || !Flight_Anchor () || n < 0 || n >= flight_label_count)
	{
		Con_Printf ("flight_debug_lookat: no such target\n");
		return;
	}
	vec3_t eye, d;
	VectorAdd (Flight_Anchor ()->v.origin, Flight_Anchor ()->v.view_ofs, eye);
	VectorSubtract (flight_label_origin[n], eye, d);
	cl.viewangles[PITCH] = -atan2f (d[2], sqrtf (d[0] * d[0] + d[1] * d[1])) * (180.0f / (float)M_PI);
	cl.viewangles[YAW] = atan2f (d[1], d[0]) * (180.0f / (float)M_PI);
	Con_Printf ("flight_debug_lookat: target %d at %.0f %.0f %.0f, view now %.1f %.1f\n", n + 1, flight_label_origin[n][0], flight_label_origin[n][1], flight_label_origin[n][2],
		cl.viewangles[PITCH], cl.viewangles[YAW]);
}

/*
flight_probe
Prints how open the space around the player is: the free distance along 24 horizontal directions
(out to 1600 units) and straight up, to pick caves for a manifest.
*/
static void Flight_Probe_f (void)
{
	if (!sv.active || !Flight_Anchor ())
		return;
	qcvm_t *old = Flight_Enter ();
	edict_t *player = Flight_Anchor ();
	vec3_t	 eye, end;
	VectorAdd (player->v.origin, player->v.view_ofs, eye);
	float sum = 0, least = 1e9f, most = 0;
	for (int i = 0; i < 24; ++i)
	{
		const float a = (float)i * (float)M_PI / 12.0f;
		end[0] = eye[0] + cosf (a) * 1600.0f;
		end[1] = eye[1] + sinf (a) * 1600.0f;
		end[2] = eye[2];
		const trace_t tr = SV_Move (eye, vec3_origin, vec3_origin, end, MOVE_NOMONSTERS, player);
		const float	  d = tr.fraction * 1600.0f;
		sum += d;
		least = q_min (least, d);
		most = q_max (most, d);
	}
	VectorCopy (eye, end);
	end[2] += 1600.0f;
	const trace_t up = SV_Move (eye, vec3_origin, vec3_origin, end, MOVE_NOMONSTERS, player);
	Con_Printf ("flight_probe: free distance mean %.0f, min %.0f, max %.0f; ceiling %.0f above the eye\n", sum / 24.0f, least, most, up.fraction * 1600.0f);
	Flight_Leave (old);
}

void SV_Flight_Init (void)
{
	Cvar_RegisterVariable (&flight_seed);
	Cvar_RegisterVariable (&flight_demos);
	Cvar_RegisterVariable (&flight_vote_style);
	Cvar_RegisterVariable (&flight_vote_timeout);
	Cmd_AddCommand ("flight", Flight_f);
	Cmd_AddCommand ("flight_stop", Flight_Stop_f);
	Cmd_AddCommand ("flight_status", Flight_Status_f);
	Cmd_AddCommand ("flight_skip", Flight_Skip_f);
	// the three players' commands run on the server for whoever sent them (a client's console forwards them)
	Cmd_AddCommand_ClientCommand ("flight_mark", Flight_Mark_f);
	Cmd_AddCommand_ClientCommand ("flight_vote", Flight_Vote_f);
	Cmd_AddCommand_ClientCommand ("flight_tag", Flight_Tag_f);
	Cmd_AddCommand ("flight_step", Flight_Step_f);
	Cmd_AddCommand ("flight_spawn", Flight_Spawn_f);
	Cmd_AddCommand ("flight_probe", Flight_Probe_f);
	Cmd_AddCommand ("flight_debug_kill", Flight_DebugKill_f);
	Cmd_AddCommand ("flight_debug_hurtme", Flight_DebugHurt_f);
	Cmd_AddCommand ("flight_debug_lookat", Flight_DebugLookAt_f);
	memset (flight_lookup, 0xff, sizeof (flight_lookup));
}
