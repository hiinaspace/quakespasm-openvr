/*
 * The coop hub (see docs/coop.md). Stock QuakeC only: the hub map's portals are trigger_changelevel
 * entities whose "map" key is a reserved name below. Host_Changelevel_f asks SV_Hub_Portal before it
 * looks for a BSP, so touching a portal runs the entry's action. SV_Hub_Frame prints each portal's
 * label to players who walk up to it and, for a cave entered from the hub, takes everyone back to
 * the hub after the Karst Survey is complete. GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"
#include "sv_hub.h"
#include "sv_mission.h"
#include "objective.h"
#include "telemetry.h"
#include <time.h>

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif

static cvar_t terrain_hub = {"terrain_hub", "", CVAR_NONE};				// map to return to after a Karst Survey; empty: no hub
static cvar_t terrain_hub_dwell = {"terrain_hub_dwell", "15", CVAR_NONE}; // seconds the result stays up before the return
static cvar_t terrain_hub_timeout = {"terrain_hub_timeout", "20", CVAR_NONE}; // seconds after the mission ends before the return no longer waits for every client to get the result
static cvar_t terrain_expedition = {"terrain_expedition", "0", CVAR_NONE};
static cvar_t terrain_hub_cave = {"terrain_hub_cave", "drgbox", CVAR_NONE}; // the map a Karst portal loads
static cvar_t terrain_hub_flight = {"terrain_hub_flight", "first", CVAR_NONE}; // the flight the flight portal starts (a built-in or flights/<name>.flight)

static cvar_t terrain_hub_boss_after = {"terrain_hub_boss_after", "2", CVAR_NONE}; // missions completed in this server session before the Titan portal opens
// what every player starts a hub-launched level with (see SV_Hub_StartLoadout); empty: carry the weapons over as before
static cvar_t terrain_hub_loadout = {"terrain_hub_loadout", "axe shotgun shells 25", CVAR_NONE};
// The cave layout follows the party: the participating (connected, spawned) players counted when a portal launches a
// mission, frozen for that mission whatever joins or drops later. 1: Classic (the solo cave). 2-4: Crew, where the
// holdout's drill gallery is the Bell Foundry and the survey's junction gallery the Split Viaduct. A local test
// switch: 0 counts the players, 1-4 forces the count the layout uses (only the layout; combat and slots unchanged).
// Ships at 1 (Classic) until the engine sync checks have run; 0 turns autoscale on.
static cvar_t terrain_layout_players = {"terrain_layout_players", "0", CVAR_NONE};
// Server-side seed shortlists per variant ("8 42 ..."): a launch picks one of them; empty: any of the 80 seeds.
static cvar_t terrain_hub_seeds_survey = {"terrain_hub_seeds_survey", "", CVAR_NONE};
static cvar_t terrain_hub_seeds_vaults = {"terrain_hub_seeds_vaults", "", CVAR_NONE};
static cvar_t terrain_hub_seeds_holdout = {"terrain_hub_seeds_holdout", "", CVAR_NONE};
static cvar_t terrain_hub_seeds_worm = {"terrain_hub_seeds_worm", "", CVAR_NONE};

#define HUB_MECH_MODEL "progs/hub/santa_mech.mdl"
#define HUB_MAX_PORTALS 8
#define HUB_LABEL_REPEAT 3.0   // seconds between repeats of a label while a player stays near
#define HUB_LABEL_RANGE	 96.0f // horizontal reach beyond a portal volume
#define HUB_LABEL_RANGE_Z 64.0f
#define HUB_COOLDOWN	 3.0 // seconds a portal that stays on the level ignores further touches

typedef struct hub_entry_s hub_entry_t;
typedef int (*hub_action_t) (const hub_entry_t *entry, char *map, size_t size);

struct hub_entry_s
{
	const char	*name;		 // the reserved "map" value
	const char	*label;		 // centerprint near the portal
	const char	*difficulty; // a line under the label, or NULL
	hub_action_t action;	 // SV_HUB_LEVEL or SV_HUB_HANDLED
	// cave missions (Hub_Mission): the variant (sv_mission.c), the shell map (NULL: terrain_hub_cave) and the
	// terrain_karst recipe (0: the plain sphere-carved cave)
	int			mission;
	const char *cave;
	int			recipe;
	// sleigh drills (Hub_Drill): the skill and terrain_director_difficulty the bay sets; mission is picked at random
	int			skill;
	const char *director;
};

static int Hub_Mission (const hub_entry_t *entry, char *map, size_t size);
static int Hub_FlightFirst (const hub_entry_t *entry, char *map, size_t size);
static int Hub_Titan (const hub_entry_t *entry, char *map, size_t size);
static int Hub_Drill (const hub_entry_t *entry, char *map, size_t size);

// The one table of reserved names. A cave mission variant is one row: name, label, difficulty, Hub_Mission,
// its sv_mission.c type, its shell map and its recipe. Any finished cave mission counts toward the Titan.
static const hub_entry_t hub_table[] = {
	{"karst_new", "KARST SURVEY\nStep in for a new cave\nfresh seed every time", "Glacier: two targets, then extraction", Hub_Mission, MISSION_SURVEY,
	 NULL, TERRAIN_KARST_GLACIER_VERSION},
	{"vaults_new", "VAULT RUN\nTake the guardian's key,\nbreak the ward, get out", "Vaults: a key loop with a return ambush", Hub_Mission, MISSION_VAULTS,
	 "drgbox", TERRAIN_KARST_VAULT_VERSION},
	{"holdout_new", "DRILL HOLDOUT\nStart the drill and hold\nuntil it is through", "Big glacier: waves for 90 seconds", Hub_Mission,
	 MISSION_HOLDOUT, "drgbig", TERRAIN_KARST_GLACIER_VERSION},
	{"clear_new", "DEEP HOLD\nClear the caverns, hold 3 beacons,\ndefend extraction", "Macro glacier: 3 holds + extraction defense", Hub_Mission,
	 MISSION_CLEAR, "drgtall", TERRAIN_KARST_GLACIER_VERSION},
	// worm_new is cut from the hub for now (the Worm mission itself is untouched in sv_mission.c)
	{"drill_easy", "EASY SLEIGH DRILL\nDeep Hold Cave Mission (Skill 0 - Normal)\nStep in to launch", NULL, Hub_Drill, 0, NULL, 0, 0, "normal"},
	{"drill_medium", "MEDIUM SLEIGH DRILL\nDeep Hold Cave Mission (Skill 1 - Normal)\nStep in to launch", NULL, Hub_Drill, 0, NULL, 0, 1, "normal"},
	{"drill_hard", "HARD SLEIGH DRILL\nDeep Hold Cave Mission (Skill 2 - Hard)\nStep in to launch", NULL, Hub_Drill, 0, NULL, 0, 2, "hard"},
	{"flight_first", "TASTING FLIGHT\nStep in to start it", NULL, Hub_FlightFirst},
	{"titan", "GLACIER TITAN", NULL, Hub_Titan}, // the label is made by Hub_Label
};

static struct
{
	int	  edict;
	int	  entry;
} hub_portals[HUB_MAX_PORTALS];
static int	  hub_num_portals;
static double hub_last_label[MAX_SCOREBOARD][HUB_MAX_PORTALS];
static unsigned hub_last_seed, hub_run_count;
static qboolean hub_want_macro; // the next Hub_Mission launches a macro cave (drgtall, terrain_macro 1)
static qboolean hub_run_pending; // a Karst portal started the level that is loading
static qboolean hub_run;		 // this level is a cave (or the Titan) entered from the hub
static int		hub_missions;	 // Karst missions finished from the hub in this server session
static qboolean hub_mission_counted; // this level's mission is in hub_missions
static qboolean hub_returning;
static double	hub_ended_at;	 // when the Karst Survey was first seen complete
static double	hub_complete_at; // when the return countdown started
static double	hub_unlock_at;
static int		hub_countdown_shown; // the last "Returning to the hub in N" sent

// Diagonal Akira Workshop Lift (driven in C via MOVETYPE_PUSH along akira_lift_top -> akira_lift_bot)
#define HUB_LIFT_MAX_BTNS 4
#define HUB_LIFT_SPEED	  220.0f
#define HUB_LIFT_DELAY	  1.2
enum
{
	HUB_LIFT_TOP,
	HUB_LIFT_WAIT_DOWN,
	HUB_LIFT_MOVING_DOWN,
	HUB_LIFT_BOTTOM,
	HUB_LIFT_MOVING_UP
};
static int		hub_lift_edict;
static int		hub_lift_state;
static vec3_t	hub_lift_delta;
static double	hub_lift_depart_at;
static double	hub_lift_cooldown_until;
static qboolean hub_lift_has_onboard;
static vec3_t	hub_lift_onboard_local;
static qboolean hub_lift_onboard_pressed;
static int		hub_lift_num_btns;
static struct
{
	int		 edict;
	vec3_t	 rest_origin;
	qboolean pressed;
} hub_lift_btns[HUB_LIFT_MAX_BTNS];

// Dark/unlabeled -> awakened/lit Agartha Titan portal reveal (lightstyle 32 + titan_gate_glow brushes)
#define HUB_TITAN_MAX_GLOW 8
#define HUB_TITAN_LIGHTSTYLE 32
static int hub_titan_glow_edicts[HUB_TITAN_MAX_GLOW];
static int hub_titan_glow_models[HUB_TITAN_MAX_GLOW];
static int hub_titan_num_glow;
static int hub_titan_revealed = -1;

// Solo, the mission count also rides in serverflags, above the four sigil bits and what mods use, because saved
// games keep those: a save made in the hub brings the Titan's gate back as it was.
#define HUB_FLAGS_SHIFT 8
static void Hub_SetMissions (int count)
{
	hub_missions = count;
	if (svs.maxclients != 1)
		return;
	const qboolean switched = (qcvm != &sv.qcvm);
	if (switched)
		PR_SwitchQCVM (&sv.qcvm);
	svs.serverflags = ((int)pr_global_struct->serverflags & ((1 << HUB_FLAGS_SHIFT) - 1)) | CLAMP (0, count, 255) << HUB_FLAGS_SHIFT;
	pr_global_struct->serverflags = svs.serverflags;
	if (switched)
		PR_SwitchQCVM (NULL);
}

static void Hub_Event (const char *what, const char *detail)
{
	tel_json_t *j = Tel_SvEventBegin ("hub");
	if (!j)
		return;
	TJ_Str (j, "what", what);
	if (detail)
		TJ_Str (j, "detail", detail);
	TJ_Int (j, "missions", hub_missions);
	TJ_Int (j, "hub_run", hub_run);
	Tel_SvEventEnd (j);
}

static void Hub_Centerprint (client_t *client, const char *text)
{
	if (client->message.overflowed || client->message.cursize + (int)strlen (text) + 4 > client->message.maxsize / 2)
		return;
	MSG_WriteByte (&client->message, svc_centerprint);
	MSG_WriteString (&client->message, text);
}

static void Hub_CenterprintAll (const char *text)
{
	for (int i = 0; i < svs.maxclients; ++i)
		if (svs.clients[i].active && svs.clients[i].spawned)
			Hub_Centerprint (&svs.clients[i], text);
}

// A seed that differs from the last one handed out (and from the cvar's current value the first time).
static unsigned Hub_NewSeed (void)
{
	if (!hub_last_seed)
		hub_last_seed = (unsigned)Cvar_VariableValue ("terrain_seed");
	unsigned x = (unsigned)time (NULL) * 2654435761u ^ (unsigned)(Sys_DoubleTime () * 1000000.0) ^ (++hub_run_count * 0x9e3779b9u);
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	unsigned seed = 1 + x % 80; // the Karst menu's range
	if (seed == hub_last_seed)
		seed = seed % 80 + 1;
	return hub_last_seed = seed;
}

// A seed from the variant's shortlist (another one than last time when it has more than one), or 0 when it is empty.
static unsigned Hub_ShortlistSeed (int mission)
{
	const cvar_t *list = mission == MISSION_SURVEY ? &terrain_hub_seeds_survey : mission == MISSION_VAULTS ? &terrain_hub_seeds_vaults :
						 mission == MISSION_HOLDOUT ? &terrain_hub_seeds_holdout : mission == MISSION_WORM ? &terrain_hub_seeds_worm : NULL;
	if (!list || !*list->string)
		return 0;
	unsigned	seeds[32];
	int			n = 0;
	const char *p = list->string;
	while (*p && n < 32)
	{
		char		 *end;
		unsigned long v = strtoul (p, &end, 10);
		if (end == p)
		{
			++p;
			continue;
		}
		if (v >= 1 && v <= 0x7fffffff)
			seeds[n++] = (unsigned)v;
		p = end;
	}
	if (!n)
		return 0;
	const unsigned previous = hub_last_seed ? hub_last_seed : (unsigned)Cvar_VariableValue ("terrain_seed");
	const unsigned pick = Hub_NewSeed (); // advances the same generator; any 1..80
	unsigned	   seed = seeds[pick % n];
	if (n > 1 && seed == previous)
		seed = seeds[(pick + 1) % n];
	return hub_last_seed = seed;
}

// The players taking part in the launch: connected and spawned into the level, never the server's slot count.
static int Hub_PartySize (void)
{
	int n = 0;
	for (int i = 0; i < svs.maxclients; ++i)
		if (svs.clients[i].active && svs.clients[i].spawned)
			++n;
	return n;
}

// A cave mission: the settings M_KarstLaunch applies for the row's cave type (every feature on), a new seed,
// and the current maxplayers and coop. Skill and the crawler count stay as the server has them.
static int Hub_Mission (const hub_entry_t *entry, char *map, size_t size)
{
	// Resolve at launch. The larger shell and recipe are already shared with Holdout.
	const qboolean want_macro = hub_want_macro;
	hub_want_macro = false;
	const qboolean expedition = entry->mission == MISSION_VAULTS && terrain_expedition.value;
	const int recipe = expedition ? TERRAIN_KARST_GLACIER_VERSION : entry->recipe;
	const qboolean macro = want_macro || (expedition && Cvar_VariableValue ("terrain_macro") > 0);
	const char *cave = macro ? "drgtall" : expedition ? "drgbig" : entry->cave ? entry->cave : terrain_hub_cave.string;
	char		path[MAX_QPATH];
	q_snprintf (path, sizeof (path), "maps/%s.bsp", cave);
	if (!*cave || !COM_FileExists (path, NULL))
	{
		Con_Printf ("hub: the Karst portal needs %s in the game data\n", path);
		Hub_CenterprintAll ("The cave map is missing from the server.");
		return SV_HUB_HANDLED;
	}
	if (deathmatch.value)
		Con_Printf ("hub: deathmatch is on, so the cave map will not get a cave (use coop 1, deathmatch 0)\n");
	const unsigned listed = Hub_ShortlistSeed (entry->mission);
	const unsigned seed = listed ? listed : Hub_NewSeed ();
	if (Cvar_FindVar ("terrain_macro"))
		Cvar_SetValue ("terrain_macro", macro ? 1.f : 0.f);
	Cvar_SetValue ("terrain_karst", (float)recipe);
	Cvar_SetValue ("terrain_karst_features", KARST_FULL_ALL);
	Cvar_SetValue ("terrain_seed", (float)seed);
	// Freeze at launch. The expedition always requests the viaduct, including solo practice.
	{
		const int actual = Hub_PartySize ();
		const int forced = (int)CLAMP (0.0f, terrain_layout_players.value, 4.0f);
		const int effective = forced ? forced : q_max (1, actual);
		const qboolean crew_cave = entry->recipe == TERRAIN_KARST_GLACIER_VERSION && (entry->mission == MISSION_HOLDOUT || entry->mission == MISSION_SURVEY);
		const int room = macro ? 0 : expedition ? 2 : effective >= 2 && crew_cave ? (entry->mission == MISSION_HOLDOUT ? 1 : 2) : 0;
		Cvar_SetValue ("terrain_karst_room", (float)room);
		Con_Printf ("hub: layout %s, players actual %d effective %d (terrain_layout_players %d)%s%s\n", room ? "crew" : "classic", actual, effective, forced,
			room == 1 ? ", Bell Foundry" : room == 2 ? ", Split Viaduct" : "", listed ? ", seed from the shortlist" : "");
	}
	SV_Mission_Prepare (entry->mission);
	if (entry->mission == MISSION_SURVEY)
		Con_Printf ("hub: new Karst cave on %s, seed %u, %d players, coop %d\n", cave, seed, svs.maxclients, (int)coop.value);
	else
		Con_Printf ("hub: new %s mission on %s, seed %u, recipe %d, %d players, coop %d\n", entry->name, cave, seed, recipe, svs.maxclients,
			(int)coop.value);
	hub_run_pending = true;
	q_strlcpy (map, cave, size);
	return SV_HUB_LEVEL;
}

static cvar_t terrain_hub_legacy_modes = {"terrain_hub_legacy_modes", "0", CVAR_NONE}; // 1 restores random Survey/Vaults/Holdout rotation on sleigh drills

// A sleigh drill bay: skill and director difficulty from the row, then Deep Hold (MISSION_CLEAR) on drgtall
// by default, or the legacy Survey/Vaults/Holdout rotation when terrain_hub_legacy_modes is 1.
static int Hub_Drill (const hub_entry_t *entry, char *map, size_t size)
{
	const qboolean macro = COM_FileExists ("maps/drgtall.bsp", NULL) && Cvar_FindVar ("terrain_macro");
	hub_entry_t	   drill = *entry;
	const char	  *mname = "Deep Hold";
	if (!terrain_hub_legacy_modes.value && macro)
	{
		drill.mission = MISSION_CLEAR;
		drill.cave = "drgtall";
	}
	else
	{
		static const int		 missions[] = {MISSION_SURVEY, MISSION_VAULTS, MISSION_HOLDOUT};
		static const char *const mission_names[] = {"Karst Survey", "Vault Run", "Drill Holdout"};
		static int				 last_pick = -1;
		int						 pick = (int)(Hub_NewSeed () % countof (missions));
		if (pick == last_pick)
			pick = (pick + 1) % (int)countof (missions);
		last_pick = pick;
		drill.mission = missions[pick];
		drill.cave = macro ? "drgtall" : "drgbig";
		mname = mission_names[pick];
	}
	drill.recipe = TERRAIN_KARST_GLACIER_VERSION; // the large shell is the Glacier recipe's, as in the expedition
	Cvar_SetValue ("skill", (float)entry->skill);
	Cvar_Set ("terrain_director_difficulty", entry->director);
	hub_want_macro = macro;
	static const char *const tier[] = {"EASY", "MEDIUM", "HARD"};
	const char *text = va ("%s SLEIGH DRILL\n%s\nSkill %d - %s", tier[CLAMP (0, entry->skill, 2)], mname, entry->skill, entry->director);
	Con_Printf ("hub: drill %s -> %s, skill %d, director %s, shell %s\n", entry->name, mname, entry->skill, entry->director, drill.cave);
	Hub_CenterprintAll (text);
	return Hub_Mission (&drill, map, size);
}

// terrain_hub_boss_after below 0 closes the Titan portal for the session (UTW beta, 2026-12-14)
static qboolean Hub_TitanClosed (void)
{
	return terrain_hub_boss_after.value < 0;
}

static int Hub_MissionsLeft (void)
{
	return q_max (0, (int)terrain_hub_boss_after.value - hub_missions);
}

// The label of a portal: the Titan's depends on how many missions are left.
static const char *Hub_Label (int entry)
{
	static char text[256];
	if (hub_table[entry].action != Hub_Titan)
	{
		if (!hub_table[entry].difficulty)
			return hub_table[entry].label;
		if (hub_table[entry].mission != MISSION_WORM) // the director paces it: one line for its level
			q_snprintf (text, sizeof (text), "%s\n\n%s\nDifficulty: %s (terrain_director_difficulty)", hub_table[entry].label,
						hub_table[entry].difficulty, SV_Director_DifficultyName ());
		else
			q_snprintf (text, sizeof (text), "%s\n\n%s", hub_table[entry].label, hub_table[entry].difficulty);
		return text;
	}
	if (Hub_TitanClosed ())
		return NULL;
	const int left = Hub_MissionsLeft ();
	if (!left)
		return "AGARTHA GATE\nThe seal is broken\nStep in to face the Titan";
	return NULL;
}

// The Titan portal: locked until terrain_hub_boss_after missions are done, then it sends everyone to the
// Titan map as a hub run (so a defeated Titan brings everyone back).
static int Hub_Titan (const hub_entry_t *entry, char *map, size_t size)
{
	(void)entry;
	if (Hub_TitanClosed ())
	{
		Con_Printf ("hub: the Glacier Titan is closed (terrain_hub_boss_after < 0)\n");
		Hub_CenterprintAll ("The ancient stone seal is dormant.");
		return SV_HUB_HANDLED;
	}
	const int left = Hub_MissionsLeft ();
	if (left)
	{
		Con_Printf ("hub: the Glacier Titan is locked, %d of %d missions done, %d remaining\n", hub_missions, (int)terrain_hub_boss_after.value, left);
		Hub_CenterprintAll ("The ancient stone seal is dormant.");
		return SV_HUB_HANDLED;
	}
	const char *finale = SV_Giant_FinaleMap ();
	if (!finale)
	{
		Con_Printf ("hub: the Titan map or model is missing, or deathmatch is on\n");
		Hub_CenterprintAll ("The Glacier Titan is not available on this server.");
		return SV_HUB_HANDLED;
	}
	Con_Printf ("hub: Glacier Titan unlocked, going to %s\n", finale);
	hub_run_pending = true;
	q_strlcpy (map, finale, size);
	return SV_HUB_LEVEL;
}

// Starts the tasting flight from the portal: solo on a one-slot server, otherwise the coop flight (every
// player in it, everyone back on this map afterwards). The flight starts from the command buffer, since
// the portal is touched from inside a changelevel.
static int Hub_FlightFirst (const hub_entry_t *entry, char *map, size_t size)
{
	(void)entry;
	(void)map;
	(void)size;
	const char *flight = terrain_hub_flight.string;
	for (const char *c = flight; *c; ++c)
		if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-'))
			flight = "first"; // a flight name is letters, digits, _ and -
	if (svs.maxclients == 1)
	{
		Con_Printf ("hub: starting the tasting flight\n");
		Cbuf_AddText (va ("flight %s\n", flight));
	}
	else if (!coop.value || deathmatch.value)
	{
		Con_Printf ("hub: the tasting flight needs coop 1 and deathmatch 0\n");
		Hub_CenterprintAll ("The tasting flight needs a coop server.");
	}
	else
	{
		// back to this very map afterwards, which is the hub whenever the portal exists
		Con_Printf ("hub: starting the coop tasting flight, returning to %s\n", sv.name);
		Hub_CenterprintAll ("Tasting flight starting.\n\nVotes are private.");
		Cbuf_AddText (va ("flight %s %s\n", flight, sv.name));
	}
	return SV_HUB_HANDLED;
}

/*
Called by changelevel before it looks for a BSP. SV_HUB_LEVEL: go on with the map written to `map`.
SV_HUB_HANDLED: the portal did its work; touches are ignored for a moment so a player standing in
the volume does not repeat it every frame.
*/
int SV_Hub_Portal (const char *name, char *map, size_t size)
{
	for (size_t i = 0; i < countof (hub_table); ++i)
	{
		if (q_strcasecmp (name, hub_table[i].name))
			continue;
		const int result = hub_table[i].action (&hub_table[i], map, size);
		Hub_Event ("portal", va ("%s -> %s", hub_table[i].name, result == SV_HUB_LEVEL ? map : result == SV_HUB_HANDLED ? "handled" : "refused"));
		if (result == SV_HUB_HANDLED)
			hub_unlock_at = Sys_DoubleTime () + HUB_COOLDOWN; // changelevel_issued is cleared by SV_Hub_Frame then
		return result;
	}
	return SV_HUB_NOT_PORTAL;
}

static void Hub_Portal_f (void)
{
	if (Cmd_Argc () != 2)
	{
		Con_Printf ("hub_portal <name>: does what touching that portal does (karst_new, vaults_new, holdout_new, drill_easy, drill_medium, drill_hard, flight_first, titan)\n");
		return;
	}
	if (!sv.active)
	{
		Con_Printf ("hub_portal: no server\n");
		return;
	}
	Cbuf_AddText (va ("changelevel %s\n", Cmd_Argv (1)));
}

static const char *Hub_FieldString (edict_t *ent, const char *field)
{
	ddef_t *def = ED_FindField (field);
	if (!def || (def->type & ~DEF_SAVEGLOBAL) != ev_string)
		return "";
	return COM_SkipSpace (PR_GetString (GetEdictFieldValue (ent, def->ofs)->string));
}

// Called once the map's entities exist: finds the portals and settles whether this is a hub-launched cave.
void SV_Hub_PrepareMissionRestart (void)
{
	hub_run_pending = hub_run;
	SV_Mission_Prepare (SV_Mission_Type ());
}

// The static Santa mech of the workshop hub: one SOLID_BBOX alias edict per info_notnull "hub_santa_mech" (origin at
// its boots, angles[1] its facing). Called while the level loads, so the model can still be precached.
static void Hub_SpawnMech (void)
{
	if (!COM_FileExists (HUB_MECH_MODEL, NULL))
		return;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ent = EDICT_NUM (e);
		if (ent->free || strcmp (PR_GetString (ent->v.classname), "info_notnull") || strcmp (Hub_FieldString (ent, "targetname"), "hub_santa_mech"))
			continue;
		edict_t *mech = ED_Alloc ();
		mech->v.classname = PR_SetEngineString ("hub_santa_mech");
		mech->v.model = PR_SetEngineString (HUB_MECH_MODEL);
		mech->v.modelindex = SV_Precache_Model (HUB_MECH_MODEL);
		mech->v.solid = SOLID_BBOX;
		mech->v.movetype = MOVETYPE_NONE;
		mech->v.mins[0] = mech->v.mins[1] = -500;
		mech->v.mins[2] = 0;
		mech->v.maxs[0] = mech->v.maxs[1] = 500;
		mech->v.maxs[2] = 2500;
		VectorSubtract (mech->v.maxs, mech->v.mins, mech->v.size);
		VectorCopy (ent->v.origin, mech->v.origin);
		mech->v.angles[1] = ent->v.angles[1];
		SV_LinkEdict (mech, false);
		Con_Printf ("hub: Santa mech docked at %.0f %.0f %.0f yaw %.0f\n", mech->v.origin[0], mech->v.origin[1], mech->v.origin[2], mech->v.angles[1]);
	}
}

static void Hub_SetLightstyle (int style, const char *val)
{
	if (style < 0 || style >= MAX_LIGHTSTYLES)
		return;
	sv.lightstyles[style] = val;
	if (sv.state != ss_active)
		return;
	for (int j = 0; j < svs.maxclients; ++j)
	{
		client_t *client = &svs.clients[j];
		if (client->active || client->spawned)
		{
			MSG_WriteChar (&client->message, svc_lightstyle);
			MSG_WriteChar (&client->message, style);
			MSG_WriteString (&client->message, val);
		}
	}
}

static void Hub_UpdateTitanReveal (void)
{
	const qboolean open = !Hub_TitanClosed () && Hub_MissionsLeft () == 0;
	if ((int)open == hub_titan_revealed)
		return;
	hub_titan_revealed = (int)open;
	Hub_SetLightstyle (HUB_TITAN_LIGHTSTYLE, open ? "klmnonmlk" : "a");
	const qboolean switched = (qcvm != &sv.qcvm);
	if (switched)
		PR_SwitchQCVM (&sv.qcvm);
	for (int i = 0; i < hub_titan_num_glow; ++i)
	{
		edict_t *ent = EDICT_NUM (hub_titan_glow_edicts[i]);
		if (ent->free)
			continue;
		ent->v.solid = SOLID_NOT;
		ent->v.modelindex = open ? hub_titan_glow_models[i] : 0;
		SV_LinkEdict (ent, false);
	}
	for (int p = 0; p < hub_num_portals; ++p)
	{
		if (hub_table[hub_portals[p].entry].action != Hub_Titan)
			continue;
		edict_t *portal = EDICT_NUM (hub_portals[p].edict);
		if (portal->free)
			continue;
		portal->v.solid = open ? SOLID_TRIGGER : SOLID_NOT;
		SV_LinkEdict (portal, false);
	}
	if (switched)
		PR_SwitchQCVM (NULL);
	if (hub_num_portals || hub_titan_num_glow)
		Con_Printf ("hub: Agartha gate %s\n", open ? "AWAKENED (lit)" : "dormant (dark)");
}

static void Hub_InitTitanReveal (void)
{
	hub_titan_num_glow = 0;
	hub_titan_revealed = -1;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts && hub_titan_num_glow < HUB_TITAN_MAX_GLOW; ++e)
	{
		edict_t *ent = EDICT_NUM (e);
		if (ent->free || strcmp (Hub_FieldString (ent, "targetname"), "titan_gate_glow"))
			continue;
		hub_titan_glow_edicts[hub_titan_num_glow] = e;
		hub_titan_glow_models[hub_titan_num_glow] = (int)ent->v.modelindex;
		++hub_titan_num_glow;
	}
	Hub_UpdateTitanReveal ();
}

static void Hub_InitLift (void)
{
	hub_lift_edict = 0;
	hub_lift_state = HUB_LIFT_TOP;
	VectorCopy (vec3_origin, hub_lift_delta);
	hub_lift_depart_at = 0;
	hub_lift_cooldown_until = 0;
	hub_lift_has_onboard = false;
	VectorCopy (vec3_origin, hub_lift_onboard_local);
	hub_lift_onboard_pressed = false;
	hub_lift_num_btns = 0;
	qboolean has_top = false, has_bot = false;
	vec3_t	 top_pos = {0, 0, 0}, bot_pos = {0, 0, 0};

	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t	   *ent = EDICT_NUM (e);
		if (ent->free)
			continue;
		const char *cls = PR_GetString (ent->v.classname);
		const char *tname = Hub_FieldString (ent, "targetname");
		if (!strcmp (tname, "akira_lift"))
			hub_lift_edict = e;
		else if (!strcmp (tname, "akira_lift_top"))
		{
			VectorCopy (ent->v.origin, top_pos);
			has_top = true;
		}
		else if (!strcmp (tname, "akira_lift_bot"))
		{
			VectorCopy (ent->v.origin, bot_pos);
			has_bot = true;
		}
		else if (!strcmp (tname, "akira_lift_onboard"))
		{
			VectorCopy (ent->v.origin, hub_lift_onboard_local);
			hub_lift_has_onboard = true;
		}
		else if (!strcmp (cls, "func_button") && !strcmp (Hub_FieldString (ent, "target"), "akira_lift") && hub_lift_num_btns < HUB_LIFT_MAX_BTNS)
		{
			hub_lift_btns[hub_lift_num_btns].edict = e;
			VectorCopy (ent->v.origin, hub_lift_btns[hub_lift_num_btns].rest_origin);
			hub_lift_btns[hub_lift_num_btns].pressed = false;
			++hub_lift_num_btns;
		}
	}
	if (!hub_lift_edict || !has_top || !has_bot)
	{
		hub_lift_edict = 0;
		return;
	}
	VectorSubtract (bot_pos, top_pos, hub_lift_delta);
	SV_Precache_Sound ("doors/hydro1.wav");
	SV_Precache_Sound ("doors/hydro2.wav");
	SV_Precache_Sound ("buttons/airbut1.wav");
	edict_t *lift = EDICT_NUM (hub_lift_edict);
	lift->v.movetype = MOVETYPE_PUSH;
	lift->v.solid = SOLID_BSP;
	VectorCopy (vec3_origin, lift->v.velocity);
	lift->v.nextthink = 0;
	lift->v.think = 0;
	SV_LinkEdict (lift, false);
	Con_Printf ("hub: diagonal Akira lift ready (edict %d, delta %.0f %.0f %.0f, %d station buttons%s)\n", hub_lift_edict, hub_lift_delta[0],
				hub_lift_delta[1], hub_lift_delta[2], hub_lift_num_btns, hub_lift_has_onboard ? " + onboard console" : "");
}

static void Hub_TriggerLift (qboolean with_delay)
{
	if (!hub_lift_edict)
		return;
	const qboolean switched = (qcvm != &sv.qcvm);
	if (switched)
		PR_SwitchQCVM (&sv.qcvm);
	edict_t *lift = EDICT_NUM (hub_lift_edict);
	if (!lift->free)
	{
		if (hub_lift_state == HUB_LIFT_TOP)
		{
			if (with_delay)
			{
				hub_lift_state = HUB_LIFT_WAIT_DOWN;
				hub_lift_depart_at = Sys_DoubleTime () + HUB_LIFT_DELAY;
				Hub_CenterprintAll ("Workshop Lift departing...");
			}
			else
			{
				hub_lift_state = HUB_LIFT_MOVING_DOWN;
				SV_StartSound (lift, NULL, 2, "doors/hydro2.wav", 255, 1.0f);
			}
		}
		else if (hub_lift_state == HUB_LIFT_BOTTOM)
		{
			hub_lift_state = HUB_LIFT_MOVING_UP;
			SV_StartSound (lift, NULL, 2, "doors/hydro2.wav", 255, 1.0f);
		}
	}
	if (switched)
		PR_SwitchQCVM (NULL);
}

static void Hub_UpdateLift (void)
{
	if (!hub_lift_edict)
		return;
	edict_t *lift = EDICT_NUM (hub_lift_edict);
	if (lift->free)
	{
		hub_lift_edict = 0;
		return;
	}
	for (int i = 0; i < hub_lift_num_btns; ++i)
	{
		edict_t *btn = EDICT_NUM (hub_lift_btns[i].edict);
		if (btn->free)
			continue;
		vec3_t diff;
		VectorSubtract (btn->v.origin, hub_lift_btns[i].rest_origin, diff);
		const qboolean down = VectorLength (diff) > 0.5f;
		if (down && !hub_lift_btns[i].pressed)
			Hub_TriggerLift (hub_lift_state == HUB_LIFT_TOP);
		hub_lift_btns[i].pressed = down;
	}
	const double now = Sys_DoubleTime ();
	if (hub_lift_has_onboard)
	{
		vec3_t console_pos;
		VectorAdd (lift->v.origin, hub_lift_onboard_local, console_pos);
		qboolean touching = false;
		for (int c = 0; c < svs.maxclients; ++c)
		{
			client_t *cl = &svs.clients[c];
			if (!cl->active || !cl->spawned || !cl->edict || cl->edict->v.health <= 0)
				continue;
			const float *o = cl->edict->v.origin;
			if (fabsf (o[0] - console_pos[0]) <= 40.0f && fabsf (o[1] - console_pos[1]) <= 44.0f && fabsf (o[2] - console_pos[2]) <= 56.0f)
			{
				touching = true;
				break;
			}
		}
		if (touching && !hub_lift_onboard_pressed && now >= hub_lift_cooldown_until &&
			(hub_lift_state == HUB_LIFT_TOP || hub_lift_state == HUB_LIFT_BOTTOM))
		{
			SV_StartSound (lift, console_pos, 2, "buttons/airbut1.wav", 255, 1.0f);
			Hub_TriggerLift (false);
		}
		hub_lift_onboard_pressed = touching;
	}
	if (hub_lift_state == HUB_LIFT_WAIT_DOWN && now >= hub_lift_depart_at)
	{
		hub_lift_state = HUB_LIFT_MOVING_DOWN;
		SV_StartSound (lift, NULL, 2, "doors/hydro2.wav", 255, 1.0f);
	}
	if (hub_lift_state == HUB_LIFT_MOVING_DOWN || hub_lift_state == HUB_LIFT_MOVING_UP)
	{
		vec3_t target, diff, dir;
		if (hub_lift_state == HUB_LIFT_MOVING_DOWN)
			VectorCopy (hub_lift_delta, target);
		else
			VectorCopy (vec3_origin, target);
		VectorSubtract (target, lift->v.origin, diff);
		const float dist = VectorLength (diff);
		vec3_t		travel;
		if (hub_lift_state == HUB_LIFT_MOVING_DOWN)
			VectorCopy (hub_lift_delta, travel);
		else
			VectorScale (hub_lift_delta, -1.0f, travel);
		if (dist <= HUB_LIFT_SPEED * 0.08f || DotProduct (diff, travel) <= 0.0f)
		{
			VectorCopy (target, lift->v.origin);
			VectorCopy (vec3_origin, lift->v.velocity);
			lift->v.nextthink = 0;
			SV_LinkEdict (lift, false);
			SV_StartSound (lift, NULL, 2, "doors/hydro1.wav", 255, 1.0f);
			hub_lift_state = (hub_lift_state == HUB_LIFT_MOVING_DOWN) ? HUB_LIFT_BOTTOM : HUB_LIFT_TOP;
			hub_lift_cooldown_until = now + 1.5;
		}
		else
		{
			VectorScale (diff, 1.0f / dist, dir);
			VectorScale (dir, HUB_LIFT_SPEED, lift->v.velocity);
			lift->v.nextthink = lift->v.ltime + 1.0f;
		}
	}
}

static void Hub_Lift_f (void)
{
	if (!sv.active || !hub_lift_edict)
	{
		Con_Printf ("hub_lift: no diagonal lift on this map\n");
		return;
	}
	Hub_TriggerLift (false);
}

static void Hub_UnlockTitan_f (void)
{
	if (!sv.active)
	{
		Con_Printf ("hub_unlock_titan: no server\n");
		return;
	}
	Hub_SetMissions (q_max (hub_missions, q_max (0, (int)terrain_hub_boss_after.value)));
	Hub_UpdateTitanReveal ();
}

void SV_Hub_NewMap (void)
{
	hub_num_portals = 0;
	memset (hub_last_label, 0, sizeof (hub_last_label));
	hub_run = hub_run_pending;
	hub_run_pending = false;
	hub_returning = false;
	hub_mission_counted = false;
	hub_ended_at = 0;
	hub_complete_at = 0;
	hub_unlock_at = 0;
	hub_countdown_shown = 0;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts && hub_num_portals < HUB_MAX_PORTALS; ++e)
	{
		edict_t *ent = EDICT_NUM (e);
		if (ent->free || strcmp (PR_GetString (ent->v.classname), "trigger_changelevel"))
			continue;
		const char *map = Hub_FieldString (ent, "map");
		for (size_t i = 0; i < countof (hub_table); ++i)
		{
			if (q_strcasecmp (map, hub_table[i].name))
				continue;
			hub_portals[hub_num_portals].edict = e;
			hub_portals[hub_num_portals++].entry = (int)i;
			Con_Printf ("hub: portal %s at edict %d\n", hub_table[i].name, e);
			break;
		}
	}
	Hub_SpawnMech ();
	Hub_InitLift ();
	Hub_InitTitanReveal ();
	if (hub_run)
		Con_Printf ("hub: this level was entered from the hub; the end of it returns to \"%s\"\n", terrain_hub.string);
}

static void Hub_Labels (void)
{
	const double now = Sys_DoubleTime ();
	for (int c = 0; c < svs.maxclients; ++c)
	{
		client_t *client = &svs.clients[c];
		if (!client->active || !client->spawned || !client->edict || client->edict->v.health <= 0)
			continue;
		const float *o = client->edict->v.origin;
		for (int p = 0; p < hub_num_portals; ++p)
		{
			edict_t *portal = EDICT_NUM (hub_portals[p].edict);
			if (portal->free)
				continue;
			qboolean near = true;
			for (int i = 0; i < 3 && near; ++i)
			{
				const float lo = portal->v.origin[i] + portal->v.mins[i], hi = portal->v.origin[i] + portal->v.maxs[i];
				const float reach = i == 2 ? HUB_LABEL_RANGE_Z : HUB_LABEL_RANGE;
				near = o[i] >= lo - reach && o[i] <= hi + reach;
			}
			if (!near)
			{
				hub_last_label[c][p] = 0;
				continue;
			}
			if (now - hub_last_label[c][p] >= HUB_LABEL_REPEAT)
			{
				const char *label = Hub_Label (hub_portals[p].entry);
				if (label && *label)
					Hub_Centerprint (client, label);
				hub_last_label[c][p] = now;
			}
		}
	}
}

static qboolean Hub_ResultsSentToAll (void)
{
	return SV_Terrain_KarstResultsSent ();
}

// Every server frame, also while the world is frozen at the end of a Karst Survey.
void SV_Hub_Frame (void)
{
	if (!sv.active)
		return;
	const double now = Sys_DoubleTime ();
	if (hub_unlock_at && now >= hub_unlock_at)
	{
		hub_unlock_at = 0;
		svs.changelevel_issued = false; // a portal that stayed on the level can be used again
	}
	if (hub_num_portals)
	{
		if (svs.maxclients == 1)
			hub_missions = svs.serverflags >> HUB_FLAGS_SHIFT; // a loaded game brings its own count
		Hub_Labels ();
		Hub_UpdateTitanReveal ();
	}
	Hub_UpdateLift ();
	if (!hub_run || hub_returning)
		return;
	const qboolean titan = SV_Giant_TitanDefeated ();
	if (!titan && !SV_Terrain_KarstComplete ())
		return;
	if (!hub_mission_counted)
	{
		hub_mission_counted = true;
		if (titan)
		{
			Hub_SetMissions (0);
			Con_Printf ("hub: Glacier Titan defeated, the mission count is back to 0 (Titan locked)\n");
		}
		else
		{
			Hub_SetMissions (hub_missions + 1);
			Con_Printf ("hub: mission %d complete, %d remaining before the Titan\n", hub_missions, Hub_MissionsLeft ());
			Hub_Event ("mission_complete", NULL);
			if (!Hub_MissionsLeft () && !Hub_TitanClosed ())
				Hub_CenterprintAll ("The Glacier Titan is unlocked.");
		}
	}
	if (!terrain_hub.string[0])
		return;
	if (titan && SV_Giant_CreditsLeft () > 0)
		return;
	if (!hub_ended_at)
		hub_ended_at = now;
	if (!hub_complete_at)
	{
		if (titan || Hub_ResultsSentToAll ())
		{
			hub_complete_at = now;
			Con_Printf ("hub: returning to \"%s\" in %.0f seconds\n", terrain_hub.string, terrain_hub_dwell.value);
			Hub_Event ("countdown", NULL);
		}
		else if (now - hub_ended_at >= terrain_hub_timeout.value)
		{
			// a client that is slow, stuck or gone must not keep everyone in a finished cave
			hub_complete_at = now - terrain_hub_dwell.value;
			Con_Printf ("hub: the result did not reach every client within %.0f seconds, returning to \"%s\" now\n", terrain_hub_timeout.value, terrain_hub.string);
		}
		else
			return;
	}
	if (now - hub_complete_at < terrain_hub_dwell.value)
	{
		// a countdown under the result, once a second (the client draws centerprints over the results screen)
		const int left = (int)ceil (terrain_hub_dwell.value - (now - hub_complete_at));
		if (left >= 1 && left != hub_countdown_shown && (!titan || left <= 5)) // the last credit card stands there first
		{
			hub_countdown_shown = left;
			Hub_CenterprintAll (va ("Returning to the hub in %d", left));
		}
		return;
	}
	char path[MAX_QPATH];
	q_snprintf (path, sizeof (path), "maps/%s.bsp", terrain_hub.string);
	hub_returning = true;
	if (!COM_FileExists (path, NULL))
	{
		Con_Printf ("hub: cannot return, %s is missing\n", path);
		return;
	}
	Con_Printf ("hub: back to %s\n", terrain_hub.string);
	Hub_Event ("return", titan ? "titan" : "mission");
	Cbuf_AddText (va ("changelevel %s\n", terrain_hub.string));
}

/*
The start loadout of a hub-launched level. Stock coop carries each player's items from level to level through
SetChangeParms and the spawn parms, so a grenade launcher found in one cave (or anything held in the hub) was in
hand at the start of the next. Called by changelevel right after SV_SaveSpawnparms when a portal sent everyone to
a level, or a run sent them back to the hub: the parms are made fresh by the progs' SetNewParms and then the terrain_hub_loadout words are applied
(stock parm layout: parm1 items, parm2 health, parm3 armour, parm4-7 shells, nails, rockets, cells, parm8 the
weapon, parm9 armour type). Only parm1-9 change, so the engine's own parms (the avatar skin) ride on. The
workshop tools are not items and are untouched. Weapons picked up in the level are kept through deaths by the
coop respawn rules as before; the team weapon set starts empty on every map.
*/
static const struct
{
	const char *name, *alias;
	int			bit;
} hub_weapons[] = {
	{"axe", "pickaxe", IT_AXE},
	{"shotgun", "sg", IT_SHOTGUN},
	{"supershotgun", "ssg", IT_SUPER_SHOTGUN},
	{"nailgun", "ng", IT_NAILGUN},
	{"supernailgun", "sng", IT_SUPER_NAILGUN},
	{"grenadelauncher", "gl", IT_GRENADE_LAUNCHER},
	{"rocketlauncher", "rl", IT_ROCKET_LAUNCHER},
	{"lightning", "lg", IT_LIGHTNING},
};
static const char *const hub_parm_words[] = {NULL, "health", "armor", "shells", "nails", "rockets", "cells"}; // parm1-7

// Parses terrain_hub_loadout into weapon bits and parm values (NAN where the word is absent).
static qboolean Hub_ParseLoadout (int *weapons, float parms[7])
{
	char		buf[256];
	const char *bad = NULL;
	*weapons = 0;
	for (int i = 0; i < 7; ++i)
		parms[i] = NAN;
	q_strlcpy (buf, terrain_hub_loadout.string, sizeof (buf));
	for (char *word = strtok (buf, " \t,"); word; word = strtok (NULL, " \t,"))
	{
		qboolean known = false;
		for (size_t i = 0; i < countof (hub_weapons) && !known; ++i)
			if (!q_strcasecmp (word, hub_weapons[i].name) || !q_strcasecmp (word, hub_weapons[i].alias))
				*weapons |= hub_weapons[i].bit, known = true;
		for (int i = 1; i < 7 && !known; ++i)
			if (!q_strcasecmp (word, hub_parm_words[i]))
			{
				const char *n = strtok (NULL, " \t,");
				if (!n)
					bad = word;
				else
					parms[i] = (float)q_max (0, atoi (n));
				known = true;
			}
		if (!known && !bad)
			bad = word;
	}
	if (bad)
		Con_Printf ("hub: terrain_hub_loadout: \"%s\" is not a weapon or an amount (%s)\n", bad, terrain_hub_loadout.string);
	return !bad;
}

void SV_Hub_StartLoadout (qboolean portal)
{
	int	  weapons;
	float parms[7];
	if (!(portal ? hub_run_pending : hub_returning) || !terrain_hub_loadout.string[0] || !Hub_ParseLoadout (&weapons, parms))
		return;
	// the best weapon of the loadout that has ammunition, else the axe
	static const struct { int bit, ammo; } order[] = {
		{IT_LIGHTNING, 6}, {IT_ROCKET_LAUNCHER, 5}, {IT_SUPER_NAILGUN, 4}, {IT_GRENADE_LAUNCHER, 5},
		{IT_NAILGUN, 4}, {IT_SUPER_SHOTGUN, 3}, {IT_SHOTGUN, 3}};
	for (int c = 0; c < svs.maxclients; ++c)
	{
		client_t *client = &svs.clients[c];
		if (!client->active)
			continue;
		PR_ExecuteProgram (pr_global_struct->SetNewParms);
		float *parm = client->spawn_parms;
		for (int i = 0; i < 9; ++i)
			parm[i] = (&pr_global_struct->parm1)[i];
		const int all = IT_AXE | IT_SHOTGUN | IT_SUPER_SHOTGUN | IT_NAILGUN | IT_SUPER_NAILGUN | IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER | IT_LIGHTNING;
		parm[0] = (float)(((int)parm[0] & ~all) | weapons);
		for (int i = 1; i < 7; ++i)
			if (!isnan (parms[i]))
				parm[i] = parms[i];
		parm[7] = IT_AXE;
		for (size_t i = 0; i < countof (order); ++i)
			if ((weapons & order[i].bit) && parm[order[i].ammo] > 0)
			{
				parm[7] = order[i].bit;
				break;
			}
		if (!(weapons & (int)parm[7]))
			parm[7] = 0;
	}
	Con_Printf ("hub: start loadout for the new level: %s\n", terrain_hub_loadout.string);
}

// Server console: what each player holds now (items word, weapon, ammunition, health); the loadout test reads it.
static void Hub_Loadout_f (void)
{
	if (!sv.active)
	{
		Con_Printf ("hub_loadout: no server\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	for (int c = 0; c < svs.maxclients; ++c)
	{
		const client_t *client = &svs.clients[c];
		if (!client->active || !client->spawned || !client->edict)
			continue;
		const edict_t *e = client->edict;
		char		   names[128] = "";
		for (size_t i = 0; i < countof (hub_weapons); ++i)
			if ((int)e->v.items & hub_weapons[i].bit)
				q_strlcat (names, va ("%s%s", names[0] ? "," : "", hub_weapons[i].name), sizeof (names));
		Con_Printf (
			"hub_loadout: map %s player %d weapons %s weapon %d shells %d nails %d rockets %d cells %d health %d\n", sv.name, c + 1,
			names[0] ? names : "none", (int)e->v.weapon, (int)e->v.ammo_shells, (int)e->v.ammo_nails, (int)e->v.ammo_rockets, (int)e->v.ammo_cells,
			(int)e->v.health);
	}
	PR_SwitchQCVM (NULL);
}

// Debug and server-admin command: brings everyone back to the hub now, from any level (abandon a cave).
static void Hub_Return_f (void)
{
	char path[MAX_QPATH];
	if (!sv.active)
	{
		Con_Printf ("hub_return: no server\n");
		return;
	}
	q_snprintf (path, sizeof (path), "maps/%s.bsp", terrain_hub.string);
	if (!terrain_hub.string[0] || !COM_FileExists (path, NULL))
	{
		Con_Printf ("hub_return: terrain_hub is not set to a map that exists\n");
		return;
	}
	hub_returning = true;
	Con_Printf ("hub: back to %s\n", terrain_hub.string);
	Hub_Event ("return", "hub_return");
	Cbuf_AddText (va ("changelevel %s\n", terrain_hub.string));
}

int SV_Hub_RunActive (void)
{
	return hub_run;
}

// The hub's part of the objective snapshot (objective.h): on a map with hub portals, what to do next there.
// Returns false on any other map.
qboolean SV_Hub_Objective (obj_snapshot_t *o)
{
	if (!hub_num_portals)
		return false;
	o->kind = OBJ_KIND_HUB;
	o->count = hub_missions;
	o->total = q_max (0, (int)terrain_hub_boss_after.value);
	const int left = Hub_MissionsLeft ();
	if (Hub_TitanClosed ())
	{
		o->phase = OBJ_PHASE_HUB_PICK;
		o->total = 0;
		q_strlcpy (o->action, "Pick a portal", sizeof (o->action));
		return true;
	}
	if (left)
	{
		o->phase = OBJ_PHASE_HUB_PICK;
		q_strlcpy (o->action, "Pick a Sleigh Drill", sizeof (o->action));
		return true;
	}
	o->phase = OBJ_PHASE_HUB_TITAN;
	q_strlcpy (o->action, "Agartha gate awakened - step in together", sizeof (o->action));
	for (int p = 0; p < hub_num_portals && o->num_targets < OBJ_MAX_TARGETS; ++p)
	{
		edict_t *portal = EDICT_NUM (hub_portals[p].edict);
		if (portal->free || hub_table[hub_portals[p].entry].action != Hub_Titan)
			continue;
		obj_target_t *t = &o->targets[o->num_targets++];
		t->type = OBJ_TARGET_PORTAL;
		t->id = hub_portals[p].edict;
		for (int i = 0; i < 3; ++i)
			t->pos[i] = 0.5f * (portal->v.absmin[i] + portal->v.absmax[i]);
	}
	return true;
}

// A new server (the map command), as opposed to a changelevel, starts the mission count over.
void SV_Hub_NewSession (void)
{
	hub_missions = 0;
}

const char *terrain_hub_name (void)
{
	return terrain_hub.string;
}

void SV_Hub_Init (void)
{
	Cvar_RegisterVariable (&terrain_hub);
	Cvar_RegisterVariable (&terrain_hub_dwell);
	Cvar_RegisterVariable (&terrain_hub_timeout);
	Cvar_RegisterVariable (&terrain_expedition);
	Cvar_RegisterVariable (&terrain_hub_cave);
	Cvar_RegisterVariable (&terrain_hub_flight);
	Cvar_RegisterVariable (&terrain_hub_boss_after);
	Cvar_RegisterVariable (&terrain_hub_loadout);
	Cvar_RegisterVariable (&terrain_layout_players);
	Cvar_RegisterVariable (&terrain_hub_seeds_survey);
	Cvar_RegisterVariable (&terrain_hub_seeds_vaults);
	Cvar_RegisterVariable (&terrain_hub_seeds_holdout);
	Cvar_RegisterVariable (&terrain_hub_seeds_worm);
	Cvar_RegisterVariable (&terrain_hub_legacy_modes);
	Cmd_AddCommand ("hub_loadout", Hub_Loadout_f);
	Cmd_AddCommand ("hub_return", Hub_Return_f);
	Cmd_AddCommand ("hub_portal", Hub_Portal_f);
	Cmd_AddCommand ("hub_lift", Hub_Lift_f);
	Cmd_AddCommand ("hub_unlock_titan", Hub_UnlockTitan_f);
}
