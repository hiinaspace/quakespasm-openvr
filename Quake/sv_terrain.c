/*
 * Server side of the editable terrain prototype: owns the region, the log of edits, and the
 * player hooks that edit it (axe digging) or help cross it (jetpack).
 * GPL-2.0-or-later, as the rest of the engine.
 *
 * The whole terrain state is (seed, size, origin, ordered op log). Every edit goes through
 * SV_Terrain_Edit, so replicating that log is all a remote client will need; today the listen
 * server's own client simply reads terrain_active.
 */
#include "quakedef.h"
#include "terrain.h"
#include "objective.h"
#include "terrain_rooms.h"
#include "sv_hub.h"
#include "sv_mission.h"

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif

unsigned terrain_epoch; // bumped whenever terrain_active is replaced or freed

static terrain_op_t *sv_terrain_ops;
static uint64_t		 sv_terrain_base_hash;

static cvar_t		 terrain_karst = {"terrain_karst", "0", CVAR_NONE};
static int			 sv_karst_version;
static cvar_t sv_relief_cvars[RELIEF_PARAM_COUNT] = {
	[RELIEF_WARP] = {"terrain_relief_warp", "100", CVAR_NONE},
	[RELIEF_ROUGHNESS] = {"terrain_relief_roughness", "100", CVAR_NONE},
	[RELIEF_FIT] = {"terrain_relief_fit", "6", CVAR_NONE},
	[RELIEF_FRACTURES] = {"terrain_relief_fractures", "1", CVAR_NONE},
	[RELIEF_ICE] = {"terrain_relief_ice", "1", CVAR_NONE},
};
static int sv_relief[RELIEF_PARAM_COUNT];
static cvar_t karst_features = {"terrain_karst_features", "63", CVAR_NONE};
static cvar_t karst_finale = {"terrain_karst_finale", "1", CVAR_NONE};
static cvar_t karst_fiends = {"terrain_karst_fiends", "4", CVAR_NONE};
static cvar_t karst_roster_cap = {"terrain_karst_roster", "14", CVAR_NONE}; // monsters the full Karst recipes place (the two targets included); the director brings the rest
static cvar_t karst_fiend_health = {"terrain_karst_fiend_health", "65", CVAR_NONE};
static cvar_t karst_fiend_speed = {"terrain_karst_fiend_speed", "0.42", CVAR_NONE};
static cvar_t karst_ground_normal = {"terrain_karst_ground_normal", "0.74", CVAR_NONE};
static cvar_t karst_ground_climb = {"terrain_karst_ground_climb", "0", CVAR_NONE};
static unsigned sv_karst_features;
// The crew layout's room for the next recipe 7 cave (sv_hub.c sets it at each portal launch from the frozen party
// size): 0 Classic, 1 Bell Foundry, 2 Split Viaduct. Other recipes ignore it.
static cvar_t karst_atrium = {"terrain_atrium", "1", CVAR_NONE};
static cvar_t karst_room = {"terrain_karst_room", "0", CVAR_NONE};
static cvar_t karst_macro = {"terrain_macro", "0", CVAR_NONE}; // 1: the expedition cave is a 1:1 macro cave (wire recipe 10, drgtall)
static terrain_room_t sv_room; // the generated cave's crew room (kind TERRAIN_ROOM_NONE when Classic)
static cvar_t sv_vault_cvars[VAULT_PARAM_COUNT] = {
	[VAULT_HEIGHT] = {"terrain_karst_vaults", "100", CVAR_NONE},
	[VAULT_ARCHES] = {"terrain_karst_arches", "100", CVAR_NONE},
	[VAULT_BRIDGES] = {"terrain_karst_bridges", "100", CVAR_NONE},
	[VAULT_FRACTURE] = {"terrain_karst_ice_joints", "100", CVAR_NONE},
};
static int sv_vault[VAULT_PARAM_COUNT];
static double karst_started;
static int karst_result_seconds, karst_result_kills, karst_result_total;

static int			 karst_targets[2], karst_beacon;
static enum { KARST_IN_PROGRESS, KARST_COMPLETE, KARST_ENTERING_FINALE } karst_finished;
static unsigned karst_dead;
static qboolean karst_external; // a mission variant without a Karst recipe ended the level (SV_Terrain_MissionComplete)
static int			 karst_reported[MAX_SCOREBOARD];
static qboolean		 sv_terrain_ice_used; // whether the region was generated with ice; clients regenerate it the same way
static int			 sv_terrain_arena_floor = INT_MIN; // a drgarena* map's flat floor (lattice height); INT_MIN: a cave
static int			 sv_terrain_num_ops, sv_terrain_cap_ops;
static double		 sv_terrain_next_dig[MAX_SCOREBOARD + 1];
static int			 sv_terrain_dig_swings[MAX_SCOREBOARD + 1]; // axe swings since the last bite

static cvar_t terrain_seed = {"terrain_seed", "1", CVAR_NONE};			   // cave seed for drg* maps
static cvar_t terrain_axedig = {"terrain_axedig", "1", CVAR_NONE};		   // the axe digs
static cvar_t terrain_axeswings = {"terrain_axeswings", "3", CVAR_NONE};	   // axe swings a bite takes, so tunnelling is slow work; 1 is every swing
static cvar_t terrain_axefx = {"terrain_axefx", "1", CVAR_NONE};		   // axe bites sound and throw chips
static cvar_t terrain_jetpack = {"terrain_jetpack", "0", CVAR_NONE};	   // hold jump in the air to climb
static cvar_t terrain_jetpack_thrust = {"terrain_jetpack_thrust", "1500", CVAR_NONE}; // units/s^2, against sv_gravity
static cvar_t terrain_blast = {"terrain_blast", "64", CVAR_NONE};				   // radius an explosion digs; 0 turns it off
static cvar_t terrain_slope = {"terrain_slope", "0.55", CVAR_NONE};					   // least walkable floor normal z on terrain (BSP: 0.7)
static cvar_t terrain_vault = {"terrain_vault", "1", CVAR_NONE};					   // hold jump at a ledge to climb onto it
static cvar_t terrain_vault_height = {"terrain_vault_height", "96", CVAR_NONE};		   // highest ledge above the feet
static cvar_t terrain_crawlers = {"terrain_crawlers", "4", CVAR_NONE};				   // surface-crawling fiends added to a drg* map
// Which monsters crawl: a comma list of classname[:scale[:health[:speed[:spawnflags]]]], used in
// turn. The classname must be a spawn function of the running progs.dat.
static cvar_t terrain_crawler_types = {"terrain_crawler_types", "monster_demon1:1:60:0.5", CVAR_NONE};
static cvar_t terrain_crawler_speed = {"terrain_crawler_speed", "210", CVAR_NONE};
static cvar_t terrain_crawler_nav = {"terrain_crawler_nav", "2", CVAR_NONE};	   // 0 straight at the enemy, 1 flow field through open air, 2 along surfaces
static cvar_t terrain_crawler_pounce = {"terrain_crawler_pounce", "360", CVAR_NONE}; // a stalled crawler jumps at an enemy this close and in sight; 0 is off
static int	  nav_stats[4];															   // shell cells, seeds, reached cells, pounces
static float  nav_ms;
static cvar_t terrain_crawler_sense = {"terrain_crawler_sense", "900", CVAR_NONE}; // crawlers wake for a player this close, seen or not
static cvar_t terrain_monsterstep = {"terrain_monsterstep", "1", CVAR_NONE};		   // slope-tolerant monster steps on terrain
static cvar_t terrain_jetpack_speed = {"terrain_jetpack_speed", "260", CVAR_NONE};	  // fastest climb
static cvar_t terrain_monsterclimb = {"terrain_monsterclimb", "3", CVAR_NONE};		  // levels (32 units each) a walking monster may jump up onto a ledge
static cvar_t terrain_pathfind = {"terrain_pathfind", "1", CVAR_NONE};				  // walking monsters follow a route through the cave
static cvar_t terrain_roster_grunts = {"terrain_roster_grunts", "0", CVAR_NONE}; // 1: the generated caves place the shotgun grunt (monster_army) again
static cvar_t terrain_start_clear = {"terrain_start_clear", "1400", CVAR_NONE};	// path units around a Karst start that hold no roster monster; 0 is off
static cvar_t terrain_ice = {"terrain_ice", "1", CVAR_NONE}; // grow ice pillars and icicles in new caves; 0 is the plain worm cave

#define FLARE_MODEL "progs/s_light.spr"
#define WORKSHOP_FLARE_MODEL "progs/workshop/flare.mdl" // the hand flare, when the engine pak has it
#define MAX_FLARE_LIGHTS 8
#define MAX_FLARE_ENTITIES 64
static cvar_t terrain_flare_burn = {"terrain_flare_burn", "75", CVAR_NONE};

// Shared with sv_workshop.c (declared extern there): 1 turns on the escape tuning, 0 keeps the baseline.
cvar_t terrain_escape = {"terrain_escape", "0", CVAR_NONE};

static struct
{
	double until, next;
	float  top_z, dir[2];
	// terrain_escape only
	double buffer_until, ground_at, log_at, crowd_log_at;
	float landing_xy[2];
	qboolean jump_was;
} sv_terrain_vaults[MAX_SCOREBOARD + 1];

#define ESCAPE_BUFFER	0.18 // a jump pressed this shortly before a ledge is in reach still counts
#define ESCAPE_COYOTE	0.32 // ground contact this recent still counts as standing (no climbing from mid-air)
#define ESCAPE_CROWD_N	16
static struct
{
	int	   ent;
	double reset;
	float  used;
} sv_terrain_escape_budget[ESCAPE_CROWD_N];

#define MAX_CRAWLERS   32
typedef struct
{
	edict_t *ent;
	int		 attached;
	float	 normal[3], forward[3];
	double	 air_since;
	float	 scale, speed, want_health;
	float	 feet, half_width, height; // from the monster's own box, times scale, once QuakeC has set it
	int		 sized;
	float	 best_dist;				 // closest it has been to its enemy since it last made headway
	double	 stall_since, pounce_at; // when headway stopped; when it last jumped
	float	 nav_goal[3];			 // the point on the way it has committed to
	double	 nav_until;
	int		 dbg;
	int		 nav_best;	 // fewest cells from the goal it has been
	double	 nav_gain_at; // when it last got a cell nearer
} terrain_crawler_t;
static terrain_crawler_t sv_terrain_crawlers[MAX_CRAWLERS];
static int				 sv_terrain_num_crawlers;
static int				 nav_ops_seen = -1; // op count the crawler flow field was built for
static int		sv_terrain_sniff_state, sv_terrain_sniff_count;
static float	sv_terrain_sniff_pos[3];

#define DRG_SIZE_X 6
#define DRG_SIZE_Y 6
#define DRG_SIZE_Z 3
#define DRG_SIZE_MAX TERRAIN_WIRE_CHUNKS // chunks per axis at most (7680 units): a 15 x 15 x 11 cave has about 10 million walking cells

static unsigned KarstFeatureMask (void)
{
	const float value = karst_features.value;
	return isfinite (value) ? (unsigned)CLAMP (0.0f, value, (float)KARST_FULL_ALL) : KARST_FULL_ALL;
}

static void WalkReset (void);

// The lab has exactly one local client. Give it a private, pre-edit copy so a
// large preview does not pay for the full SDF and navigation retries twice.
static terrain_t *lab_base;

terrain_t *SV_Terrain_TakeLabBase (const int32_t origin[3], const int32_t size[3], uint32_t seed, uint64_t hash)
{
	terrain_t *base = lab_base;
	if (!base || seed != base->seed || hash != sv_terrain_base_hash ||
		memcmp (origin, base->origin, sizeof (base->origin)) || memcmp (size, base->size, sizeof (base->size)))
		return NULL;
	lab_base = NULL;
	return base;
}

static void LabSnapshot (terrain_t *t)
{
	terrain_t *base = Terrain_Create (t->origin, t->size, t->seed);
	for (int i = 0; i < t->size[0] * t->size[1] * t->size[2]; ++i)
	{
		const terrain_chunk_t *src = &t->chunks[i];
		terrain_chunk_t *dst = &base->chunks[i];
		dst->uniform_sdf = src->uniform_sdf;
		if (!src->sdf)
			continue;
		dst->sdf = malloc (TERRAIN_CHUNK_CELLS);
		dst->mat = malloc (TERRAIN_CHUNK_CELLS);
		if (!dst->sdf || !dst->mat)
		{
			Terrain_Free (base);
			return;
		}
		memcpy (dst->sdf, src->sdf, TERRAIN_CHUNK_CELLS);
		memcpy (dst->mat, src->mat, TERRAIN_CHUNK_CELLS);
	}
	if (t->plan && (base->plan = (terrain_plan_t *)malloc (sizeof (*base->plan))) != NULL)
		memcpy (base->plan, t->plan, sizeof (*base->plan)); // both keep the room list
	if (t->sockets && t->num_sockets > 0) // the base owns its own copy, so it frees cleanly in Terrain_Free
	{
		base->sockets = (terrain_socket_t *)malloc ((size_t)t->num_sockets * sizeof (*base->sockets));
		if (base->sockets)
		{
			memcpy (base->sockets, t->sockets, (size_t)t->num_sockets * sizeof (*base->sockets));
			base->num_sockets = t->num_sockets;
		}
	}
	lab_base = base;
}

void SV_Terrain_Clear (void)
{
	Terrain_Free (lab_base);
	lab_base = NULL;
	SV_Kit_Clear ();
	SV_Terrain_WormReset ();
	SV_Terrain_IceReset ();
	SV_Terrain_LavaReset ();
	if (!terrain_active)
		return;
	Terrain_Free (terrain_active);
	terrain_active = NULL;
	sv_terrain_num_ops = 0;
	++terrain_epoch;
	WalkReset ();
}

static unsigned LabSetting (const char *name, int maximum)
{
	const float v = Cvar_VariableValue (name);
	return isfinite (v) ? (unsigned)CLAMP (0, v, maximum) : 0;
}

// Wire recipe 10: a macro cave from a server that is not a local -cavelab session (those keep sending recipe 9 with their lab fields).
static qboolean SV_Terrain_MacroWire (void)
{
	return ((sv_karst_features >> KARST_LAB_MACRO) & 7) != 0 && !(svs.maxclients == 1 && COM_CheckParm ("-cavelab"));
}

static unsigned LabFeatures (void)
{
	return (LabSetting ("lab_tunnels", 12) << KARST_LAB_TUBE) |
		   (LabSetting ("lab_gallery", 15) << KARST_LAB_HALL) |
		   (LabSetting ("lab_entry", 12) << KARST_LAB_ENTRY) |
		   (LabSetting ("lab_hub", 2) << KARST_LAB_HUB) |
		   (LabSetting ("lab_extra", 4) << KARST_LAB_EXTRA) |
		   (LabSetting ("lab_arrival", 2) << KARST_LAB_ARRIVAL) |
		   (LabSetting ("lab_bends", 1) << KARST_LAB_BENDS) |
		   (LabSetting ("lab_macro", 6) << KARST_LAB_MACRO);
}

void SV_Terrain_SpawnAt (const float center[3], uint32_t seed, const int32_t size[3])
{
	int32_t origin[3];
	SV_Terrain_Clear ();
	for (int i = 0; i < 3; ++i)
		origin[i] = (int)floorf (center[i] / TERRAIN_CELL + 0.5f) * TERRAIN_CELL - size[i] * TERRAIN_CHUNK_UNITS / 2;
	terrain_t	*t = Terrain_Create (origin, size, seed);
	const double start = Sys_DoubleTime ();
	memset (&sv_room, 0, sizeof (sv_room));
	if (sv_terrain_arena_floor != INT_MIN)
		Terrain_GenerateFlat (t, sv_terrain_arena_floor); // a debug arena: a flat floor, no cave
	else if (sv_karst_version >= TERRAIN_KARST_RELIEF_VERSION)
	{
		for (int i = 0; i < RELIEF_PARAM_COUNT; ++i)
		{
			const float value = sv_relief_cvars[i].value;
			sv_relief[i] = isfinite (value) ? (int)CLAMP (0.0f, value, (float)terrain_relief_max[i]) : terrain_relief_defaults[i];
		}
		Con_Printf ("Karst relief: warp %d, roughness %d, fit %d, fractures %d, ice %d\n",
			sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE]);
		if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		{
			sv_karst_features = KarstFeatureMask ();
			if (sv_karst_version == TERRAIN_KARST_GLACIER_VERSION)
			{
				const int room = (int)karst_room.value;
				sv_karst_features |= room == 1 ? KARST_GLACIER_FOUNDRY : room == 2 ? KARST_GLACIER_VIADUCT : 0;
				if (karst_atrium.value && SV_Mission_Type () == MISSION_VAULTS && (!strcmp (sv.name, "drgbig") || !strcmp (sv.name, "drgtall")))
					sv_karst_features |= KARST_GLACIER_ATRIUM;
				// Macro expedition: a 1:1 macro cave (mixed families, cistern arrival, doglegs) in place of the Crew Viaduct, sent as wire recipe 10.
				if (karst_macro.value > 0 && (!strcmp (sv.name, "drgtall") || !strcmp (sv.name, "drgbig")) && !(svs.maxclients == 1 && COM_CheckParm ("-cavelab")))
				{
					// The fixture's f2 settings (tests/terrain_karst_macro_fixture.c): all of seeds 1..80 connect with them (15 x 15 x 11 shell),
					// the default scales leave about one seed in six cut off.
					sv_karst_features |= KARST_GLACIER_ATRIUM | (7u << KARST_LAB_TUBE) | (8u << KARST_LAB_HALL) | (6u << KARST_LAB_ENTRY) | (2u << KARST_LAB_EXTRA) |
										 (1u << KARST_LAB_ARRIVAL) | (1u << KARST_LAB_BENDS) | (1u << KARST_LAB_MACRO);
					sv_karst_features &= ~(unsigned)KARST_GLACIER_ROOMS;
				}
				if ((sv_karst_features & KARST_GLACIER_ATRIUM) && svs.maxclients == 1 && COM_CheckParm ("-cavelab"))
				{
					sv_karst_features |= LabFeatures ();
					t->plan = calloc (1, sizeof (*t->plan));
				}
				if (!t->plan && ((sv_karst_features >> KARST_LAB_MACRO) & 7))
					t->plan = calloc (1, sizeof (*t->plan)); // room list and connector graph (dedicated + listen servers)
				Terrain_GenerateKarstGlacier (t, sv_relief, sv_karst_features);
				if (sv_karst_features & KARST_GLACIER_ROOMS)
				{
					if (!Terrain_KarstGlacierRoom (t, sv_karst_features, &sv_room))
						sv_karst_features &= ~KARST_GLACIER_ROOMS; // no site fits: the plan fell back to the classic cave
					Con_Printf ("Karst layout: crew, %s, variant %u at %.0f %.0f %.0f, %d icicle sites\n",
						sv_room.kind == TERRAIN_ROOM_FOUNDRY ? "Bell Foundry" : sv_room.kind == TERRAIN_ROOM_VIADUCT ? "Split Viaduct" : "no room fits (classic)",
						sv_room.variant & 15, sv_room.at[0], sv_room.at[1], sv_room.at[2], sv_room.num_traps);
				}
				else
					Con_Printf ("Karst layout: classic\n");
			}
			else if (sv_karst_version == TERRAIN_KARST_VAULT_VERSION)
			{
				for (int i = 0; i < VAULT_PARAM_COUNT; ++i)
				{
					const float value = sv_vault_cvars[i].value;
					sv_vault[i] = isfinite (value) ? (int)CLAMP (0.0f, value, (float)VAULT_PARAM_MAX) : terrain_vault_defaults[i];
				}
				Con_Printf ("Karst vaults: height %d, arches %d, bridges %d, ice joints %d\n",
					sv_vault[VAULT_HEIGHT], sv_vault[VAULT_ARCHES], sv_vault[VAULT_BRIDGES], sv_vault[VAULT_FRACTURE]);
				Terrain_GenerateKarstVaults (t, sv_relief, sv_karst_features, sv_vault);
			}
			else
				Terrain_GenerateKarstFull (t, sv_relief, sv_karst_features);
		}
		else
			Terrain_GenerateKarstSlices (t, sv_relief);
	}
	else if (sv_karst_version == TERRAIN_KARST_SLICES_VERSION)
		Terrain_GenerateKarstSlices (t, NULL);
	else if (sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION)
		Terrain_GenerateKarstCampaign (t);
	else if (sv_karst_version == TERRAIN_KARST_VERSION)
		Terrain_GenerateKarst (t);
	else
		Terrain_Generate (t);
	const int ice = !sv_karst_version && sv_terrain_arena_floor == INT_MIN && terrain_ice.value ? Terrain_GenerateIce (t) : 0;
	t->walk_normal = CLAMP (0.0f, terrain_slope.value, 1.0f);
	sv_terrain_ice_used = !sv_karst_version && sv_terrain_arena_floor == INT_MIN && terrain_ice.value != 0;
	terrain_active = t;
	++terrain_epoch;
	memset (sv_terrain_next_dig, 0, sizeof (sv_terrain_next_dig));
	memset (sv_terrain_dig_swings, 0, sizeof (sv_terrain_dig_swings));
	memset (sv_terrain_vaults, 0, sizeof (sv_terrain_vaults));
	memset (sv_terrain_escape_budget, 0, sizeof (sv_terrain_escape_budget));
	sv_terrain_num_crawlers = 0;
	nav_ops_seen = -1;
	memset (sv_terrain_step_stats, 0, sizeof (sv_terrain_step_stats));
	sv_terrain_sniff_state = 0;
	sv_terrain_base_hash = Terrain_Hash (t);
	if (t->plan)
		LabSnapshot (t);
	Con_Printf (
		"terrain: seed %u, %dx%dx%d chunks, %d ice features, generate %.1f ms, hash %016llx\n", seed, size[0], size[1], size[2], ice,
		(Sys_DoubleTime () - start) * 1000.0, (unsigned long long)sv_terrain_base_hash);
}

// Called while a map loads, before its entities spawn. Maps named drg* are shells for a cave that
// fills the middle of the map.
void SV_Terrain_NewMap (void)
{
	SV_Director_NewMap ();
	SV_Mission_NewMap ();
	SV_Terrain_Clear ();
	SV_Workshop_Clear ();
	sv_karst_version = 0;
	if ((!strcmp (sv.name, "drgbox") || SV_Mission_KarstMap (sv.name)) && terrain_karst.value && !deathmatch.value)
		sv_karst_version = terrain_karst.value >= 7 ? TERRAIN_KARST_GLACIER_VERSION :
			terrain_karst.value >= 6 ? TERRAIN_KARST_VAULT_VERSION :
			terrain_karst.value >= 5 ? TERRAIN_KARST_FULL_VERSION :
			terrain_karst.value >= 4 ? TERRAIN_KARST_RELIEF_VERSION :
			terrain_karst.value >= 3 ? TERRAIN_KARST_SLICES_VERSION :
			terrain_karst.value >= 2 ? TERRAIN_KARST_CAMPAIGN_VERSION : TERRAIN_KARST_VERSION;
	karst_targets[0] = karst_targets[1] = karst_beacon = 0;
	karst_finished = KARST_IN_PROGRESS;
	karst_dead = 0;
	karst_external = false;
	karst_started = 0;
	karst_result_seconds = karst_result_kills = karst_result_total = 0;
	memset (karst_reported, 0, sizeof (karst_reported));
	SV_Enemies_Clear ();
	SV_Ruins_Clear ();
	sv_terrain_arena_floor = INT_MIN;
	if (strncmp (sv.name, "drg", 3))
		return;
	// The region covers the whole map, so its outer layer (which always stays solid to keep the
	// surface closed) lies behind the map's own walls: digging stops at the map, not at a flat
	// wall in the middle of the cave.
	vec3_t	center;
	int32_t size[3];
	for (int i = 0; i < 3; ++i)
	{
		const float extent = qcvm->worldmodel->maxs[i] - qcvm->worldmodel->mins[i];
		const int	least = i == 2 ? DRG_SIZE_Z : DRG_SIZE_X;
		size[i] = CLAMP (least, (int)ceilf ((extent + 2 * TERRAIN_CELL) / TERRAIN_CHUNK_UNITS), DRG_SIZE_MAX);
		center[i] = (qcvm->worldmodel->mins[i] + qcvm->worldmodel->maxs[i]) * 0.5f;
	}
	// The private lab BSP has headroom for a 20x20x6 region. Preserve the
	// original grid (and hashes) at the old settings, paying for growth only as needed.
	if (svs.maxclients == 1 && COM_CheckParm ("-cavelab") && !strcmp (sv.name, "drgbig"))
	{
		int hall = LabSetting ("lab_gallery", 15), entry = LabSetting ("lab_entry", 12);
		int extra = LabSetting ("lab_extra", 4);
		int growth = q_max (0, hall - 3) + extra * 2 + q_max (0, entry - 3) / 3;
		size[0] = size[1] = q_min (KARST_LAB_CHUNKS, 10 + (growth + 1) / 2);
		size[2] = (hall > 7 || entry > 6 || LabSetting ("lab_arrival", 2) || LabSetting ("lab_macro", 6)) ? 6 : 5;
		// lab_vertical: a cube, as deep as it is wide (5632 units each way), for the close-to-1:1 DRG layout. The glacier layout reads
		// the height alone (half height >= 2400) to switch to stacked rooms and steep spiral connectors, so no wire change is needed.
		if (LabSetting ("lab_vertical", 1) && LabSetting ("lab_macro", 6))
			size[0] = size[1] = q_min (11, q_max (10, 10 + (growth + 1) / 2)), size[2] = 11;
	}
	// drgarena* maps are for tests and pictures: a flat terrain floor at world height 0 instead of a
	// cave, and nothing moved or added at random (tests place what they need: terrain_spawnenemy)
	if (!strncmp (sv.name, "drgarena", 8))
	{
		int32_t origin_z = (int)floorf (center[2] / TERRAIN_CELL + 0.5f) * TERRAIN_CELL - size[2] * TERRAIN_CHUNK_UNITS / 2;
		sv_terrain_arena_floor = -origin_z / TERRAIN_CELL;
		// clients build the arena only for a floor inside the region (as here); otherwise a cave
		if (sv_terrain_arena_floor < 0 || sv_terrain_arena_floor > size[2] * TERRAIN_CHUNK)
			sv_terrain_arena_floor = INT_MIN;
	}
	SV_Terrain_SpawnAt (center, (uint32_t)terrain_seed.value, size);
}

// Grounded step monsters are normally excluded from gravity. If a Karst dig
// removes their support, clear the cached floor so the physics step can settle
// them even while they have no chase goal.
static void KarstReleaseDugFloor (const terrain_op_t *op)
{
	if (!sv_karst_version || op->kind != TERRAIN_OP_DIG || qcvm != &sv.qcvm)
		return;
	vec3_t center;
	for (int axis = 0; axis < 3; ++axis)
		center[axis] = terrain_active->origin[axis] + (float)op->center[axis] * TERRAIN_CELL / TERRAIN_SUB;
	const float reach = (float)op->radius * TERRAIN_CELL / TERRAIN_SUB + TERRAIN_CELL;
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ent = EDICT_NUM (i);
		if (ent->free || ent->v.movetype != MOVETYPE_STEP || ent->v.health <= 0)
			continue;
		const int flags = (int)ent->v.flags;
		if ((flags & (FL_MONSTER | FL_ONGROUND | FL_FLY | FL_SWIM)) != (FL_MONSTER | FL_ONGROUND) || SV_Terrain_IsCrawler (ent))
			continue;
		const float feet = ent->v.origin[2] + ent->v.mins[2];
		if (center[0] < ent->v.origin[0] + ent->v.mins[0] - reach || center[0] > ent->v.origin[0] + ent->v.maxs[0] + reach ||
			center[1] < ent->v.origin[1] + ent->v.mins[1] - reach || center[1] > ent->v.origin[1] + ent->v.maxs[1] + reach ||
			fabsf (center[2] - feet) > reach + 4)
			continue;
		vec3_t down = {ent->v.origin[0], ent->v.origin[1], ent->v.origin[2] - 4};
		const trace_t floor = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, down, MOVE_NORMAL, ent);
		if (floor.fraction == 1)
		{
			ent->v.flags = flags & ~FL_ONGROUND;
			ent->v.groundentity = 0;
		}
	}
}

/*
The one way the terrain changes after generation. The op is quantized here and logged; the
quantized op is what every peer would replay. Radius and position are in Quake units.
*/
// Applies an op of any kind to the region and logs it; every peer replays the log in this order.
int SV_Terrain_PushOp (const terrain_op_t *op)
{
	terrain_t *t = terrain_active;
	if (!t)
		return 0;
	const int changed = Terrain_ApplyOp (t, op);
	if (!changed)
		return 0;
	if (sv_terrain_num_ops == sv_terrain_cap_ops)
	{
		sv_terrain_cap_ops = sv_terrain_cap_ops ? sv_terrain_cap_ops * 2 : 256;
		sv_terrain_ops = (terrain_op_t *)realloc (sv_terrain_ops, sv_terrain_cap_ops * sizeof (*sv_terrain_ops));
	}
	sv_terrain_ops[sv_terrain_num_ops++] = *op;
	KarstReleaseDugFloor (op);
	return changed;
}

int SV_Terrain_Edit (int kind, const float pos[3], float radius)
{
	terrain_t *t = terrain_active;
	if (!t)
		return 0;
	terrain_op_t op;
	memset (&op, 0, sizeof (op));
	op.kind = (uint8_t)kind;
	op.material = TERRAIN_MAT_FILL;
	op.radius = (uint16_t)(CLAMP (8.0f, radius, 512.0f) * TERRAIN_SUB / TERRAIN_CELL);
	for (int i = 0; i < 3; ++i)
		op.center[i] = (int32_t)floorf ((pos[i] - (float)t->origin[i]) * TERRAIN_SUB / TERRAIN_CELL + 0.5f);
	const int changed = SV_Terrain_PushOp (&op);
	if (changed)
		SV_Terrain_IceEdited (&op); // a dig may have cut an island loose
	return changed;
}

/*
Fills a gingerbread disk: radius across its axis, half_thickness along it (Quake units), the axis
given by normal (any length). The platform gun's way of adding to the cave.
*/
int SV_Terrain_Disk (const float pos[3], const float normal[3], float radius, float half_thickness)
{
	terrain_t  *t = terrain_active;
	const float len = t ? sqrtf (DotProduct (normal, normal)) : 0.0f;
	if (!t || len < 1e-3f)
		return 0;
	terrain_op_t op;
	memset (&op, 0, sizeof (op));
	op.kind = TERRAIN_OP_DISK;
	op.material = TERRAIN_MAT_GINGER;
	op.radius = (uint16_t)(CLAMP (8.0f, radius, 512.0f) * TERRAIN_SUB / TERRAIN_CELL);
	op.thickness = (uint8_t)(CLAMP (2.0f, half_thickness, 120.0f) * TERRAIN_SUB / TERRAIN_CELL);
	for (int i = 0; i < 3; ++i)
	{
		op.center[i] = (int32_t)floorf ((pos[i] - (float)t->origin[i]) * TERRAIN_SUB / TERRAIN_CELL + 0.5f);
		op.normal[i] = (int8_t)floorf (normal[i] / len * 127.0f + 0.5f);
	}
	return SV_Terrain_PushOp (&op);
}

int SV_Terrain_OpLog (const terrain_op_t **ops)
{
	*ops = sv_terrain_ops;
	return sv_terrain_num_ops;
}

static uint32_t PlaceRandom (uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

// Finds a spot where a box of this size rests on a walkable part of the cave floor.
static qboolean PlaceFindFloor (uint32_t *rng, const float mins[3], const float maxs[3], const float near[3], float min_dist, float max_dist, float out[3])
{
	const terrain_t *t = terrain_active;
	for (int attempt = 0; attempt < 3000; ++attempt)
	{
		float p[3], end[3];
		for (int a = 0; a < 3; ++a)
		{
			const float extent = (float)(t->size[a] * TERRAIN_CHUNK_UNITS);
			p[a] = (float)t->origin[a] + 64.0f + (float)(PlaceRandom (rng) % 4096) / 4096.0f * (extent - 128.0f);
		}
		const float d[3] = {p[0] - near[0], p[1] - near[1], p[2] - near[2]};
		const float dist = sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (dist < min_dist || dist > max_dist || Terrain_BoxOverlaps (t, p, mins, maxs) || SV_Ruins_BoxOverlaps (p, mins, maxs))
			continue;
		terrain_hit_t hit;
		end[0] = p[0];
		end[1] = p[1];
		end[2] = p[2] - 768.0f;
		if (!Terrain_TraceBox (t, p, mins, maxs, end, &hit) || hit.startsolid || hit.normal[2] < 0.85f)
			continue;
		out[0] = p[0];
		out[1] = p[1];
		out[2] = p[2] - 768.0f * hit.fraction + 1.0f;
		if (Terrain_BoxOverlaps (t, out, mins, maxs) || SV_Ruins_BoxOverlaps (out, mins, maxs))
			continue;
		return true;
	}
	return false;
}

int SV_Terrain_RelaxedSteps (void)
{
	return terrain_active && terrain_monsterstep.value;
}

float SV_Terrain_WalkNormal (void)
{
	return terrain_active ? terrain_active->walk_normal : 0.7f; // the slope cvar applies to the next cave
}

/*
Surface crawler prototype. The edict is an ordinary QuakeC fiend (its think, pain, death and melee
all still run), but its position is owned here: it is glued to the zero surface of the terrain
field, on floors, walls and ceilings alike, and walks at its enemy along that surface, through the
cave by the flow field below. A leap (QuakeC clears FL_ONGROUND and sets a velocity) lets go of the
surface until it lands or a second passes.
*/
static terrain_crawler_t *CrawlerFind (edict_t *ent)
{
	for (int i = 0; i < sv_terrain_num_crawlers; ++i)
		if (sv_terrain_crawlers[i].ent == ent)
			return &sv_terrain_crawlers[i];
	return NULL;
}

// A crawler even while it is airborne (SV_Terrain_IsCrawler is true only while it clings to a surface).
int SV_Terrain_IsCrawlerEnt (edict_t *ent)
{
	return sv_terrain_num_crawlers && CrawlerFind (ent) != NULL;
}

int SV_Terrain_IsCrawler (edict_t *ent)
{
	terrain_crawler_t *c = sv_terrain_num_crawlers ? CrawlerFind (ent) : NULL;
	return c && c->attached;
}

/*
Walking routes for ordinary monsters. terrain.c keeps a grid of cells a body can stand in and how
they join up (no climbs steeper than the monsters' terrain step); here it learns which cells the
map's own brushes fill, follows edits as they are made, and floods a distance field from whatever a
monster is chasing. SV_MoveToGoal asks for a heading from it before trying its stock chase, so the
QuakeC (ai_run and movetogoal) is unchanged. Fields are kept per player and body size, a few at once.
*/
#define WALK_SLOTS 8
static terrain_nav_t walk_nav;
static uint8_t		*walk_bsp_tested; // per walking cell: the map's brushes were asked about it
static unsigned		 walk_nav_epoch;
static int			 walk_nav_ops = -1, walk_nav_version;
// Each chased player has two fields per body size. The near one covers about WALK_NEAR_COST of
// walking around them and is flooded again whenever they reach another cell or the cave changes,
// in the same frame, so the monsters close by react to a new tunnel or platform at once; it costs
// only the cells it covers. The far one covers the whole cave for the monsters beyond that and is
// brought up to date every couple of seconds.
#define WALK_NEAR_COST	   120 // about 1900 units of walking
#define WALK_NEAR_COST_TOP 180 // for the most chased player
#define WALK_FAR_EVERY	   2.0
#define WALK_FAR_EVERY_TOP 1.0
static struct
{
	edict_t			  *goal;
	int				   cls, used_once;
	double			   used;
	int				   asks, demand; // monsters' requests this second, and over the last full second
	double			   demand_since;
	terrain_navfield_t near;
	int				   near_seed, near_version;
	double			   near_built;
	uint16_t		  *far;
	int				   far_seed, far_version;
	double			   far_built;
} walk_fields[WALK_SLOTS];

static double walk_far_frame = -1.0; // server time of the last whole-cave flood: one a frame at most

/*
Priority: a field's demand is how many monster thinks asked for it over the last second, i.e. how
hard that player is being chased. The most wanted field gets the larger near area and the faster
whole-cave refresh, takes the frame's one whole-cave flood first, and fields in demand are never
given up for another target. A player who outruns the pack keeps a fresh field behind them, so the
monsters follow their trail instead of losing them.
*/
// A field's demand, gone once nothing has asked for it for a second (its pack died or gave up).
static int WalkDemand (int i)
{
	const double used = walk_fields[i].used;
	return walk_fields[i].used_once && qcvm->time >= used && qcvm->time < used + 1.0 ? walk_fields[i].demand : 0;
}

static int WalkTopDemand (void)
{
	int top = 0;
	for (int i = 0; i < WALK_SLOTS; ++i)
		top = q_max (top, WalkDemand (i));
	return top;
}

// Fields nothing has asked for in a while give their memory back (a large cave's are megabytes each).
static void WalkFreeIdle (void)
{
	for (int i = 0; i < WALK_SLOTS; ++i)
		if (walk_fields[i].used_once && (qcvm->time < walk_fields[i].used || qcvm->time > walk_fields[i].used + 10.0))
		{
			Terrain_NavFieldFree (&walk_fields[i].near);
			free (walk_fields[i].far);
			walk_fields[i].far = NULL;
			walk_fields[i].used_once = 0;
			walk_fields[i].goal = NULL;
		}
}

// Per monster: where it last got to and when, to notice one that has stopped getting anywhere.
typedef struct
{
	vec3_t anchor; // where it was when it last moved 32 units
	double since, stock_until, last_chase;
	double stuck_since, stuck_last; // the director's reclaim: when the stuck test first fired, and last
	float retreat_yaw;
	qboolean retreat;
} walk_progress_t;
static walk_progress_t *walk_progress;
static int				walk_progress_cap;

static void WalkReset (void)
{
	free (walk_progress);
	walk_progress = NULL;
	walk_far_frame = -1.0;
	free (walk_bsp_tested);
	walk_bsp_tested = NULL;
	walk_progress_cap = 0;
	Terrain_NavFree (&walk_nav);
	walk_nav_ops = -1;
	for (int i = 0; i < WALK_SLOTS; ++i)
	{
		Terrain_NavFieldFree (&walk_fields[i].near);
		free (walk_fields[i].far);
	}
	memset (walk_fields, 0, sizeof (walk_fields)); // qcvm->time restarts with the map, so the stamps go too
}

// Asks the map whether a cell's centre is inside a brush, once per cell; 1 when it is.
static int WalkNavTestCell (int cell)
{
	if (walk_bsp_tested[cell])
		return 0;
	walk_bsp_tested[cell] = 1;
	vec3_t p;
	Terrain_NavCellCenter (&walk_nav, cell, p);
	const int contents = SV_HullPointContents (&qcvm->worldmodel->hulls[0], 0, p);
	if (contents != CONTENTS_SOLID && contents != CONTENTS_SKY && !SV_Ruins_PointSolid (p) && !SV_Kit_PointSolid (p))
		return 0;
	Terrain_NavSetBlocked (&walk_nav, cell, 1);
	return 1;
}

// Brings the walking grid up to date with the terrain and its op log.
static qboolean WalkNavUpdate (void)
{
	const terrain_t *t = terrain_active;
	if (!t)
		return false;
	if (!walk_nav.flags || walk_nav_epoch != terrain_epoch)
	{
		WalkReset ();
		Terrain_NavInit (&walk_nav, t);
		walk_nav_epoch = terrain_epoch;
		// cells inside the map's brushes are closed whatever the field says; only open cells need
		// asking, and a dig that opens more asks about those as it comes (WalkNavTestCell)
		Terrain_NavRefreshAll (&walk_nav, t);
		free (walk_bsp_tested);
		walk_bsp_tested = (uint8_t *)calloc (walk_nav.count, 1);
		int blocked = 0;
		for (int i = 0; i < walk_nav.count; ++i)
			if (walk_nav.flags[i] & TERRAIN_NAV_AIR)
				blocked += WalkNavTestCell (i);
		Terrain_NavRefreshAll (&walk_nav, t);
		walk_nav_ops = sv_terrain_num_ops;
		++walk_nav_version;
		Con_DPrintf ("terrain: walking grid %dx%dx%d, %d cells inside brushes\n", walk_nav.dim[0], walk_nav.dim[1], walk_nav.dim[2], blocked);
	}
	const float climb_setting = sv_karst_version >= TERRAIN_KARST_FULL_VERSION ? karst_ground_climb.value : terrain_monsterclimb.value;
	const int climb = CLAMP (0, (int)climb_setting, TERRAIN_NAV_MAX_CLIMB);
	if (walk_nav.max_climb != climb)
	{
		walk_nav.max_climb = climb;
		++walk_nav_version;
	}
	if (walk_nav_ops != sv_terrain_num_ops)
	{
		for (int i = walk_nav_ops; i < sv_terrain_num_ops; ++i)
		{
			int lo[3], hi[3];
			Terrain_NavOpBox (&walk_nav, t, &sv_terrain_ops[i], lo, hi);
			for (int z = q_max (lo[2], 0); z <= q_min (hi[2], walk_nav.dim[2] - 1); ++z)
				for (int y = q_max (lo[1], 0); y <= q_min (hi[1], walk_nav.dim[1] - 1); ++y)
					for (int x = q_max (lo[0], 0); x <= q_min (hi[0], walk_nav.dim[0] - 1); ++x)
						WalkNavTestCell ((z * walk_nav.dim[1] + y) * walk_nav.dim[0] + x);
			Terrain_NavRefreshOp (&walk_nav, t, &sv_terrain_ops[i]);
		}
		walk_nav_ops = sv_terrain_num_ops;
		++walk_nav_version;
	}
	return true;
}

static int WalkClass (const edict_t *ent)
{
	return ent->v.maxs[0] - ent->v.mins[0] > 40.0f || ent->v.maxs[2] - ent->v.mins[2] > 72.0f;
}

static int WalkStandCell (const edict_t *ent, int cls, int down)
{
	const float feet[3] = {ent->v.origin[0], ent->v.origin[1], ent->v.origin[2] + ent->v.mins[2] + 8.0f};
	return Terrain_NavFindStand (&walk_nav, cls, feet, 1, down);
}

// The distance field toward goal for bodies of this class, or NULL when the goal has no floor.
/*
The field toward goal for bodies of this class that covers cell (the monster's): the near one when
the monster is inside it, else the far one. NULL when there is none yet or the goal has no floor.
*/
static const uint16_t *WalkField (edict_t *goal, int cls, int cell)
{
	WalkFreeIdle ();
	// a target in the air (jetpack, a jump) is chased to the floor under it
	const int seed = WalkStandCell (goal, cls, 8);
	int		  slot = -1;
	for (int i = 0; i < WALK_SLOTS && slot < 0; ++i)
		if (walk_fields[i].goal == goal && walk_fields[i].cls == cls && walk_fields[i].used_once)
			slot = i;
	if (slot < 0)
	{
		if (seed < 0)
			return NULL;
		// an empty slot, else the least wanted (then the one unused longest); a field still in use is
		// not given up
		slot = 0;
		for (int i = 1; i < WALK_SLOTS; ++i)
		{
			const qboolean empty = !walk_fields[i].used_once, slot_empty = !walk_fields[slot].used_once;
			if (slot_empty)
				break;
			if (empty || WalkDemand (i) < WalkDemand (slot) || (WalkDemand (i) == WalkDemand (slot) && walk_fields[i].used < walk_fields[slot].used))
				slot = i;
		}
		if (walk_fields[slot].used_once && qcvm->time >= walk_fields[slot].used && qcvm->time < walk_fields[slot].used + 1.0)
			return NULL;
		__typeof__ (walk_fields[0]) *f = &walk_fields[slot];
		if (!f->near.dist)
			Terrain_NavFieldInit (&walk_nav, &f->near);
		if (!f->far)
			f->far = (uint16_t *)malloc ((size_t)walk_nav.count * sizeof (uint16_t));
		f->goal = goal;
		f->cls = cls;
		f->used_once = 1;
		f->near_seed = f->far_seed = -1;
		f->near_built = f->far_built = -1.0;
		f->asks = f->demand = 0;
		f->demand_since = qcvm->time;
	}
	__typeof__ (walk_fields[0]) *f = &walk_fields[slot];
	f->used = qcvm->time;
	++f->asks;
	if (qcvm->time < f->demand_since || qcvm->time >= f->demand_since + 1.0)
	{
		f->demand = f->asks;
		f->asks = 0;
		f->demand_since = qcvm->time;
	}
	const qboolean top = f->demand > 0 && f->demand >= WalkTopDemand ();
	if (seed >= 0)
	{
		// near: redone the frame anything it depends on changes
		if ((seed != f->near_seed || f->near_version != walk_nav_version) && f->near_built != qcvm->time)
		{
			Terrain_NavFloodNear (&walk_nav, cls, &seed, 1, &f->near, top ? WALK_NEAR_COST_TOP : WALK_NEAR_COST);
			f->near_seed = seed;
			f->near_version = walk_nav_version;
			f->near_built = qcvm->time;
		}
		// far: the whole cave, every couple of seconds at most
		// far: the whole cave, every second or two, one such flood a frame, the most chased first
		// (a field never built yet goes first of all: until then its monsters have nothing)
		const qboolean far_stale = f->far_seed < 0 || seed != f->far_seed || f->far_version != walk_nav_version;
		const double   every = top ? WALK_FAR_EVERY_TOP : WALK_FAR_EVERY;
		const qboolean frame_free = walk_far_frame != qcvm->time || f->far_built < 0.0;
		if (far_stale && frame_free && (f->far_built < 0.0 || qcvm->time < f->far_built || qcvm->time >= f->far_built + every))
		{
			walk_far_frame = qcvm->time;
			Terrain_NavFlood (&walk_nav, cls, &seed, 1, f->far);
			f->far_seed = seed;
			f->far_version = walk_nav_version;
			f->far_built = qcvm->time;
		}
	}
	if (cell >= 0 && f->near_seed >= 0 && f->near.dist[cell] != TERRAIN_NAV_FAR)
		return f->near.dist;
	return f->far_seed >= 0 ? f->far : NULL;
}

static int WalkSteps (edict_t *ent, edict_t *goal)
{
	if (!WalkNavUpdate () || goal == qcvm->edicts || goal->free)
		return -1;
	const int		cls = WalkClass (ent);
	const int		cell = WalkStandCell (ent, cls, 2);
	const uint16_t *dist = WalkField (goal, cls, cell);
	if (cell < 0)
		return -2; // not standing anywhere the grid knows
	return dist && dist[cell] != TERRAIN_NAV_FAR ? dist[cell] : -1;
}

// Turns toward yaw and steps, but keeps the turn only when a step that way is possible: turning
// toward one heading and then another in the same think would leave the monster facing neither.
static qboolean WalkTry (edict_t *ent, float yaw, float dist)
{
	const float angle = ent->v.angles[YAW], ideal = ent->v.ideal_yaw;
	if (SV_StepDirection (ent, anglemod (yaw), dist))
		return true;
	ent->v.angles[YAW] = angle; // a refused heading leaves the monster facing as it was
	ent->v.ideal_yaw = ideal;
	return false;
}

// True when the way ahead is clear and there is no floor within a step of the feet: the monster is
// at a ledge, not held back by something in its way.
static qboolean WalkAtLip (edict_t *ent, float yaw)
{
	vec3_t		ahead, below;
	const float reach = (ent->v.maxs[0] - ent->v.mins[0]) * 0.5f + 16.0f;
	ahead[0] = ent->v.origin[0] + cosf (yaw * M_PI / 180.0f) * reach;
	ahead[1] = ent->v.origin[1] + sinf (yaw * M_PI / 180.0f) * reach;
	ahead[2] = ent->v.origin[2];
	trace_t way = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, ahead, MOVE_NORMAL, ent);
	if (way.startsolid || way.allsolid || way.fraction < 1.0f)
		return false;
	VectorCopy (ahead, below);
	below[2] -= 42.0f; // the deepest step SV_movestep takes on terrain
	trace_t floor = SV_Move (ahead, ent->v.mins, ent->v.maxs, below, MOVE_NOMONSTERS, ent);
	return !floor.startsolid && floor.fraction == 1.0f;
}

/*
Called by SV_MoveToGoal for a monster on the ground. Steps the monster along its route toward goal
and returns true; returns false when the stock chase should decide (no terrain, a flyer or crawler,
a target that is not a player, no route, or the target close by).
*/
void PF_changeyaw (void);
extern cvar_t sv_gravity;

// A monster whose box ended up inside the terrain (a fill, an explosion's dig next to it, a bad
// landing) can take no step at all. Push it out along the field's gradient, a little at a time.
static float CrawlerGradient (const terrain_t *t, const float p[3], float g[3]);

// Something solid came or went outside the op log (a building): the walking grid and the crawlers'
// flow field are built again when next asked.
void SV_Terrain_InvalidateNav (void)
{
	WalkReset ();
	nav_ops_seen = -1;
}

int SV_Terrain_BoxInBrushes (const float origin[3], const float mins[3], const float maxs[3])
{
	for (int k = 0; k < 9; ++k)
	{
		vec3_t p;
		for (int a = 0; a < 3; ++a)
			p[a] = origin[a] + (k == 8 ? (mins[a] + maxs[a]) * 0.5f : ((k >> a) & 1) ? maxs[a] - 1.0f : mins[a] + 1.0f);
		if (SV_HullPointContents (&qcvm->worldmodel->hulls[0], 0, p) == CONTENTS_SOLID)
			return 1;
	}
	return 0;
}

static void WalkUnstick (edict_t *ent)
{
	const terrain_t *t = terrain_active;
	for (int i = 0; i < 4 && Terrain_BoxOverlaps (t, ent->v.origin, ent->v.mins, ent->v.maxs); ++i)
	{
		float centre[3], g[3];
		for (int a = 0; a < 3; ++a)
			centre[a] = ent->v.origin[a] + (ent->v.mins[a] + ent->v.maxs[a]) * 0.5f;
		if (CrawlerGradient (t, centre, g) < 0.05f)
			break;
		vec3_t to;
		VectorMA (ent->v.origin, 4.0f, g, to);
		if (SV_Terrain_BoxInBrushes (to, ent->v.mins, ent->v.maxs))
			break; // out of the cave but into the map: stay put
		VectorCopy (to, ent->v.origin);
	}
	SV_LinkEdict (ent, false);
}

// Jumps from the foot of a ledge onto it, the way a drop goes off one: just enough to clear the lip.
static void WalkLeap (edict_t *ent, int target, float yaw_deg)
{
	vec3_t top;
	Terrain_NavCellCenter (&walk_nav, target, top);
	const float rise = q_max (top[2] - TERRAIN_NAV_CELL * 0.5f - (ent->v.origin[2] + ent->v.mins[2]), 16.0f) + 24.0f;
	const float g = q_max (sv_gravity.value, 100.0f), up = sqrtf (2.0f * g * rise);
	const float yaw = yaw_deg * M_PI / 180.0f;
	ent->v.velocity[0] = cosf (yaw) * 110.0f;
	ent->v.velocity[1] = sinf (yaw) * 110.0f;
	ent->v.velocity[2] = up;
	ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
	ent->v.groundentity = 0;
}

// Turns toward yaw and reports whether it already faces it closely enough to jump or drop.
static qboolean WalkFace (edict_t *ent, float yaw)
{
	ent->v.ideal_yaw = anglemod (yaw);
	PF_changeyaw ();
	return fabsf (anglemod (ent->v.angles[YAW] - ent->v.ideal_yaw + 180.0f) - 180.0f) < 30.0f;
}

float SV_Terrain_MonsterFloorNormal (void)
{
	return sv_karst_version >= TERRAIN_KARST_FULL_VERSION ? CLAMP (0.0f, karst_ground_normal.value, 1.0f) : 0.0f;
}

static qboolean WalkBackOut (edict_t *ent, float distance)
{
	const float yaw = ent->v.angles[YAW];
	return WalkTry (ent, yaw + 180.0f, distance) ||
		WalkTry (ent, yaw + 130.0f, distance) || WalkTry (ent, yaw - 130.0f, distance);
}

int SV_Terrain_MoveToGoal (edict_t *ent, edict_t *goal, float dist)
{
	if (!terrain_active || !terrain_pathfind.value || ((int)ent->v.flags & (FL_FLY | FL_SWIM)) || SV_Terrain_IsCrawler (ent))
		return false;
	// players only: monsters fighting each other are usually close, and a field per monster would
	// churn the few kept
	if (goal == qcvm->edicts || goal->free || !((int)goal->v.flags & FL_CLIENT) || !WalkNavUpdate ())
		return false;
	WalkUnstick (ent);
	const int		cls = WalkClass (ent);
	const int		cell = WalkStandCell (ent, cls, 2);
	const uint16_t *field = cell >= 0 ? WalkField (goal, cls, cell) : NULL;
	if (cell < 0 || !field || field[cell] == TERRAIN_NAV_FAR || field[cell] <= 3)
		return false;

	// A monster that has not got closer in a few seconds is stuck on something the grid cannot see
	// (another monster, a step the slope rules refuse): give it a second of the stock chase, whose
	// random turns usually shake it loose.
	const int num = NUM_FOR_EDICT (ent);
	if (num >= walk_progress_cap)
	{
		const int cap = q_max (num + 1, qcvm->num_edicts);
		walk_progress = (walk_progress_t *)realloc (walk_progress, cap * sizeof (*walk_progress));
		memset (walk_progress + walk_progress_cap, 0, (cap - walk_progress_cap) * sizeof (*walk_progress));
		walk_progress_cap = cap;
	}
	walk_progress_t *wp = &walk_progress[num];
	// stuck means not getting anywhere itself: it has stayed within 32 units of one spot for three
	// seconds (a player outrunning it is not that)
	vec3_t			 moved;
	VectorSubtract (ent->v.origin, wp->anchor, moved);
	// (time spent standing to fire, not chasing, does not count)
	const qboolean gap = qcvm->time < wp->last_chase || qcvm->time > wp->last_chase + 0.5;
	wp->last_chase = qcvm->time;
	if (gap || qcvm->time < wp->since || !wp->since || DotProduct (moved, moved) > 32.0f * 32.0f)
	{
		VectorCopy (ent->v.origin, wp->anchor);
		wp->since = qcvm->time;
	}
	if (qcvm->time < wp->stock_until)
	{
		if (wp->retreat && WalkTry (ent, wp->retreat_yaw, dist))
			return true;
		wp->retreat = false;
		return false;
	}
	if (qcvm->time > wp->since + 3.0)
	{
		if (!wp->stuck_since || qcvm->time > wp->stuck_last + 6.0)
			wp->stuck_since = qcvm->time - 3.0;
		wp->stuck_last = qcvm->time;
		wp->stock_until = qcvm->time + 1.0;
		wp->since = qcvm->time + 1.0;
		wp->retreat = sv_karst_version >= TERRAIN_KARST_FULL_VERSION && WalkBackOut (ent, dist);
		wp->retreat_yaw = ent->v.ideal_yaw;
		return wp->retreat;
	}

	// look a few cells down the route; aiming past the next cell cuts the grid's corners. Not past a
	// ledge, up or down: that is taken square on.
	int route[4], n = 0;
	for (int c = cell, next; n < 4 && (next = Terrain_NavNext (&walk_nav, cls, field, c)) >= 0; c = next)
	{
		route[n++] = next;
		if (Terrain_NavIsDrop (&walk_nav, c, next) || Terrain_NavIsClimb (&walk_nav, c, next))
			break;
	}
	if (!n)
		return false;
	float yaws[2];
	for (int k = 0; k < 2; ++k)
	{
		vec3_t p;
		Terrain_NavCellCenter (&walk_nav, route[k ? 0 : n - 1], p);
		yaws[k] = atan2f (p[1] - ent->v.origin[1], p[0] - ent->v.origin[0]) * 180.0f / M_PI;
	}
	if (WalkTry (ent, yaws[0], dist) || (n > 1 && WalkTry (ent, yaws[1], dist)))
		return true;
	if (Terrain_NavIsDrop (&walk_nav, cell, route[0]) && WalkAtLip (ent, yaws[1]))
	{
		// At the lip, where a step is refused for walking off an edge: once it faces the drop, it
		// steps off and falls as ordinary step physics, just fast enough to clear the lip and land
		// in the next cell.
		if (WalkFace (ent, yaws[1]))
		{
			vec3_t		landing;
			const float yaw = yaws[1] * M_PI / 180.0f;
			Terrain_NavCellCenter (&walk_nav, route[0], landing);
			const float fall = q_max (ent->v.origin[2] + ent->v.mins[2] - (landing[2] - TERRAIN_NAV_CELL * 0.5f), 16.0f);
			const float airtime = sqrtf (2.0f * fall / q_max (sv_gravity.value, 100.0f));
			const float speed = CLAMP (60.0f, 48.0f / airtime, 160.0f);
			ent->v.velocity[0] = cosf (yaw) * speed;
			ent->v.velocity[1] = sinf (yaw) * speed;
			ent->v.velocity[2] = 0;
			ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
			ent->v.groundentity = 0;
		}
		return true;
	}
	if (Terrain_NavIsClimb (&walk_nav, cell, route[0]))
	{
		// At the foot of a ledge on the route: once it faces it, it jumps up.
		if (WalkFace (ent, yaws[1]))
			WalkLeap (ent, route[0], yaws[1]);
		return true;
	}
	static const float around[4] = {45, -45, 90, -90};
	for (int k = 0; k < 4; ++k)
		if (WalkTry (ent, yaws[1] + around[k], dist))
			return true;
	return false; // boxed in: the stock chase shuffles it loose
}

/*
Flow field for the crawlers: a coarse grid over the region, each open cell holding its walking
distance (through open cells) to the nearest living player. Stepping to the neighbour with the
smallest number is the way through the cave, whatever shape digging has left it in. The open-cell
mask follows each edit, near it only; the distances are redone four times a second, a slice of the cave a frame.
*/
#define NAV_CELL 32.0f
#define NAV_FAR	 0xffff
static uint8_t	*nav_air;
static uint16_t *nav_dist;  // the finished field the crawlers follow
static uint16_t *nav_work;  // the next one, filled over several frames, then swapped in
static int		*nav_queue;
static int		 nav_dim[3];
static double	 nav_dist_time;
#define NAV_FLOOD_CELLS 30000		  // cells a frame may take from the flood's queue (about a millisecond)
// The cells each field has set, so the next flood wipes those and not the whole cave.
typedef struct
{
	int *cells, num, cap;
} nav_touched_t;
static nav_touched_t nav_dist_set, nav_work_set;
static int			 nav_phase; // 0 idle, 1 starting, 2 flooding
static int nav_head, nav_tail, nav_pushes, nav_reached;

static int NavIndex (const terrain_t *t, const float p[3])
{
	int c[3];
	for (int a = 0; a < 3; ++a)
	{
		c[a] = (int)floorf ((p[a] - (float)t->origin[a]) / NAV_CELL);
		if (c[a] < 0 || c[a] >= nav_dim[a])
			return -1;
	}
	return (c[2] * nav_dim[1] + c[1]) * nav_dim[0] + c[0];
}

double sv_terrain_nav_spent; // ms spent on the crawlers' path field since it was last read (telemetry)
static void NavUpdateField (const terrain_t *t);
static void NavUpdate (const terrain_t *t)
{
	static double frame;
	if (nav_ops_seen >= 0 && frame == qcvm->time)
		return; // every crawler asks; a frame does one slice
	frame = qcvm->time;
	const double began = Sys_DoubleTime ();
	NavUpdateField (t);
	sv_terrain_nav_spent += (Sys_DoubleTime () - began) * 1000.0;
}
static void NavSet (int cell, uint16_t dist)
{
	if (nav_work[cell] == NAV_FAR)
	{
		if (nav_work_set.num == nav_work_set.cap)
		{
			nav_work_set.cap = q_max (65536, nav_work_set.cap * 2);
			nav_work_set.cells = (int *)realloc (nav_work_set.cells, nav_work_set.cap * sizeof (int));
		}
		nav_work_set.cells[nav_work_set.num++] = cell;
	}
	nav_work[cell] = dist;
}

// 0 closed, 1 open air, 2 air a crawler's body can be in while its feet are on the surface
static uint8_t NavAirCell (const terrain_t *t, int x, int y, int z, int i)
{
	const float p[3] = {
		(float)t->origin[0] + ((float)x + 0.5f) * NAV_CELL, (float)t->origin[1] + ((float)y + 0.5f) * NAV_CELL,
		(float)t->origin[2] + ((float)z + 0.5f) * NAV_CELL};
	const float d = Terrain_SampleWorld (t, p);
	const int	blocked = walk_nav.flags && (walk_nav.flags[i] & TERRAIN_NAV_BLOCKED);
	return d <= 6.0f || blocked ? 0 : d < 50.0f ? 2 : 1;
}

static void NavUpdateField (const terrain_t *t)
{
	int dim[3];
	for (int a = 0; a < 3; ++a)
		dim[a] = (int)((float)(t->size[a] * TERRAIN_CHUNK_UNITS) / NAV_CELL);
	const int count = dim[0] * dim[1] * dim[2];
	if (!nav_air || dim[0] != nav_dim[0] || dim[1] != nav_dim[1] || dim[2] != nav_dim[2])
	{
		free (nav_air);
		free (nav_dist);
		free (nav_work);
		free (nav_queue);
		nav_air = (uint8_t *)malloc (count);
		nav_dist = (uint16_t *)malloc (count * sizeof (uint16_t));
		nav_work = (uint16_t *)malloc (count * sizeof (uint16_t));
		nav_queue = (int *)malloc (count * sizeof (int));
		memcpy (nav_dim, dim, sizeof (dim));
		nav_ops_seen = -1;
	}
	if (nav_ops_seen < 0 || nav_ops_seen > sv_terrain_num_ops)
	{
		WalkNavUpdate (); // for the map's own solid cells
		int i = 0;
		nav_stats[0] = 0;
		for (int z = 0; z < dim[2]; ++z)
			for (int y = 0; y < dim[1]; ++y)
				for (int x = 0; x < dim[0]; ++x, ++i)
				{
					nav_air[i] = NavAirCell (t, x, y, z, i);
					nav_stats[0] += nav_air[i] == 2;
				}
		memset (nav_dist, 0xff, count * sizeof (uint16_t));
		memset (nav_work, 0xff, count * sizeof (uint16_t));
		nav_dist_set.num = nav_work_set.num = 0;
		nav_ops_seen = sv_terrain_num_ops;
		nav_phase = 0;
		nav_dist_time = -1.0;
	}
	else if (nav_ops_seen != sv_terrain_num_ops)
	{
		// only the cells an edit can have changed: the whole grid took 0.3 s in a macro cave
		WalkNavUpdate ();
		for (; nav_ops_seen < sv_terrain_num_ops; ++nav_ops_seen)
		{
			int lo[3], hi[3];
			Terrain_NavOpBox (&walk_nav, t, &sv_terrain_ops[nav_ops_seen], lo, hi);
			for (int z = q_max (lo[2] - 1, 0); z <= q_min (hi[2] + 1, dim[2] - 1); ++z)
				for (int y = q_max (lo[1] - 1, 0); y <= q_min (hi[1] + 1, dim[1] - 1); ++y)
					for (int x = q_max (lo[0] - 1, 0); x <= q_min (hi[0] + 1, dim[0] - 1); ++x)
					{
						const int i = (z * dim[1] + y) * dim[0] + x;
						nav_stats[0] -= nav_air[i] == 2;
						nav_air[i] = NavAirCell (t, x, y, z, i);
						nav_stats[0] += nav_air[i] == 2;
					}
		}
	}
	if (!nav_phase)
	{
		if (nav_dist_time >= 0.0 && qcvm->time < nav_dist_time + 0.25 && qcvm->time >= nav_dist_time)
			return;
		nav_dist_time = qcvm->time;
		nav_phase = 1;
		nav_ms = 0.0f;
	}
	const double began = Sys_DoubleTime ();
	const int	 surface = terrain_crawler_nav.value >= 2;
	if (nav_phase == 1)
	{
		for (int i = 0; i < nav_work_set.num; ++i)
			nav_work[nav_work_set.cells[i]] = NAV_FAR;
		nav_work_set.num = 0;
		nav_head = nav_tail = nav_reached = 0;
		nav_stats[1] = 0;
	}
	int head = nav_head, tail = nav_tail;
	for (int i = 1; i <= svs.maxclients && nav_phase == 1; ++i)
	{
		edict_t *pl = EDICT_NUM (i);
		if (!svs.clients[i - 1].active || pl->v.health <= 0)
			continue;
		const int cell = NavIndex (t, pl->v.origin);
		if (cell < 0)
			continue;
		if (!surface)
		{
			if (nav_work[cell] == NAV_FAR)
			{
				NavSet (cell, 0); // seeded even when the cell reads solid: the player is in it
				nav_queue[tail++] = cell;
			}
			continue;
		}
		// Surface field: the goal is every surface cell near the player, nearest first, so a
		// player in mid air or mid floor still pulls crawlers to the closest footing around them.
		const int px = cell % dim[0], py = (cell / dim[0]) % dim[1], pz = cell / (dim[0] * dim[1]);
		int		  found = 0;
		for (int r = 0; r <= 24 && found < 2; ++r) // two rings past the first hit, then stop
		{
			for (int z = pz - r; z <= pz + r; ++z)
				for (int y = py - r; y <= py + r; ++y)
					for (int x = px - r; x <= px + r; x += r && abs (y - py) != r && abs (z - pz) != r ? 2 * r : 1) // only the cube's shell
					{
						if (x < 0 || y < 0 || z < 0 || x >= dim[0] || y >= dim[1] || z >= dim[2])
							continue;
						const int c = (z * dim[1] + y) * dim[0] + x;
						if (nav_air[c] != 2 || nav_work[c] <= r)
							continue;
						if (nav_work[c] == NAV_FAR)
							++nav_stats[1];
						NavSet (c, (uint16_t)r);
						nav_queue[tail++] = c;
						found = q_max (found, 1);
					}
			if (found)
				++found;
		}
	}
	const int plane = dim[0] * dim[1];
	const int step[18] = {1,		  -1,		  dim[0],		  -dim[0],		  plane,		  -plane,		  1 + dim[0],	  1 - dim[0],	  -1 + dim[0],
						  -1 - dim[0], 1 + plane, 1 - plane,	  -1 + plane,	  -1 - plane,	  dim[0] + plane, dim[0] - plane, -dim[0] + plane, -dim[0] - plane};
	const int off[18][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},  {0, -1, 0}, {0, 0, 1},	{0, 0, -1}, {1, 1, 0}, {1, -1, 0}, {-1, 1, 0},
							{-1, -1, 0}, {1, 0, 1}, {1, 0, -1}, {-1, 0, 1}, {-1, 0, -1}, {0, 1, 1},	 {0, 1, -1}, {0, -1, 1}, {0, -1, -1}};
	const int nbrs = surface ? 18 : 6;
	const int cap = count * 4; // the queue is a ring: a cell can be queued again when a shorter way is found
	if (nav_phase == 1)
		nav_pushes = tail;
	nav_phase = 2;
	int budget = NAV_FLOOD_CELLS;
	while (head != tail && nav_pushes < cap && budget-- > 0)
	{
		const int cell = nav_queue[head];
		head = (head + 1) % count;
		const int x = cell % dim[0], y = (cell / dim[0]) % dim[1], z = cell / plane;
		const int d = nav_work[cell] + 1;
		if (d >= NAV_FAR)
			continue;
		++nav_reached;
		for (int n = 0; n < nbrs; ++n)
		{
			const int nx = x + off[n][0], ny = y + off[n][1], nz = z + off[n][2];
			if (nx < 0 || ny < 0 || nz < 0 || nx >= dim[0] || ny >= dim[1] || nz >= dim[2])
				continue;
			const int next = cell + step[n];
			if ((surface ? nav_air[next] != 2 : !nav_air[next]) || nav_work[next] <= d)
				continue;
			if ((tail + 1) % count == head)
				break;
			NavSet (next, (uint16_t)d);
			nav_queue[tail] = next;
			tail = (tail + 1) % count;
			++nav_pushes;
		}
	}
	nav_head = head;
	nav_tail = tail;
	nav_ms += (float)((Sys_DoubleTime () - began) * 1000.0);
	if (head != tail && nav_pushes < cap)
		return; // goes on next frame
	uint16_t *const done = nav_work;
	nav_work = nav_dist;
	nav_dist = done;
	const nav_touched_t done_set = nav_work_set;
	nav_work_set = nav_dist_set;
	nav_dist_set = done_set;
	nav_stats[2] = nav_reached;
	nav_phase = 0;
}

// Downhill direction of the field at p, along the surface whose normal is given: every reached
// neighbour cell pulls or pushes by how much nearer or farther it is, counting only the part of
// its offset that lies in the surface. False when p is cut off or the field is flat here.
static qboolean NavDirection (const terrain_t *t, const float p[3], const float normal[3], float dir[3], int *cells_away)
{
	int	  base[3], best = NAV_FAR, ds[27], n = 0, sum = 0, got = 0;
	float offs[27][3];
	for (int a = 0; a < 3; ++a)
		base[a] = (int)floorf ((p[a] - (float)t->origin[a]) / NAV_CELL);
	for (int dz = -1; dz <= 1; ++dz)
		for (int dy = -1; dy <= 1; ++dy)
			for (int dx = -1; dx <= 1; ++dx, ++n)
			{
				const int x = base[0] + dx, y = base[1] + dy, z = base[2] + dz;
				ds[n] = NAV_FAR;
				if (x < 0 || y < 0 || z < 0 || x >= nav_dim[0] || y >= nav_dim[1] || z >= nav_dim[2])
					continue;
				ds[n] = nav_dist[(z * nav_dim[1] + y) * nav_dim[0] + x];
				if (ds[n] == NAV_FAR)
					continue;
				offs[n][0] = (float)t->origin[0] + ((float)x + 0.5f) * NAV_CELL - p[0];
				offs[n][1] = (float)t->origin[1] + ((float)y + 0.5f) * NAV_CELL - p[1];
				offs[n][2] = (float)t->origin[2] + ((float)z + 0.5f) * NAV_CELL - p[2];
				best = q_min (best, ds[n]);
				sum += ds[n];
				++got;
			}
	if (!got)
		return false;
	const float here = ds[13] != NAV_FAR ? (float)ds[13] : (float)sum / (float)got;
	dir[0] = dir[1] = dir[2] = 0;
	for (n = 0; n < 27; ++n)
	{
		if (ds[n] == NAV_FAR || n == 13)
			continue;
		float tan[3];
		VectorMA (offs[n], -DotProduct (offs[n], normal), normal, tan);
		const float len = sqrtf (DotProduct (offs[n], offs[n])) + 0.01f;
		VectorMA (dir, (here - (float)ds[n]) / len, tan, dir);
	}
	*cells_away = best;
	const float len = sqrtf (DotProduct (dir, dir));
	if (len < 0.05f)
		return false;
	VectorScale (dir, 48.0f / len, dir);
	return true;
}

int SV_Terrain_AirRoute (const float p[3], float dir[3])
{
	const terrain_t *t = terrain_active;
	int				 cells = 0;
	const float		 none[3] = {0, 0, 0}; // no surface to keep to: a flyer's route is through the air
	if (!t)
		return 0;
	NavUpdate (t);
	return NavDirection (t, p, none, dir, &cells) && cells > 1;
}

static float CrawlerGradient (const terrain_t *t, const float p[3], float g[3])
{
	const float h = 8.0f;
	for (int a = 0; a < 3; ++a)
	{
		float hi[3] = {p[0], p[1], p[2]}, lo[3] = {p[0], p[1], p[2]};
		hi[a] += h;
		lo[a] -= h;
		g[a] = Terrain_SampleWorld (t, hi) - Terrain_SampleWorld (t, lo);
	}
	const float len = sqrtf (DotProduct (g, g));
	if (len > 1e-4f)
		VectorScale (g, 1.0f / len, g);
	return len;
}

// Pulls p onto the surface; false when the field is flat here (too far from any surface).
static qboolean CrawlerProject (const terrain_t *t, float p[3], float normal[3])
{
	for (int i = 0; i < 4; ++i)
	{
		float g[3];
		if (CrawlerGradient (t, p, g) < 0.05f)
			return false;
		const float d = Terrain_SampleWorld (t, p);
		VectorMA (p, -d, g, p);
	}
	return CrawlerGradient (t, p, normal) >= 0.05f;
}

static void CrawlerPose (terrain_crawler_t *c, const float feet[3])
{
	edict_t *ent = c->ent;
	float	*n = c->normal, *f = c->forward;
	// forward stays in the surface
	VectorMA (f, -DotProduct (f, n), n, f);
	if (VectorNormalize (f) < 0.01f)
	{
		const float any[3] = {n[2], n[0], n[1]};
		CrossProduct (n, any, f);
		VectorNormalize (f);
	}
	VectorMA (feet, c->feet, n, ent->v.origin);
	// model angles: positive pitch looks up; roll brings the model's up onto the surface normal
	const float yaw = atan2f (f[1], f[0]), pitch = atan2f (f[2], sqrtf (f[0] * f[0] + f[1] * f[1]));
	vec3_t		view = {-pitch * 180.0f / M_PI, yaw * 180.0f / M_PI, 0}, fw, right0, up0;
	AngleVectors (view, fw, right0, up0);
	ent->v.angles[0] = pitch * 180.0f / M_PI;
	ent->v.angles[1] = yaw * 180.0f / M_PI;
	ent->v.angles[2] = atan2f (DotProduct (n, right0), DotProduct (n, up0)) * 180.0f / M_PI;
	ent->v.ideal_yaw = ent->v.angles[1];
	// the hit box follows the body, which hangs off the surface along the normal
	for (int a = 0; c->sized && a < 3; ++a)
	{
		const float centre = (c->height * 0.5f - c->feet) * n[a];
		const float half = a == 2 ? q_max (c->height * 0.42f, c->half_width) : c->half_width;
		ent->v.mins[a] = centre - half;
		ent->v.maxs[a] = centre + half;
		ent->v.size[a] = half * 2.0f;
	}
	eval_t *scale = GetEdictFieldValue (ent, qcvm->extfields.scale);
	if (scale && c->scale != 1.0f)
		scale->_float = c->scale;
	ent->v.flags = (int)ent->v.flags | FL_ONGROUND;
	ent->v.groundentity = EDICT_TO_PROG (qcvm->edicts);
	ent->v.velocity[0] = ent->v.velocity[1] = ent->v.velocity[2] = 0;
	SV_LinkEdict (ent, true);
}

/*
Whether a crawler may move its feet from feet to next (on a surface with normal n). The body must
stay out of the map's brushes, and must not push into another monster or a player: a move that
brings two bodies closer than they are wide is refused, one that separates them is allowed, so a
pile can always untangle.
*/
static qboolean CrawlerRoom (const terrain_crawler_t *c, const float feet[3], const float next[3], const float n[3])
{
	float body[3], was[3];
	VectorMA (next, c->height * 0.5f, n, body);
	VectorMA (feet, c->height * 0.5f, c->normal, was);
	const int contents = SV_PointContents (body);
	if (contents == CONTENTS_SOLID || contents == CONTENTS_SKY)
		return false;
	for (int e = 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *other = EDICT_NUM (e);
		if (other == c->ent || other->free || other->v.solid == SOLID_NOT || other->v.health <= 0 || !((int)other->v.flags & (FL_MONSTER | FL_CLIENT)))
			continue;
		float centre[3], d_new[3], d_old[3];
		for (int a = 0; a < 3; ++a)
			centre[a] = other->v.origin[a] + (other->v.mins[a] + other->v.maxs[a]) * 0.5f;
		VectorSubtract (body, centre, d_new);
		VectorSubtract (was, centre, d_old);
		const float room = c->half_width + q_max (other->v.maxs[0] - other->v.mins[0], other->v.maxs[2] - other->v.mins[2]) * 0.35f;
		const float near2 = DotProduct (d_new, d_new);
		if (near2 < room * room && near2 < DotProduct (d_old, d_old))
			return false; // closing on a player stops at arm's length, which is within its melee reach
	}
	return true;
}

int SV_Terrain_CrawlerFrame (edict_t *ent)
{
	const terrain_t *t = terrain_active;
	if (!t || !sv_terrain_num_crawlers)
		return 0;
	terrain_crawler_t *c = CrawlerFind (ent);
	if (!c)
		return 0;
	if (ent->free || (ent->v.health <= 0 && c->sized))
	{
		// dead: let go of the wall and fall like any corpse
		ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
		ent->v.angles[0] = ent->v.angles[2] = 0;
		*c = sv_terrain_crawlers[--sv_terrain_num_crawlers];
		return 0;
	}
	if (!c->sized && ent->v.takedamage && ent->v.maxs[2] - ent->v.mins[2] > 1.0f)
	{
		// QuakeC has finished its (possibly delayed) start: take the box it chose
		c->feet = -ent->v.mins[2] * c->scale;
		c->half_width = ent->v.maxs[0] * c->scale;
		c->height = (ent->v.maxs[2] - ent->v.mins[2]) * c->scale;
		c->sized = 1;
		if (c->want_health > 0)
			ent->v.health = ent->v.max_health = c->want_health;
	}
	float feet[3];
	if (!c->attached)
	{
		const float speed2 = DotProduct (ent->v.velocity, ent->v.velocity);
		const qboolean landed = ((int)ent->v.flags & FL_ONGROUND) != 0;
		if (!landed && speed2 > 60.0f * 60.0f && qcvm->time - c->air_since < 1.0)
			return 0; // still in the air: ordinary monster physics
		VectorCopy (ent->v.origin, feet);
		float n[3];
		if (!CrawlerProject (t, feet, n))
			return 0;
		VectorCopy (n, c->normal);
		c->attached = 1;
		if (!landed)
		{
			// the leap never reached a floor, so QuakeC is still waiting for its touch
			eval_t *run = GetEdictFieldValue (ent, ED_FindFieldOffset ("th_run"));
			ent->v.touch = 0;
			if (run && run->function)
			{
				ent->v.think = run->function;
				ent->v.nextthink = qcvm->time + 0.1;
			}
		}
		CrawlerPose (c, feet);
		return 1;
	}
	if (!((int)ent->v.flags & FL_ONGROUND) && DotProduct (ent->v.velocity, ent->v.velocity) > 100.0f * 100.0f)
	{
		c->attached = 0; // QuakeC started a leap
		c->air_since = qcvm->time;
		ent->v.angles[0] = ent->v.angles[2] = 0;
		VectorCopy (ent->v.origin, feet);
		ent->v.mins[0] = ent->v.mins[1] = -c->half_width;
		ent->v.mins[2] = -c->feet;
		ent->v.maxs[0] = ent->v.maxs[1] = c->half_width;
		ent->v.maxs[2] = c->height - c->feet;
		VectorSubtract (ent->v.maxs, ent->v.mins, ent->v.size);
		return 0;
	}
	VectorMA (ent->v.origin, -c->feet, c->normal, feet);
	edict_t *enemy = PROG_TO_EDICT (ent->v.enemy);
	if (enemy == qcvm->edicts && qcvm->time > 2.0 && ent->v.takedamage)
	{
		// A swarm does not wait to see you: wake for the nearest living player in range.
		dfunction_t *found = ED_FindFunction ("FoundTarget");
		float		 best = terrain_crawler_sense.value;
		edict_t		*pick = NULL;
		for (int i = 1; i <= svs.maxclients; ++i)
		{
			edict_t *pl = EDICT_NUM (i);
			vec3_t	 d;
			if (!svs.clients[i - 1].active || pl->v.health <= 0 || ((int)pl->v.flags & FL_NOTARGET))
				continue;
			VectorSubtract (pl->v.origin, ent->v.origin, d);
			const float dist = sqrtf (DotProduct (d, d));
			if (dist < best)
			{
				best = dist;
				pick = pl;
			}
		}
		if (pick && found)
		{
			ent->v.enemy = EDICT_TO_PROG (pick);
			pr_global_struct->self = EDICT_TO_PROG (ent);
			pr_global_struct->time = qcvm->time;
			PR_ExecuteProgram (found - qcvm->functions);
			enemy = pick;
		}
	}
	if (enemy != qcvm->edicts && !enemy->free && enemy->v.health > 0)
	{
		float to[3], body[3];
		const float reach = 52.0f + c->half_width; // stop here and let QuakeC attack
		VectorMA (feet, c->height * 0.5f, c->normal, body);
		VectorSubtract (enemy->v.origin, body, to);
		const float dist = sqrtf (DotProduct (to, to));
		// Far off, follow the flow field through the cave; close by, go straight at them.
		int	  cells = 0;
		float flow[3];
		const int nav = (int)terrain_crawler_nav.value;
		float	  low[3]; // a point just off the surface, inside the band the surface field covers
		VectorMA (feet, 24.0f, c->normal, low);
		if (nav)
			NavUpdate (t);
		c->dbg = 0;
		if (nav >= 2 && dist > reach)
		{
			// Commit to a point a cell or so ahead for a moment: re-picking every frame makes it
			// dither between two equally good cells at a ridge or a corner.
			float gap[3];
			VectorSubtract (c->nav_goal, low, gap);
			if (qcvm->time >= c->nav_until || qcvm->time < c->nav_until - 1.0 || DotProduct (gap, gap) < 20.0f * 20.0f)
			{
				if (NavDirection (t, low, c->normal, flow, &cells) && cells > 0)
				{
					if (cells < c->nav_best || cells > c->nav_best + 6 || qcvm->time < c->nav_gain_at)
					{
						c->nav_best = cells;
						c->nav_gain_at = qcvm->time;
					}
					else if (cells > 3 && qcvm->time > c->nav_gain_at + 2.0)
					{
						// Walking is getting it nowhere (a spike, a lip, a seam in the surface):
						// hop off the surface the way it wants to go and take hold where it lands.
						float v[3];
						VectorCopy (flow, v);
						VectorNormalize (v);
						VectorScale (v, 260.0f, v);
						VectorMA (v, 220.0f, c->normal, ent->v.velocity);
						c->nav_gain_at = qcvm->time;
						c->nav_until = 0;
						c->attached = 0;
						c->air_since = qcvm->time;
						++nav_stats[3];
						ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
						ent->v.angles[0] = ent->v.angles[2] = 0;
						VectorMA (body, 12.0f, c->normal, ent->v.origin);
						ent->v.mins[0] = ent->v.mins[1] = -c->half_width;
						ent->v.mins[2] = -c->feet;
						ent->v.maxs[0] = ent->v.maxs[1] = c->half_width;
						ent->v.maxs[2] = c->height - c->feet;
						VectorSubtract (ent->v.maxs, ent->v.mins, ent->v.size);
						SV_LinkEdict (ent, false);
						return 0;
					}
					VectorAdd (low, flow, c->nav_goal);
					c->nav_until = qcvm->time + 0.5;
				}
				else
					c->nav_until = 0;
			}
			if (c->nav_until > 0)
			{
				VectorSubtract (c->nav_goal, low, to);
				c->dbg = 1;
			}
		}
		else if (nav == 1 && dist > 160.0f && NavDirection (t, body, c->normal, flow, &cells) && cells > 3)
			VectorCopy (flow, to);
		// Headway: when it has stopped getting closer for a while and the enemy is near and in
		// sight, the surface does not lead there (they are in the air, or across a gap): jump.
		if (dist < c->best_dist - 12.0f || dist > c->best_dist + 96.0f)
		{
			c->best_dist = dist;
			c->stall_since = qcvm->time;
		}
		if (terrain_crawler_pounce.value > 0 && dist > reach + 16.0f && dist < terrain_crawler_pounce.value && qcvm->time > c->stall_since + 0.6 &&
			qcvm->time > c->pounce_at + 2.5 && qcvm->time >= c->pounce_at)
		{
			terrain_hit_t hit;
			const float	  small_mins[3] = {-6, -6, -6}, small_maxs[3] = {6, 6, 6};
			float		  from[3], aim[3];
			VectorMA (body, 12.0f, c->normal, from);
			VectorCopy (enemy->v.origin, aim);
			c->pounce_at = qcvm->time;
			if (!Terrain_TraceBox (t, from, small_mins, small_maxs, aim, &hit) || hit.fraction > 0.9f)
			{
				float v[3];
				VectorSubtract (aim, from, v);
				const float len = VectorNormalize (v);
				const float speed = q_max (380.0f, len * 1.6f);
				VectorScale (v, speed, ent->v.velocity);
				ent->v.velocity[2] += 0.5f * 800.0f * len / speed; // cancel the drop over the flight
				c->attached = 0;
				c->air_since = qcvm->time;
				c->best_dist = 1e9f;
				++nav_stats[3];
				ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
				ent->v.angles[0] = ent->v.angles[2] = 0;
				VectorCopy (from, ent->v.origin);
				ent->v.mins[0] = ent->v.mins[1] = -c->half_width;
				ent->v.mins[2] = -c->feet;
				ent->v.maxs[0] = ent->v.maxs[1] = c->half_width;
				ent->v.maxs[2] = c->height - c->feet;
				VectorSubtract (ent->v.maxs, ent->v.mins, ent->v.size);
				SV_LinkEdict (ent, false);
				return 0;
			}
		}
		const float want = sqrtf (DotProduct (to, to));
		VectorMA (to, -DotProduct (to, c->normal), c->normal, to);
		// Straight above or below the enemy the surface offers no direction; keep going the
		// way it was heading, which carries it round the curve of a passage.
		if (sqrtf (DotProduct (to, to)) < want * 0.25f)
		{
			VectorCopy (c->forward, to);
			c->dbg |= 2;
		}
		const qboolean chase = dist > reach && VectorNormalize (to) > 0.01f;
		if (!chase)
		{
			VectorCopy (to, c->forward); // in reach: face them and let QuakeC attack
			to[0] = to[1] = to[2] = 0;
		}
		// keep a body's width from the other crawlers, moving or not
		float push[3] = {0, 0, 0};
		for (int i = 0; i < sv_terrain_num_crawlers; ++i)
		{
			const terrain_crawler_t *o = &sv_terrain_crawlers[i];
			float					 away[3], other[3];
			if (o == c || !o->attached)
				continue;
			VectorMA (o->ent->v.origin, o->height * 0.5f - o->feet, o->normal, other);
			VectorSubtract (body, other, away);
			float		gap = sqrtf (DotProduct (away, away));
			const float room = (c->half_width + o->half_width) * 1.2f;
			if (gap >= room)
				continue;
			if (gap < 1.0f)
			{
				// exactly stacked: split by slot order
				away[0] = o < c ? 1.0f : -1.0f;
				away[1] = o < c ? 0.5f : -0.5f;
				away[2] = 0;
				gap = 1.0f;
			}
			VectorMA (push, (room - gap) / room / gap, away, push);
		}
		VectorMA (push, -DotProduct (push, c->normal), c->normal, push);
		VectorMA (to, 1.5f, push, to);
		const float rate = sqrtf (DotProduct (to, to));
		if (rate > 0.05f)
		{
			float next[3], n[3];
			VectorMA (feet, terrain_crawler_speed.value * c->speed * q_min (rate, 1.0f) / rate * (float)host_frametime, to, next);
			if (!CrawlerProject (t, next, n))
				c->dbg |= 4;
			else if (CrawlerRoom (c, feet, next, n))
			{
				VectorCopy (next, feet);
				for (int a = 0; a < 3; ++a)
					c->normal[a] = c->normal[a] * 0.7f + n[a] * 0.3f;
				VectorNormalize (c->normal);
				if (chase)
					for (int a = 0; a < 3; ++a)
						c->forward[a] = c->forward[a] * 0.8f + to[a] / rate * 0.2f;
			}
		}
	}
	CrawlerPose (c, feet);
	return 1;
}

static qboolean PlaceFindFloor (uint32_t *rng, const float mins[3], const float maxs[3], const float near[3], float min_dist, float max_dist, float out[3]);

static void CrawlerRegister (edict_t *ed, float scale, float health, float speed)
{
	if (sv_terrain_num_crawlers >= MAX_CRAWLERS)
		return;
	terrain_crawler_t *c = &sv_terrain_crawlers[sv_terrain_num_crawlers++];
	memset (c, 0, sizeof (*c));
	c->ent = ed;
	c->normal[2] = 1.0f;
	c->forward[0] = 1.0f;
	c->attached = 1;
	c->scale = scale;
	c->speed = speed > 0 ? speed : 1.0f;
	c->want_health = health;
	c->best_dist = 1e9f; // its first look at an enemy starts the headway clock; until then it has not stalled
	c->stall_since = qcvm ? qcvm->time : 0.0;
	c->feet = 24.0f * scale;
	c->half_width = 30.0f * scale;
	c->height = 72.0f * scale;
}

/*
The cave's own enemies: saucers (the progs' scrag, made over) hovering above the floor, yetis (the
progs' shambler) and Santa's robots (the progs' enforcer) on it, well away from the start.
*/
static void EnemiesSpawnAll (uint32_t *rng, const float start[3])
{
	static const char *const spawn[3] = {"monster_wizard", "monster_shambler", "monster_enforcer"};
	int						 made[3] = {0, 0, 0};
	for (int kind = 0; kind < 3; ++kind)
	{
		const int want = q_min (kind == 2 ? SV_Enemies_WantRobots () : kind ? SV_Enemies_WantYetis () : SV_Enemies_WantSaucers (), 8);
		dfunction_t *func = want > 0 ? ED_FindFunction (spawn[kind]) : NULL;
		const float	 mins[3] = {-32, -32, -24}, maxs[3] = {32, 32, 64};
		for (int i = 0; i < want && func; ++i)
		{
			float spot[3];
			if (!PlaceFindFloor (rng, mins, maxs, start, 900.0f, 4096.0f, spot))
				break;
			if (!kind)
				spot[2] += 96.0f; // saucers start in the air
			edict_t *ed = ED_Alloc ();
			ed->v.classname = PR_SetEngineString (func->s_name ? PR_GetString (func->s_name) : "monster");
			VectorCopy (spot, ed->v.origin);
			pr_global_struct->self = EDICT_TO_PROG (ed);
			PR_ExecuteProgram (func - qcvm->functions);
			if (ed->free)
				continue;
			// which of Santa's robots: the seed picks
			const int adopt = kind == 2 ? SV_Enemies_RobotKind ((int)(PlaceRandom (rng) % (uint32_t)SV_Enemies_NumRobots ())) : kind;
			made[kind] += SV_Enemies_Adopt (ed, adopt);
		}
	}
	if (made[0] || made[1] || made[2])
		Con_Printf ("terrain: %d saucers, %d yetis, %d robots\n", made[0], made[1], made[2]);
}

static void CrawlerSpawnAll (uint32_t *rng, const float start[3])
{
	const int want = q_min ((int)terrain_crawlers.value, MAX_CRAWLERS);
	char	  types[512];
	q_strlcpy (types, terrain_crawler_types.string, sizeof (types));
	const char *spec[16];
	int			num_specs = 0;
	for (char *tok = strtok (types, ", "); tok && num_specs < 16; tok = strtok (NULL, ", "))
		spec[num_specs++] = tok;
	for (int i = 0; i < want && num_specs; ++i)
	{
		char  name[64] = "";
		float scale = 1.0f, health = 0.0f, speed = 1.0f;
		int	  spawnflags = 0;
		sscanf (spec[i % num_specs], "%63[^:]:%f:%f:%f:%d", name, &scale, &health, &speed, &spawnflags);
		dfunction_t *func = ED_FindFunction (name);
		if (!func)
		{
			Con_Printf ("terrain: this progs.dat has no %s to crawl\n", name);
			continue;
		}
		scale = q_max (0.2f, q_min (scale, 4.0f));
		// big ones only need a spot a mid-sized box fits: they cling to the surface, they don't stand in a room
		const float hw = q_min (32.0f * scale, 56.0f), up = q_min (64.0f * scale, 112.0f);
		const float mins[3] = {-hw, -hw, -24 * scale}, maxs[3] = {hw, hw, up};
		float		spot[3];
		qboolean	clear = false;
		// not on top of another monster: mods telefrag whatever spawns inside something
		for (int attempt = 0; attempt < 12 && !clear; ++attempt)
		{
			if (!PlaceFindFloor (rng, mins, maxs, start, 1100.0f, 4096.0f, spot))
				break;
			clear = true;
			for (int e = svs.maxclients + 1; clear && e < qcvm->num_edicts; ++e)
			{
				edict_t *other = EDICT_NUM (e);
				vec3_t	 d;
				if (other->free || !((int)other->v.flags & FL_MONSTER))
					continue;
				VectorSubtract (other->v.origin, spot, d);
				clear = sqrtf (DotProduct (d, d)) > 64.0f * scale + 80.0f;
			}
		}
		if (!clear)
			continue;
		edict_t *ed = ED_Alloc ();
		ed->v.classname = PR_SetEngineString (func->s_name ? PR_GetString (func->s_name) : name);
		ed->v.spawnflags = spawnflags;
		if (health > 0)
			ed->v.health = health; // some mods keep a preset health
		VectorCopy (spot, ed->v.origin);
		pr_global_struct->self = EDICT_TO_PROG (ed);
		PR_ExecuteProgram (func - qcvm->functions);
		if (ed->free)
			continue;
		CrawlerRegister (ed, scale, health, speed);
	}
	Con_Printf ("terrain: %d crawlers\n", sv_terrain_num_crawlers);
}

typedef struct
{
	terrain_karst_anchor_t anchor;
	int					   x, y;
	const char			  *classname;
	const char			  *target;
	int					   flags, angle;
} karst_spawn_t;

static const karst_spawn_t karst_roster[] = {
	{KARST_START, 0, 0, "info_player_start", NULL, 0, 0},		{KARST_START, 0, 48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, -48, "info_player_coop", NULL, 0, 0},		{KARST_START, -48, 0, "info_player_coop", NULL, 0, 0},
	{KARST_START, 64, 0, "weapon_supershotgun", NULL, 0, 0},	{KARST_START, 120, 42, "item_shells", NULL, 0, 0},
	{KARST_START, 120, -42, "item_shells", NULL, 0, 0},			{KARST_LOWER, 304, 0, "monster_ogre", "karst_lower_target", 0, 180},
	{KARST_LOWER, -10, -124, "monster_knight", NULL, 0, 135},	{KARST_LOWER, 192, -105, "monster_knight", NULL, 0, 200},
	{KARST_LOWER, 340, -96, "monster_army", NULL, 256, 180},	{KARST_LOWER, 140, -30, "item_health", NULL, 0, 0},
	{KARST_LOWER, 328, 125, "item_shells", NULL, 0, 0},			{KARST_UPPER, 336, 48, "monster_hell_knight", "karst_upper_target", 0, 180},
	{KARST_UPPER, 108, -112, "monster_army", NULL, 0, 155},		{KARST_UPPER, 216, 126, "monster_ogre", NULL, 0, 195},
	{KARST_UPPER, 360, -116, "monster_knight", NULL, 256, 180}, {KARST_UPPER, 118, 50, "item_shells", NULL, 0, 0},
	{KARST_UPPER, 272, -77, "item_health", NULL, 0, 0},			{KARST_SUPPLY, 0, 0, "item_armor1", NULL, 0, 0},
	{KARST_SUPPLY, -32, 30, "item_shells", NULL, 0, 0},			{KARST_SUPPLY, 32, 30, "item_health", NULL, 0, 0}};

static const karst_spawn_t karst_campaign_roster[] = {
	{KARST_START, 0, 0, "info_player_start", NULL, 0, 0},
	{KARST_START, 0, 48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, -48, "info_player_coop", NULL, 0, 0},
	{KARST_START, -48, 0, "info_player_coop", NULL, 0, 0},
	{KARST_START, 62, -20, "weapon_supershotgun", NULL, 0, 0},
	{KARST_START, 79, 42, "item_shells", NULL, 0, 0},
	{KARST_START, -60, -50, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, -80, 85, "monster_army", NULL, 0, 210},
	{KARST_APPROACH, 87, -97, "monster_dog", NULL, 0, 180},
	{KARST_APPROACH, 100, 100, "monster_knight", NULL, 0, 200},
	{KARST_APPROACH, 181, -46, "monster_army", NULL, 0, 180},
	{KARST_APPROACH, 22, 140, "monster_dog", NULL, 0, 220},
	{KARST_APPROACH, -105, -127, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, 133, -42, "item_health", NULL, 0, 0},
	{KARST_LOWER, -298, 58, "monster_knight", NULL, 0, 180},
	{KARST_LOWER, -69, 167, "monster_army", NULL, 0, 170},
	{KARST_LOWER, 73, 101, "monster_ogre", NULL, 0, 120},
	{KARST_LOWER, 110, -131, "monster_knight", NULL, 0, 170},
	{KARST_LOWER, 210, 98, "monster_dog", NULL, 0, 130},
	{KARST_LOWER, 287, 40, "monster_ogre", "karst_lower_target", 0, 180},
	{KARST_LOWER, 462, -116, "monster_knight", NULL, 0, 180},
	{KARST_LOWER, 390, 23, "monster_knight", NULL, 0, 190},
	{KARST_LOWER, -159, -134, "item_health", NULL, 0, 0},
	{KARST_LOWER, 49, -171, "item_shells", NULL, 0, 0},
	{KARST_LOWER, 269, 85, "weapon_nailgun", NULL, 0, 0},
	{KARST_LOWER, 352, 118, "item_spikes", NULL, 0, 0},
	{KARST_UPPER, -226, 10, "monster_knight", NULL, 0, 180},
	{KARST_UPPER, -233, -119, "monster_army", NULL, 0, 190},
	{KARST_UPPER, -17, 11, "monster_knight", NULL, 0, 170},
	{KARST_UPPER, 70, 68, "monster_wizard", NULL, 0, 170},
	{KARST_UPPER, 184, -31, "monster_ogre", NULL, 0, 160},
	{KARST_UPPER, 213, -130, "monster_knight", NULL, 0, 240},
	{KARST_UPPER, 278, -47, "monster_hell_knight", "karst_upper_target", 0, 180},
	{KARST_UPPER, 456, -17, "monster_knight", NULL, 0, 180},
	{KARST_UPPER, -218, -163, "item_health", NULL, 0, 0},
	{KARST_UPPER, 13, -145, "item_shells", NULL, 0, 0},
	{KARST_UPPER, 390, -72, "item_spikes", NULL, 0, 0},
	{KARST_RIM, 93, 5, "monster_army", NULL, 0, 270},
	{KARST_RIM, -86, 0, "item_armor1", NULL, 0, 0},
	{KARST_RIM, 158, -29, "item_shells", NULL, 0, 0},
	{KARST_SUPPLY, 0, 0, "item_armor2", NULL, 0, 0},
	{KARST_SUPPLY, -46, 49, "item_health", NULL, 0, 0},
	{KARST_SUPPLY, 35, 40, "item_shells", NULL, 0, 0},
	{KARST_SUPPLY, -60, -44, "item_spikes", NULL, 0, 0},
	{KARST_SUPPLY, 84, 6, "weapon_grenadelauncher", NULL, 0, 0},
	{KARST_SUPPLY, -85, 13, "item_rockets", NULL, 0, 0},
	{KARST_JUNCTION, -107, -98, "monster_knight", NULL, 0, 190},
	{KARST_JUNCTION, 118, -175, "monster_ogre", NULL, 0, 180},
	{KARST_JUNCTION, -63, 73, "monster_knight", NULL, 0, 150},
	{KARST_JUNCTION, 68, 148, "monster_wizard", NULL, 0, 150},
	{KARST_JUNCTION, 183, -93, "monster_army", NULL, 0, 180},
	{KARST_JUNCTION, 266, 37, "monster_knight", NULL, 0, 180},
	{KARST_JUNCTION, 131, -5, "monster_dog", NULL, 0, 180},
	{KARST_JUNCTION, -75, 124, "item_health", NULL, 0, 0},
	{KARST_JUNCTION, 172, -12, "item_shells", NULL, 0, 0},
	{KARST_JUNCTION, 12, 179, "item_rockets", NULL, 0, 0},
	{KARST_EXIT, 80, 34, "monster_knight", NULL, 0, 225},
	{KARST_EXIT, 67, -70, "monster_army", NULL, 0, 200},
	{KARST_EXIT, -8, 90, "monster_knight", NULL, 0, 260},
	{KARST_EXIT, -20, -99, "item_shells", NULL, 0, 0},
	{KARST_EXIT, 83, -26, "item_health", NULL, 0, 0}
};

// Seed-independent encounter slots are rotated with the authored geometry.
static const karst_spawn_t karst_slices_roster[] = {
	{KARST_START, 0, 0, "info_player_start", NULL, 0, 0},
	{KARST_START, -48, 0, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, 48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, -48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 69, 10, "weapon_supershotgun", NULL, 0, 0},
	{KARST_START, -41, 66, "item_shells", NULL, 0, 0},
	{KARST_START, 93, -51, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, 45, -62, "monster_army", NULL, 1, 180},
	{KARST_APPROACH, -42, -66, "monster_dog", NULL, 0, 70},
	{KARST_APPROACH, 67, 52, "monster_knight", NULL, 1, 170},
	{KARST_APPROACH, -42, 60, "monster_army", NULL, 1, 90},
	{KARST_APPROACH, 77, 2, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, -64, 13, "item_health", NULL, 0, 0},
	{KARST_LOWER, 38, -360, "monster_dog", NULL, 0, 280},
	{KARST_LOWER, 44, -208, "monster_army", NULL, 1, 270},
	{KARST_LOWER, 8, -64, "monster_knight", NULL, 1, 270},
	{KARST_LOWER, 66, 90, "monster_army", NULL, 1, 270},
	{KARST_LOWER, -3, 262, "monster_ogre", NULL, 1, 270},
	{KARST_LOWER, -80, 485, "monster_ogre", "karst_lower_target", 1, 270},
	{KARST_LOWER, 110, -384, "monster_knight", NULL, 1, 180},
	{KARST_LOWER, 336, -3, "monster_army", NULL, 1, 200},
	{KARST_LOWER, 360, 117, "monster_knight", NULL, 1, 180},
	{KARST_LOWER, 351, 377, "monster_dog", NULL, 0, 180},
	{KARST_LOWER, -28, -126, "item_health", NULL, 0, 0},
	{KARST_LOWER, -88, 401, "weapon_nailgun", NULL, 0, 0},
	{KARST_LOWER, 362, 275, "item_spikes", NULL, 0, 0},
	{KARST_LOWER, 68, -246, "item_shells", NULL, 0, 0},
	{KARST_UPPER, -201, -268, "monster_knight", NULL, 1, 270},
	{KARST_UPPER, 22, -216, "monster_dog", NULL, 0, 270},
	{KARST_UPPER, 211, -193, "monster_army", NULL, 1, 270},
	{KARST_UPPER, -228, -45, "monster_knight", NULL, 1, 270},
	{KARST_UPPER, -10, 13, "monster_ogre", NULL, 1, 240},
	{KARST_UPPER, 170, -59, "monster_knight", NULL, 1, 230},
	{KARST_UPPER, -123, 190, "monster_army", NULL, 1, 270},
	{KARST_UPPER, 60, 302, "monster_knight", NULL, 1, 250},
	{KARST_UPPER, -131, -184, "item_shells", NULL, 0, 0},
	{KARST_UPPER, 81, 110, "item_health", NULL, 0, 0},
	{KARST_UPPER, -118, 136, "item_spikes", NULL, 0, 0},
	{KARST_RIM, -103, 12, "monster_army", NULL, 1, 270},
	{KARST_RIM, -7, 0, "monster_hell_knight", "karst_upper_target", 1, 240},
	{KARST_RIM, 56, 166, "monster_ogre", NULL, 1, 200},
	{KARST_RIM, 28, -246, "monster_army", NULL, 1, 240},
	{KARST_RIM, -174, -125, "monster_knight", NULL, 1, 240},
	{KARST_RIM, -126, 194, "item_armor1", NULL, 0, 0},
	{KARST_RIM, 30, 100, "item_shells", NULL, 0, 0},
	{KARST_JUNCTION, -240, 20, "monster_army", NULL, 1, 180},
	{KARST_JUNCTION, -115, -6, "monster_dog", NULL, 0, 160},
	{KARST_JUNCTION, 13, 48, "monster_knight", NULL, 1, 210},
	{KARST_JUNCTION, 144, 10, "monster_army", NULL, 1, 140},
	{KARST_JUNCTION, 258, -4, "monster_knight", NULL, 1, 180},
	{KARST_JUNCTION, 381, 15, "monster_ogre", NULL, 1, 180},
	{KARST_JUNCTION, -339, 12, "monster_army", NULL, 1, 230},
	{KARST_JUNCTION, 234, 594, "monster_ogre", NULL, 1, 70},
	{KARST_JUNCTION, 194, 658, "monster_army", NULL, 1, 70},
	{KARST_JUNCTION, 329, 552, "monster_knight", NULL, 1, 90},
	{KARST_JUNCTION, -163, 42, "item_spikes", NULL, 0, 0},
	{KARST_JUNCTION, 167, -80, "item_health", NULL, 0, 0},
	{KARST_JUNCTION, 198, 560, "item_rockets", NULL, 0, 0},
	{KARST_SUPPLY, -38, -50, "item_health", NULL, 0, 0},
	{KARST_SUPPLY, 0, 43, "item_armor2", NULL, 0, 0},
	{KARST_SUPPLY, 60, 42, "weapon_grenadelauncher", NULL, 0, 0},
	{KARST_SUPPLY, 90, -35, "item_rockets", NULL, 0, 0},
	{KARST_SUPPLY, -62, 16, "item_shells", NULL, 0, 0},
	{KARST_SUPPLY, 6, -72, "item_spikes", NULL, 0, 0},
	{KARST_EXIT, 157, 85, "monster_army", NULL, 1, 40},
	{KARST_EXIT, 57, -64, "monster_knight", NULL, 1, 10},
	{KARST_EXIT, -86, -22, "monster_dog", NULL, 0, 0},
	{KARST_EXIT, -180, -122, "monster_knight", NULL, 1, 40},
	{KARST_EXIT, 90, -107, "item_health", NULL, 0, 0},
	{KARST_EXIT, 18, 85, "item_shells", NULL, 0, 0},
};

// The generated Works has different usable floor from the sliced gallery.
static void KarstReliefSpawnOffset (int x, int y, int offset[3])
{
	const int relocated[][5] = {
		{44,-208,-463,-957,-256}, {8,-64,-635,-854,-256}, {66,90,-317,-575,-256},
		{336,-3,-182,-780,-192}, {360,117,-149,-660,-192}, {68,-246,-291,-1052,-248},
	};
	for (size_t i = 0; i < sizeof (relocated) / sizeof (*relocated); ++i)
		if (x == relocated[i][0] && y == relocated[i][1])
		{
			memcpy (offset, relocated[i] + 2, sizeof (int) * 3);
			break;
		}
}

// Recipe 7 lays out its own rooms; recipes 5 and 6 share one layout.
static void KarstLayout (terrain_karst_layout_t *layout)
{
	if (sv_karst_version == TERRAIN_KARST_GLACIER_VERSION)
		Terrain_KarstGlacierLayout (terrain_active, sv_karst_features, layout);
	else
		Terrain_KarstFullLayout (terrain_active, sv_karst_features, layout);
}

static void KarstSpawnPoint (terrain_karst_anchor_t anchor, int x, int y, const int anchors[KARST_CAMPAIGN_ANCHORS][3], int point[3])
{
	if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
	{
		terrain_karst_layout_t layout;
		KarstLayout (&layout);
		Terrain_KarstSlicesPoint (terrain_active, layout.point[anchor], point);
	}
	else if (sv_karst_version >= TERRAIN_KARST_SLICES_VERSION)
	{
		int offset[3];
		Terrain_KarstSlicesAnchor (anchor, offset);
		offset[0] += x;
		offset[1] += y;
		if (sv_karst_version == TERRAIN_KARST_RELIEF_VERSION && anchor == KARST_LOWER)
			KarstReliefSpawnOffset (x, y, offset);
		Terrain_KarstSlicesPoint (terrain_active, offset, point);
	}
	else
	{
		point[0] = anchors[anchor][0] + x;
		point[1] = anchors[anchor][1] + y;
		point[2] = anchors[anchor][2];
	}
}

static qboolean KarstFloor (const int point[3], qboolean actor, vec3_t out)
{
	// Terrain coordinates are local to the terrain lattice. Trace the collision
	// used by the game, allowing for the slightly sloped approach floors.
	const terrain_t *t = terrain_active;
	const vec3_t	 mins = {actor ? -32 : -16, actor ? -32 : -16, -24};
	const vec3_t	 maxs = {actor ? 32 : 16, actor ? 32 : 16, 64};
	vec3_t			 from = {t->origin[0] + point[0], t->origin[1] + point[1], t->origin[2] + point[2] + 58};
	vec3_t			 end = {from[0], from[1], from[2] - 96};
	terrain_hit_t	 hit;
	if (!Terrain_TraceBox (t, from, mins, maxs, end, &hit) || hit.startsolid || hit.normal[2] < 0.75f)
		return false;
	VectorCopy (from, out);
	out[2] -= 96 * hit.fraction - 2;
	if (!Terrain_BoxOverlaps (t, out, mins, maxs))
	{
		// never inside a prebuilt .bsp kit piece (temple walls, headframes, plinths): the player and actor hulls stand clear of them
		vec3_t up = {out[0], out[1], out[2] + 24};
		return !SV_Kit_PointSolid (out) && !SV_Kit_PointSolid (up);
	}
	return false;
}

static qboolean KarstNearbyFloor (const int preferred[3], qboolean actor, const vec3_t *occupied, size_t count, vec3_t out)
{
	// Rough variants can take away a preferred foothold. Try nearby ground
	// on the same level and leave space around already placed actors.
	for (int radius = 16; radius <= (actor ? 64 : 96); radius += 16)
		for (int y = -radius; y <= radius; y += 16)
			for (int x = -radius; x <= radius; x += 16)
			{
				if (abs (x) != radius && abs (y) != radius)
					continue;
				const int point[] = {preferred[0] + x, preferred[1] + y, preferred[2]};
				if (!KarstFloor (point, actor, out))
					continue;
				size_t i = 0;
				while (i < count)
				{
					vec3_t delta;
					VectorSubtract (out, occupied[i], delta);
					const float gap = actor ? 58 : 30;
					if (fabsf (delta[0]) < gap && fabsf (delta[1]) < gap && fabsf (delta[2]) < 72)
						break;
					++i;
				}
				if (i == count)
					return true;
			}
	return false;
}

static qboolean KarstAppendEntity (char *lump, size_t size, const char *classname, const vec3_t spot, int yaw, int flags, const char *target)
{
	char text[256];
	q_snprintf (text, sizeof (text), "{\"classname\" \"%s\" \"origin\" \"%.2f %.2f %.2f\" \"angle\" \"%d\" \"spawnflags\" \"%d\" \"targetname\" \"%s\"}\n",
		classname, spot[0], spot[1], spot[2], yaw, flags, target ? target : "");
	return q_strlcat (lump, text, size) < size;
}

static qboolean KarstFullGround (const int center[3], int dx, int dy, qboolean actor, vec3_t out)
{
	const int local[] = {center[0] + dx, center[1] + dy, center[2]};
	int point[3];
	Terrain_KarstSlicesPoint (terrain_active, local, point);
	return KarstFloor (point, actor, out);
}

/*
The start clearing. A roster monster is kept away from the players' start by (0) straight distance (past the
crawlers' sense radius, which wakes them through rock), sight of the start room, and walking distance; the
walking rule needs the grid and is dropped for recipe 5. Placement tries the whole rule, then without the
walking part, then without any (the marked targets must always get a place). level is how much of it a spot
meets: 0 all, 1 all but the walking distance, 2 neither.
*/
static qboolean			karst_start_known;
static vec3_t			karst_start_pos;
static const uint16_t  *karst_from_start;	// path cost from the start cell while the vault and glacier roster is placed
static const terrain_nav_t *karst_start_nav;

static int KarstStartLevel (const vec3_t spot, qboolean actor_floor)
{
	if (!karst_start_known || terrain_start_clear.value <= 0)
		return 0;
	vec3_t d;
	VectorSubtract (spot, karst_start_pos, d);
	const float straight = q_max (960.0f, 60.0f + 1.0f * 900.0f);
	if (VectorLength (d) < straight)
		return 2;
	const vec3_t eye = {karst_start_pos[0], karst_start_pos[1], karst_start_pos[2] + 40.0f}, pt = {spot[0], spot[1], spot[2] + 24.0f};
	terrain_hit_t hit;
	if (!Terrain_TraceBox (terrain_active, eye, vec3_origin, vec3_origin, pt, &hit))
		return 2; // a straight line through open air: seen from the start room
	if (karst_from_start && karst_start_nav)
	{
		const vec3_t feet = {spot[0], spot[1], spot[2] - 16.0f};
		const int	 cell = Terrain_NavFindStand (karst_start_nav, 0, feet, 1, 2);
		if (cell >= 0 && karst_from_start[cell] != TERRAIN_NAV_FAR && (float)karst_from_start[cell] * 16.0f < terrain_start_clear.value)
			return 1;
	}
	(void)actor_floor;
	return 0;
}

static qboolean KarstFullEncounterSpot (const int center[3], vec3_t occupied[], int count, unsigned salt, int level, vec3_t out)
{
	int best = -1;
	for (int y = -288; y <= 288; y += 48)
		for (int x = -288; x <= 288; x += 48)
		{
			if (x * x + y * y > 300 * 300)
				continue;
			vec3_t spot;
			if (!KarstFullGround (center, x, y, true, spot) || KarstStartLevel (spot, true) > level)
				continue;
			int spacing = 320 * 320;
			for (int i = 0; i < count; ++i)
			{
				vec3_t d;
				VectorSubtract (spot, occupied[i], d);
				spacing = q_min (spacing, (int)DotProduct (d, d));
			}
			if (spacing < 72 * 72)
				continue;
			const unsigned tie = ((unsigned)(x + 320) * 2654435761u ^ (unsigned)(y + 320) * 40503u ^ salt);
			const int score = spacing + (int)((tie ^ (tie >> 13)) & 2047);
			if (score > best)
			{
				VectorCopy (spot, out);
				best = score;
			}
		}
	return best >= 0;
}

typedef struct
{
	vec3_t origin;
	qboolean ground_route;
	unsigned tie;
	int level; // how much of the start clearing it meets (KarstStartLevel)
} karst_vault_spot_t;

#define KARST_VAULT_SPOTS 1024

static int KarstWorldRoomSpawnSites (const float center[3], float radius, const vec3_t start, const terrain_nav_t *nav, int cls, const uint16_t *dist,
	karst_vault_spot_t sites[KARST_VAULT_SPOTS])
{
	static const int heights[] = {-20, 0, 72, 128, 176, 216};
	const int		 rad = (int)CLAMP (192.0f, radius, 432.0f);
	int				 count = 0;
	for (int y = -rad; y <= rad; y += 48)
		for (int x = -rad; x <= rad; x += 48)
		{
			if (x * x + y * y > rad * rad)
				continue;
			float last_z = -65536.0f;
			for (size_t k = 0; k < sizeof (heights) / sizeof (*heights); ++k)
			{
				const int point[3] = {(int)lrintf (center[0] + (float)x) - terrain_active->origin[0],
									  (int)lrintf (center[1] + (float)y) - terrain_active->origin[1],
									  (int)lrintf (center[2] + (float)heights[k]) - terrain_active->origin[2]};
				vec3_t	  spot;
				if (!KarstFloor (point, true, spot) || fabsf (spot[2] - last_z) < 32.0f)
					continue;
				last_z = spot[2];
				const float dx = spot[0] - start[0], dy = spot[1] - start[1];
				if (dx * dx + dy * dy < 640.0f * 640.0f && fabsf (spot[2] - start[2]) <= 480.0f)
					continue;
				const vec3_t feet = {spot[0], spot[1], spot[2] - 16.0f};
				const int	 cell = Terrain_NavFindStand (nav, cls, feet, 1, 2);
				karst_vault_spot_t *site = &sites[count++];
				VectorCopy (spot, site->origin);
				site->ground_route = cell >= 0 && dist[cell] != TERRAIN_NAV_FAR;
				site->level = KarstStartLevel (spot, true);
				site->tie = (unsigned)(x + 480) * 2654435761u ^ (unsigned)(y + 480) * 40503u ^ (unsigned)k * 65599u;
				if (count == KARST_VAULT_SPOTS)
					return count;
			}
		}
	return count;
}

qboolean SV_Terrain_FindFloorNear (const float world_pos[3], float radius, float out[3])
{
	if (!terrain_active)
		return false;
	static const int heights[] = {0, 48, -24, 96, 160, -64};
	const int		 maxr = (int)CLAMP (64.0f, radius, 448.0f);
	for (int r = 0; r <= maxr; r += 32)
		for (int k = 0; k < (int)(sizeof (heights) / sizeof (*heights)); ++k)
			for (int a = 0; a < (r == 0 ? 1 : 8); ++a)
			{
				const float ang = (float)a * (float)(M_PI * 0.25);
				const int	point[3] = {(int)lrintf (world_pos[0] + cosf (ang) * (float)r) - terrain_active->origin[0],
										(int)lrintf (world_pos[1] + sinf (ang) * (float)r) - terrain_active->origin[1],
										(int)lrintf (world_pos[2] + (float)heights[k]) - terrain_active->origin[2]};
				vec3_t		spot;
				if (KarstFloor (point, false, spot))
				{
					VectorCopy (spot, out);
					return true;
				}
			}
	return false;
}

static int KarstVaultSpawnSites (const int center[3], const vec3_t start, const terrain_nav_t *nav, int cls, const uint16_t *dist,
	karst_vault_spot_t sites[KARST_VAULT_SPOTS])
{
	static const int heights[] = {-20, 0, 72, 128, 176, 216};
	int count = 0;
	for (int y = -384; y <= 384; y += 48)
		for (int x = -384; x <= 384; x += 48)
		{
			if (x * x + y * y > 384 * 384)
				continue;
			float last_z = -65536.0f;
			for (size_t k = 0; k < sizeof (heights) / sizeof (*heights); ++k)
			{
				const int local[] = {center[0], center[1], center[2] + heights[k]};
				vec3_t spot;
				if (!KarstFullGround (local, x, y, true, spot) || fabsf (spot[2] - last_z) < 32.0f)
					continue;
				last_z = spot[2];
				const float dx = spot[0] - start[0], dy = spot[1] - start[1];
				// a macro cave stacks its rooms: a room straight below or above the entrance is far from it, whatever the plan distance
				if (dx * dx + dy * dy < 640.0f * 640.0f && !(((sv_karst_features >> KARST_LAB_MACRO) & 7) && fabsf (spot[2] - start[2]) > 480.0f))
					continue;
				const vec3_t feet = {spot[0], spot[1], spot[2] - 16.0f};
				const int cell = Terrain_NavFindStand (nav, cls, feet, 1, 2);
				karst_vault_spot_t *site = &sites[count++];
				VectorCopy (spot, site->origin);
				site->ground_route = cell >= 0 && dist[cell] != TERRAIN_NAV_FAR;
				site->level = KarstStartLevel (spot, true);
				site->tie = (unsigned)(x + 400) * 2654435761u ^ (unsigned)(y + 400) * 40503u ^ (unsigned)k * 65599u;
				if (count == KARST_VAULT_SPOTS)
					return count;
			}
		}
	return count;
}

static qboolean KarstVaultEncounterSpot (const karst_vault_spot_t *sites, int site_count, vec3_t occupied[], int occupied_count,
	unsigned salt, qboolean crawler, int level, vec3_t out)
{
	int best = -1;
	for (int i = 0; i < site_count; ++i)
	{
		const karst_vault_spot_t *site = &sites[i];
		if ((!crawler && !site->ground_route) || site->level > level)
			continue;
		int spacing = 320 * 320;
		for (int j = 0; j < occupied_count; ++j)
		{
			vec3_t d;
			VectorSubtract (site->origin, occupied[j], d);
			spacing = q_min (spacing, (int)DotProduct (d, d));
		}
		if (spacing < 72 * 72)
			continue;
		const unsigned tie = site->tie ^ salt;
		const int score = spacing + (int)((tie ^ (tie >> 13)) & 2047);
		if (score > best)
		{
			VectorCopy (site->origin, out);
			best = score;
		}
	}
	return best >= 0;
}

static qboolean KarstVaultPickups (const int center[3], int dx, int dy, vec3_t out)
{
	static const int heights[] = {-20, 0, 72, 128, 176};
	for (size_t i = 0; i < sizeof (heights) / sizeof (*heights); ++i)
	{
		const int local[] = {center[0], center[1], center[2] + heights[i]};
		if (KarstFullGround (local, dx, dy, false, out))
			return true;
	}
	return false;
}

// Resolved from mandatory pickup pads, which already include the rough-floor fallback.
static vec3_t expedition_pump, expedition_cache;

static qboolean KarstExpedition (void)
{
	return SV_Mission_Type () == MISSION_VAULTS && sv_karst_version == TERRAIN_KARST_GLACIER_VERSION && (!strcmp (sv.name, "drgbig") || !strcmp (sv.name, "drgtall"));
}

// Viaduct cuts across old pickup pads. Search the surrounding gallery at the
// same set of floor heights before rejecting the whole expedition.
static qboolean ExpeditionPad (const int center[3], int dx, int dy, vec3_t spot)
{
	if (!KarstExpedition ())
		return false;
	for (int r = 32; r <= 256; r += 32)
		for (int y = -r; y <= r; y += 32)
			for (int x = -r; x <= r; x += 32)
				if ((abs (x) == r || abs (y) == r) && KarstVaultPickups (center, dx + x, dy + y, spot))
					return true;
	return false;
}

static qboolean KarstFullEntities (char *lump, size_t size)
{
	terrain_karst_layout_t layout;
	KarstLayout (&layout);
	const int turn = (int)((terrain_active->seed - 1u) & 3) * 90;
	static const struct { int where, x, y; const char *name; } supplies[] = {
		{KARST_START,0,0,"info_player_start"}, {KARST_START,-48,0,"info_player_coop"},
		{KARST_START,0,48,"info_player_coop"}, {KARST_START,0,-48,"info_player_coop"},
		{KARST_START,50,0,"weapon_supershotgun"}, {KARST_START,60,-55,"item_shells"},
		{KARST_APPROACH,0,0,"item_health"}, {KARST_APPROACH,-50,20,"item_shells"},
		{KARST_SUPPLY,0,0,"weapon_grenadelauncher"}, {KARST_SUPPLY,60,0,"item_rockets"},
		{KARST_SUPPLY,-60,0,"item_armor2"}, {KARST_SUPPLY,0,60,"item_health"},
		{KARST_UPPER,0,0,"weapon_nailgun"}, {KARST_UPPER,60,0,"item_spikes"},
		{KARST_UPPER,-60,0,"item_health"}, {KARST_UPPER,0,60,"item_shells"},
		{KARST_LOWER,0,0,"item_armor1"}, {KARST_LOWER,60,0,"item_shells"},
		{KARST_LOWER,-60,0,"item_health"}, {KARST_LOWER,0,60,"item_shells"},
		{KARST_JUNCTION,0,0,"item_health"}, {KARST_JUNCTION,60,0,"item_shells"},
		{KARST_JUNCTION,-60,0,"item_spikes"}, {KARST_JUNCTION,0,60,"item_health"},
		// the pacing round's supply (docs/director.md, "Supply"): nails, a rocket box and health toward the stock
		// maps' amounts per monster HP. These are optional: a spot that does not fit is skipped, not fatal.
		{KARST_SUPPLY,-60,60,"item_spikes"}, {KARST_SUPPLY,60,60,"item_health"},
		{KARST_UPPER,60,-60,"item_spikes"}, {KARST_UPPER,-60,-60,"item_health"},
		{KARST_LOWER,60,-60,"item_spikes"}, {KARST_LOWER,-60,60,"item_rockets"},
		{KARST_JUNCTION,-60,-60,"item_spikes"}, {KARST_APPROACH,50,-40,"item_health"},
		{KARST_APPROACH,80,0,"weapon_rocketlauncher"}, {KARST_APPROACH,80,64,"item_rockets"},
		{KARST_JUNCTION,0,-100,"weapon_supernailgun"}, {KARST_SUPPLY,0,-90,"weapon_lightning"},
		{KARST_SUPPLY,80,-90,"item_cells"}, {KARST_UPPER,0,-80,"item_cells"},
	};
	const size_t required_supplies = 24; // the rows before the pacing round's
	for (size_t i = 0; i < sizeof (supplies) / sizeof (*supplies); ++i)
	{
		const int *center = layout.point[supplies[i].where];
		vec3_t spot = {0};
		const qboolean found = sv_karst_version >= TERRAIN_KARST_VAULT_VERSION ?
			KarstVaultPickups (center, supplies[i].x, supplies[i].y, spot) :
			KarstFullGround (center, supplies[i].x, supplies[i].y, false, spot);
		if (!found)
		{
			int point[3], local[] = {center[0] + supplies[i].x, center[1] + supplies[i].y, center[2]};
			Terrain_KarstSlicesPoint (terrain_active, local, point);
			if (!KarstNearbyFloor (point, false, NULL, 0, spot) && !ExpeditionPad (center, supplies[i].x, supplies[i].y, spot))
			{
				if (i >= required_supplies)
					continue;
				Con_Printf ("Karst placement: missing supply %s at anchor %d\n", supplies[i].name, supplies[i].where);
				return false;
			}
		}
		if (KarstExpedition () && supplies[i].x == 0 && supplies[i].y == 0)
		{
			if (supplies[i].where == KARST_JUNCTION)
			{
				VectorCopy (spot, expedition_pump);
				continue; // reserve the centre for the drill
			}
			if (supplies[i].where == ((terrain_active->seed & 1) ? KARST_SUPPLY : KARST_APPROACH))
			{
				VectorCopy (spot, expedition_cache);
				vec3_t alternate;
				if (KarstVaultPickups (center, -96, 0, alternate) || ExpeditionPad (center, -96, 0, alternate))
					VectorCopy (alternate, spot);
			}
		}
		if (!KarstAppendEntity (lump, size, supplies[i].name, spot, turn, 0, NULL))
			return false;
	}
	{
		int entry[3];
		Terrain_KarstSlicesPoint (terrain_active, layout.point[KARST_START], entry);
		karst_start_pos[0] = (float)(terrain_active->origin[0] + entry[0]);
		karst_start_pos[1] = (float)(terrain_active->origin[1] + entry[1]);
		karst_start_pos[2] = (float)(terrain_active->origin[2] + entry[2]);
		karst_start_known = true;
		karst_from_start = NULL;
		karst_start_nav = NULL;
	}
	// The roster's ordinary draw: knights, ogres and a few dogs (the shotgun grunt slot is a knight with
	// terrain_roster_grunts 0). The director spawns the rest of a mission's monsters (docs/director.md).
	static const char *regular[] = {"monster_knight", "monster_army", "monster_ogre", "monster_dog", "monster_ogre", "monster_knight"};
	static const int galleries[] = {KARST_LOWER, KARST_UPPER, KARST_JUNCTION};
	// Deep Hold (MISSION_CLEAR) on a macro cave: populate every gallery (typically 6) instead of only 3
	const qboolean all_galleries =
		SV_Mission_Type () == MISSION_CLEAR && terrain_active->plan && terrain_active->plan->num_rooms > 0 && sv_karst_version >= TERRAIN_KARST_VAULT_VERSION;
	int room_ids[TERRAIN_PLAN_ROOMS];
	int num_rooms = 3;
	if (all_galleries)
	{
		num_rooms = 0;
		for (int i = 0; i < terrain_active->plan->num_rooms; ++i)
			if (terrain_active->plan->rooms[i].role == 2)
				room_ids[num_rooms++] = i;
		if (num_rooms < 3)
			num_rooms = 3;
	}
	karst_vault_spot_t (*sites)[KARST_VAULT_SPOTS] = calloc ((size_t)num_rooms, sizeof (*sites));
	int site_counts[TERRAIN_PLAN_ROOMS] = {0};
	if (!sites)
		return false;
	if (sv_karst_version >= TERRAIN_KARST_VAULT_VERSION)
	{
		// The glacier only promises routes a player-sized body can walk (its own generator check), so
		// its encounters are placed on those; recipe 6 keeps routes a shambler fits through.
		const int route_cls = sv_karst_version == TERRAIN_KARST_GLACIER_VERSION ? 0 : 1;
		terrain_nav_t nav;
		Terrain_NavInit (&nav, terrain_active);
		Terrain_NavRefreshAll (&nav, terrain_active);
		uint16_t *dist = (uint16_t *)malloc ((size_t)nav.count * sizeof (*dist));
		int p[3], entry[3];
		Terrain_KarstSlicesPoint (terrain_active, layout.point[KARST_APPROACH], p);
		Terrain_KarstSlicesPoint (terrain_active, layout.point[KARST_START], entry);
		const vec3_t hub = {terrain_active->origin[0] + p[0], terrain_active->origin[1] + p[1], terrain_active->origin[2] + p[2] + 8};
		const vec3_t start = {terrain_active->origin[0] + entry[0], terrain_active->origin[1] + entry[1], terrain_active->origin[2] + entry[2]};
		const int hub_cell = Terrain_NavFindStand (&nav, route_cls, hub, 1, 1);
		if (!dist || hub_cell < 0)
		{
			Con_Printf ("Karst placement: no approach cell\n");
			free (dist);
			free (sites);
			Terrain_NavFree (&nav);
			return false;
		}
		Terrain_NavFlood (&nav, route_cls, &hub_cell, 1, dist);
		// the walking distance from the start, for the start clearing
		uint16_t *from_start = (uint16_t *)malloc ((size_t)nav.count * sizeof (*from_start));
		const int start_cell = from_start ? Terrain_NavFindStand (&nav, route_cls, start, 1, 2) : -1;
		if (start_cell >= 0)
		{
			Terrain_NavFlood (&nav, route_cls, &start_cell, 1, from_start);
			karst_from_start = from_start;
			karst_start_nav = &nav;
		}
		if (all_galleries && num_rooms > 3)
		{
			for (int room = 0; room < num_rooms; ++room)
			{
				const terrain_plan_room_t *r = &terrain_active->plan->rooms[room_ids[room]];
				site_counts[room] = KarstWorldRoomSpawnSites (r->center, q_max (r->rx, r->ry) * 0.72f, start, &nav, route_cls, dist, sites[room]);
				// Distributed pickups per extra gallery (optional)
				static const char *const extra_items[3] = {"item_health", "item_shells", "item_spikes"};
				for (int it = 0; it < 3; ++it)
				{
					const float ang = (float)it * 2.094f + (float)room;
					vec3_t		probe = {r->center[0] + cosf (ang) * 96.0f, r->center[1] + sinf (ang) * 96.0f, r->center[2]}, ispot;
					if (SV_Terrain_FindFloorNear (probe, 96.0f, ispot))
						KarstAppendEntity (lump, size, extra_items[it], ispot, turn, 0, NULL);
				}
			}
		}
		else
			for (int room = 0; room < 3; ++room)
				site_counts[room] = KarstVaultSpawnSites (layout.point[galleries[room]], start, &nav, route_cls, dist, sites[room]);
		karst_from_start = NULL;
		karst_start_nav = NULL;
		free (from_start);
		free (dist);
		Terrain_NavFree (&nav);
	}
	vec3_t occupied[41];
	int ordinary = 0, emitted = 0;
	// terrain_karst_roster caps the placed monsters (41 before the director took over the pacing)
	int roster = isfinite (karst_roster_cap.value) ? (int)CLAMP (2.0f, karst_roster_cap.value, 41.0f) : 14;
	if (all_galleries && num_rooms > 3 && roster < num_rooms * 4)
		roster = q_min (41, num_rooms * 4);
	const int regulars = roster - 2;
	const int fiends = q_min (regulars, isfinite (karst_fiends.value) ? (int)CLAMP (0.0f, karst_fiends.value, 24.0f) : 4);
	const int nroom_pool = (all_galleries && num_rooms > 3) ? num_rooms : 3;
	for (int i = 0; i < roster; ++i)
	{
		const int room = i % nroom_pool;
		const int *center = layout.point[galleries[room % 3]];
		const unsigned salt = terrain_active->seed * 1812433253u + (unsigned)i * 2246822519u;
		const char *target = i == 0 ? "karst_lower_target" : i == 1 ? "karst_upper_target" : NULL;
		const char *kind = i == 0 ? "monster_ogre" : i == 1 ? "monster_hell_knight" : regular[(salt >> 16) % (sizeof (regular) / sizeof (*regular))];
		const qboolean crawler = !target && regulars > 0 && (ordinary + 1) * fiends / regulars != ordinary * fiends / regulars;
		if (crawler)
			kind = "monster_demon1";
		else if (!target && !terrain_roster_grunts.value && !strcmp (kind, "monster_army"))
			kind = "monster_knight"; // terrain_roster_grunts 1 keeps the shotgun grunt
		if (!target)
			++ordinary;
		vec3_t spot = {0};
		qboolean found = false;
		if (sv_karst_version >= TERRAIN_KARST_VAULT_VERSION)
		{
			// Keep the marked targets in their own galleries. An ordinary
			// enemy can join another encounter if its gallery has no room.
			// (first the whole start clearing in every gallery it may use, then less of it)
			for (int level = 0; level < 3 && !found; ++level)
				for (int attempt = 0; attempt < (target ? 1 : nroom_pool) && !found; ++attempt)
				{
					const int gallery = (room + attempt) % nroom_pool;
					found = KarstVaultEncounterSpot (sites[gallery], site_counts[gallery], occupied, emitted, salt, crawler, level, spot);
				}
		}
		else
			for (int level = 0; level < 3 && !found; ++level)
				found = KarstFullEncounterSpot (center, occupied, emitted, salt, level, spot);
		if (!found && target) // the marked targets carry the mission, so they may stand in another gallery, and closer to the way in
			for (int g = 0; g < nroom_pool * 2 && !found; ++g) // a site it can walk from in any gallery first, then a ledge
				found = KarstVaultEncounterSpot (sites[(room + g) % nroom_pool], site_counts[(room + g) % nroom_pool], occupied, emitted, salt, g >= nroom_pool, 3, spot);
		if (!found)
		{
			Con_Printf ("Karst placement: no site for %s in gallery %d (%d sites)\n", kind, room, site_counts[room]);
			if (target)
			{
				free (sites);
				return false;
			}
			continue; // a cave one monster short beats no cave
		}
		if (!KarstAppendEntity (lump, size, kind, spot, ((int)(salt % 4) * 90 + turn) % 360, 1, target))
		{
			free (sites);
			return false;
		}
		VectorCopy (spot, occupied[emitted]);
		++emitted;
	}
	free (sites);
	Con_Printf ("Karst galleries: graph %d, feature mask %u, %d monsters (%d crawling fiends, terrain_karst_roster %d, %d rooms)\n", layout.graph, sv_karst_features, emitted, fiends, roster, nroom_pool);
	return true;
}

// The plain cave's monsters come from the map's own entity text: the shotgun grunts become knights there.
static const char *PlainCaveNoGrunts (const char *original)
{
	static char *text;
	if (terrain_roster_grunts.value || !original || strncmp (sv.name, "drg", 3) || !strncmp (sv.name, "drgarena", 8) || !strstr (original, "\"monster_army\""))
		return original;
	const size_t size = strlen (original) * 2 + 64;
	free (text);
	text = (char *)malloc (size);
	if (!text)
		return original;
	size_t used = 0;
	int	   n = 0;
	for (const char *c = original; *c && used + 24 < size;)
	{
		if (!strncmp (c, "\"monster_army\"", 14))
		{
			const char *with = (n++ & 1) ? "\"monster_dog\"" : "\"monster_knight\"";
			used += q_strlcpy (text + used, with, size - used);
			c += 14;
		}
		else
			text[used++] = *c++;
	}
	text[used] = 0;
	return text;
}

const char *SV_Terrain_MapEntities (const char *original)
{
	if (!sv_karst_version)
		return PlainCaveNoGrunts (original);

	static char lump[24576];
	q_strlcpy (lump, "{\"classname\" \"worldspawn\" \"message\" \"Under the Workshop: Karst Survey\"}\n", sizeof (lump));
	if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
	{
		const double began = Sys_DoubleTime ();
		if (!KarstFullEntities (lump, sizeof (lump)))
			Host_Error ("Karst galleries: failed to fit the encounter roster");
		Con_DPrintf ("Karst galleries: placed in %.0f ms\n", (Sys_DoubleTime () - began) * 1000.0);
		return lump;
	}
	const karst_spawn_t *roster = karst_roster;
	size_t count = sizeof (karst_roster) / sizeof (*karst_roster);
	int anchors[KARST_CAMPAIGN_ANCHORS][3];
	if (sv_karst_version >= TERRAIN_KARST_SLICES_VERSION)
	{
		roster = karst_slices_roster;
		count = sizeof (karst_slices_roster) / sizeof (*karst_slices_roster);
	}
	else if (sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION)
	{
		roster = karst_campaign_roster;
		count = sizeof (karst_campaign_roster) / sizeof (*karst_campaign_roster);
		Terrain_KarstCampaignAnchors (terrain_active, anchors);
	}
	else
		Terrain_KarstAnchors (terrain_active, anchors);
	vec3_t occupied[sizeof (karst_slices_roster) / sizeof (*karst_slices_roster)];
	size_t occupied_count = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const karst_spawn_t *entry = &roster[i];
		const char *classname = !terrain_roster_grunts.value && !strcmp (entry->classname, "monster_army") ? (i & 1 ? "monster_dog" : "monster_knight") : entry->classname;
		const qboolean actor = !strncmp (classname, "monster_", 8);
		int point[3];
		vec3_t spot;
		int angle = entry->angle;
		if (sv_karst_version >= TERRAIN_KARST_SLICES_VERSION)
			angle = (angle + 90 * ((terrain_active->seed - 1u) & 3)) % 360;
		KarstSpawnPoint (entry->anchor, entry->x, entry->y, anchors, point);
		if (!KarstFloor (point, actor, spot) &&
			(sv_karst_version != TERRAIN_KARST_RELIEF_VERSION || entry->anchor != KARST_LOWER ||
			 !KarstNearbyFloor (point, actor, occupied, occupied_count, spot)))
		{
			Host_Error ("Karst placement failed: %s at anchor %d offset %d %d", entry->classname, entry->anchor, entry->x, entry->y);
			return original;
		}
		if (actor && occupied_count < sizeof (occupied) / sizeof (*occupied))
		{
			VectorCopy (spot, occupied[occupied_count]);
			++occupied_count;
		}
		char text[256];
		q_snprintf (
			text, sizeof (text), "{\"classname\" \"%s\" \"origin\" \"%.2f %.2f %.2f\" \"angle\" \"%d\" \"spawnflags\" \"%d\" \"targetname\" \"%s\"}\n",
			classname, spot[0], spot[1], spot[2], angle, entry->flags, entry->target ? entry->target : "");
		if (q_strlcat (lump, text, sizeof (lump)) >= sizeof (lump))
		{
			Host_Error ("Karst entity list overflow");
			return original;
		}
	}
	return lump;
}

static void KarstActivate (void)
{
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (!ed->free && sv_karst_version >= TERRAIN_KARST_FULL_VERSION &&
			!strcmp (PR_GetString (ed->v.classname), "monster_demon1"))
			CrawlerRegister (ed, 1.0f, CLAMP (1.0f, karst_fiend_health.value, 300.0f), CLAMP (0.1f, karst_fiend_speed.value, 2.0f));
		if (ed->free || !ed->v.targetname)
			continue;
		const char *name = PR_GetString (ed->v.targetname);
		for (int target = 0; target < 2; ++target)
			if (!strcmp (name, target ? "karst_upper_target" : "karst_lower_target"))
			{
				karst_targets[target] = i;
				ed->v.effects = (int)ed->v.effects | EF_BRIGHTFIELD | EF_DIMLIGHT;
			}
	}
	if (!karst_targets[0] || !karst_targets[1])
		Host_Error ("Karst Survey requires the stock ogre and death knight");

	int anchors[KARST_CAMPAIGN_ANCHORS][3];
	if (sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION)
		Terrain_KarstCampaignAnchors (terrain_active, anchors);
	else if (sv_karst_version == TERRAIN_KARST_VERSION)
		Terrain_KarstAnchors (terrain_active, anchors);
	vec3_t spot;
	int point[3];
	KarstSpawnPoint (KARST_EXIT, 0, 0, anchors, point);
	if (!KarstFloor (point, false, spot))
	{
		// Rock, a rough floor or a kit piece can take the exact spot in any mission (Deep Hold, seed 27).
		terrain_karst_layout_t layout;
		KarstLayout (&layout);
		if (!KarstNearbyFloor (point, false, NULL, 0, spot) && !ExpeditionPad (layout.point[KARST_EXIT], 0, 0, spot))
			Host_Error ("Karst extraction has no floor near the exit");
		Con_Printf ("mission: adjusted extraction to nearby floor\n");
	}
	const char *model = UTW_LIFT_MODEL;
	SV_Precache_Model (model);
	edict_t *beacon = ED_Alloc ();
	beacon->v.classname = PR_SetEngineString ("karst_extraction");
	beacon->v.model = PR_SetEngineString (model);
	beacon->v.modelindex = SV_ModelIndex (model);
	beacon->v.effects = EF_DIMLIGHT;
	spot[2] -= 4; // KarstFloor returns a player origin 26 units above the surface
	VectorCopy (spot, beacon->v.origin);
	SV_LinkEdict (beacon, false);
	karst_beacon = NUM_FOR_EDICT (beacon);
	Con_Printf (
		"Karst Survey: targets %d and %d, extraction %d at %.0f %.0f %.0f\n", karst_targets[0], karst_targets[1], karst_beacon, spot[0], spot[1], spot[2]);
	if (KarstExpedition ())
		SV_Mission_ExpeditionSites (expedition_pump, expedition_cache);
	SV_Mission_KarstActivated (karst_targets, karst_beacon); // a hub variant may make its own objectives of them
}

int SV_Terrain_KarstComplete (void)
{
	return (sv_karst_version || karst_external) && karst_finished;
}

// A mission variant on a plain cave (sv_mission.c, the worm hunt) ends the level the way the beacon does: the
// world freezes, the result goes to every client and the hub return follows.
void SV_Terrain_MissionComplete (double started)
{
	if (karst_finished)
		return;
	karst_result_seconds = (int)CLAMP (0.0, qcvm->time - started, 86400.0);
	karst_result_total = (int)pr_global_struct->total_monsters;
	karst_result_kills = (int)pr_global_struct->killed_monsters;
	karst_external = true;
	karst_finished = KARST_COMPLETE;
	Con_Printf ("Mission complete in %d:%02d, %d/%d enemies defeated\n", karst_result_seconds / 60, karst_result_seconds % 60, karst_result_kills,
		karst_result_total);
}

static void KarstPlayerFrame (edict_t *player, int clientNumber)
{
	if (!karst_beacon || karst_finished || !svs.clients[clientNumber - 1].spawned)
		return;
	if (!karst_started)
		karst_started = qcvm->time;
	for (int i = 0; i < 2; ++i)
	{
		edict_t *target = EDICT_NUM (karst_targets[i]);
		if (!target->free && target->v.health <= 0)
		{
			karst_dead |= 1u << i;
			target->v.effects = (int)target->v.effects & ~(EF_BRIGHTFIELD | EF_DIMLIGHT);
		}
	}
	karst_dead = SV_Mission_Gate (karst_dead); // a hub variant may gate extraction on its own objective

	edict_t *beacon = EDICT_NUM (karst_beacon);
	vec3_t	 delta;
	VectorSubtract (player->v.origin, beacon->v.origin, delta);
	terrain_hit_t  sight;
	const qboolean near =
		DotProduct (delta, delta) < 72 * 72 && !Terrain_TraceBox (terrain_active, player->v.origin, vec3_origin, vec3_origin, beacon->v.origin, &sight);
	if (karst_dead == 3)
	{
		beacon->v.effects = EF_BRIGHTFIELD;
		if (near && !karst_finished)
		{
			karst_result_seconds = (int)CLAMP (0.0, qcvm->time - karst_started, 86400.0);
			karst_result_total = (int)pr_global_struct->total_monsters;
			karst_result_kills = (int)pr_global_struct->killed_monsters;
			karst_finished = KARST_COMPLETE;
			if (sv_karst_version == TERRAIN_KARST_GLACIER_VERSION && karst_finale.value && !SV_Hub_RunActive () && SV_Giant_FinaleMap ())
			{
				karst_finished = KARST_ENTERING_FINALE;
				Con_Printf ("Glacier extraction opens the Titan arena\n");
				Cbuf_AddText (va ("changelevel %s\n", SV_Giant_FinaleMap ()));
				return;
			}
			Con_Printf ("Karst Survey complete in %d:%02d, %d/%d enemies defeated\n",
				karst_result_seconds / 60, karst_result_seconds % 60, karst_result_kills, karst_result_total);
			return;
		}
	}
	const int state = 1 + (int)karst_dead + 4 * !!near;
	int		 *reported = &karst_reported[clientNumber - 1];
	if (*reported == state)
		return;
	client_t   *client = &svs.clients[clientNumber - 1];
	const char *message;
	if (karst_dead == 3 && sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		message = "Both targets defeated\nFind the beacon beyond the third gallery.";
	else if (karst_dead == 3)
		message = sv_karst_version >= TERRAIN_KARST_SLICES_VERSION ?
			"Both targets defeated\nFollow the ring gallery to extraction." :
			sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION ?
			"Both targets defeated\nFind the extraction beacon beyond the east junction." :
			"Both targets defeated\nReach the beacon beyond the lower gallery.";
	else if (near)
		message = "Extraction locked\nDefeat the two glowing targets first.";
	else if (karst_dead)
		message = karst_dead == 1 ? "Lower target defeated\nFind the glowing death knight in the upper gallery."
								  : "Upper target defeated\nFind the glowing ogre in the lower gallery.";
	else if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		message = "Karst Survey\nTake the shotgun and follow the tunnel.\nDefeat both glowing targets, then reach extraction.";
	else
		message = sv_karst_version >= TERRAIN_KARST_CAMPAIGN_VERSION ?
			"Karst Survey\nDefeat both glowing targets, then reach extraction.\nTake the shotgun. The route splits after the first cavern." :
			"Karst Survey\nDefeat both glowing targets, then reach extraction.\nTake the shotgun. Left climbs, right descends.";
	const char *variant = SV_Mission_Message (karst_dead, near);
	if (variant)
		message = variant;
	if (client->message.cursize + strlen (message) + 2 <= client->message.maxsize)
	{
		MSG_WriteByte (&client->message, svc_centerprint);
		MSG_WriteString (&client->message, message);
		*reported = state;
	}
}

/*
Called right after the map's entities spawn and before any of them think. A drg* map lists its
monsters and items at arbitrary spots; this moves them onto the generated cave floor: the player
start under the centre, items near it, monsters further out. The choice depends only on the seed.
*/
void SV_Terrain_PlaceEntities (void)
{
	if (!terrain_active || strncmp (sv.name, "drg", 3))
		return;
	const terrain_t *t = terrain_active;
	SV_Precache_Model (FLARE_MODEL); // while the map loads, so every client has it
	if (COM_FileExists (WORKSHOP_FLARE_MODEL, NULL))
		SV_Precache_Model (WORKSHOP_FLARE_MODEL);
	SV_Workshop_Precache ();
	SV_Enemies_Precache ();
	SV_Ruins_Precache ();
	SV_Kit_Precache ();
	SV_Festive_Precache ();
	SV_Kit_Spawn (t); // the lab's macro caves only: an empty socket list stands nothing
	if (sv_terrain_arena_floor != INT_MIN)
	{
		WalkNavUpdate ();
		Con_Printf ("terrain: arena, flat floor at height 0\n");
		return;
	}
	if (sv_karst_version)
	{
		KarstActivate ();
		NavUpdate (t); // the crawlers' grid too, while the map loads
		if (SV_Ruins_Place (NULL))
			WalkReset (); // the walking grid closes the buildings' cells when it is next built
		WalkNavUpdate ();
		SV_Director_MapLoad ();
		return;
	}
	uint32_t		 rng = t->seed * 747796405u + 2891336453u;
	if (!rng)
		rng = 1;
	float		start[3];
	const float player_mins[3] = {-16, -16, -24}, player_maxs[3] = {16, 16, 32};
	for (int a = 0; a < 3; ++a)
		start[a] = (float)t->origin[a] + (float)(t->size[a] * TERRAIN_CHUNK_UNITS) * 0.5f;
	terrain_hit_t hit;
	float		  below[3] = {start[0], start[1], start[2] - 768.0f};
	if (Terrain_TraceBox (t, start, player_mins, player_maxs, below, &hit) && !hit.startsolid)
		start[2] -= 768.0f * hit.fraction - 1.0f;

	int monsters = 0, items = 0, failed = 0;
	for (int i = 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free)
			continue;
		const char *name = PR_GetString (ed->v.classname);
		float		spot[3];
		if (!strncmp (name, "info_player_", 12))
		{
			VectorCopy (start, spot); // the start entity's origin is the player's origin
		}
		else if (!strncmp (name, "monster_", 8) || !strncmp (name, "item_", 5) || !strncmp (name, "weapon_", 7))
		{
			const qboolean monster = name[0] == 'm';
			float		   mins[3], maxs[3];
			VectorCopy (ed->v.mins, mins);
			VectorCopy (ed->v.maxs, maxs);
			if (maxs[0] - mins[0] < 8.0f || maxs[2] - mins[2] < 8.0f)
			{
				mins[0] = mins[1] = -16.0f;
				maxs[0] = maxs[1] = 16.0f;
				mins[2] = 0.0f;
				maxs[2] = 56.0f;
			}
			if (!PlaceFindFloor (&rng, mins, maxs, start, monster ? 450.0f : 60.0f, monster ? 4096.0f : 320.0f, spot))
			{
				++failed;
				continue;
			}
			if (monster)
				++monsters;
			else
				++items;
		}
		else
			continue;
		VectorCopy (spot, ed->v.origin);
		VectorCopy (spot, ed->v.oldorigin);
		SV_LinkEdict (ed, false);
	}
	Con_Printf ("terrain: placed %d monsters and %d items on the cave floor (%d found no spot)\n", monsters, items, failed);
	if (SV_Ruins_Place (start))
		WalkReset ();
	WalkNavUpdate (); // while the map loads rather than at the first chase
	CrawlerSpawnAll (&rng, start);
	EnemiesSpawnAll (&rng, start);
	SV_Terrain_WormMapLoad (start);
	SV_Mission_PlainActivated (start);
}

#define AXE_CHIP_COLOR 8 // palette 8..15: greys to white, reads as dust in any look
#define AXE_CHIP_COUNT 24
#define AXE_HIT_SOUND  "player/axhit2.wav"

/*
The bite took material: play the axe-hits-wall sound and throw chips out of the hole. The QuakeC
swing traces later, finds the hole and stays silent.
*/
static void SV_Terrain_AxeFeedback (edict_t *ent, const terrain_hit_t *hit, const vec3_t eye, const vec3_t forward, float reach, const vec3_t center)
{
	vec3_t org, dir;
	int	   i;
	if (hit && !hit->startsolid)
		VectorMA (eye, hit->fraction * reach, forward, org);
	else
		VectorCopy (center, org);
	VectorMA (org, -6.0f, forward, org); // start in open air

	// Skip quietly when the progs did not precache the sound
	for (i = 1; i < MAX_SOUNDS && sv.sound_precache[i]; i++)
		if (!strcmp (sv.sound_precache[i], AXE_HIT_SOUND))
		{
			SV_StartSound (ent, org, 0, AXE_HIT_SOUND, 255, 1.0f);
			break;
		}

	VectorScale (forward, -5.0f, dir); // chips come out toward the player
	SV_StartParticle (org, dir, AXE_CHIP_COLOR, AXE_CHIP_COUNT);
	VectorScale (forward, -2.0f, dir);
	SV_StartParticle (org, dir, AXE_CHIP_COLOR, AXE_CHIP_COUNT / 2);
}

/*
terrain_escape: a player pressing into a close crowd gets a lane. Ordinary walking monsters that are
in the way, and near enough to be attacking, are slid sideways a few units a frame (at most
ESCAPE_CROWD_MAX per second each), by a swept move that must stay clear of everything, keep a floor
under it and never overlap the player. Bosses, flyers, swimmers, crawlers and big bodies are left alone.
*/
#define ESCAPE_CROWD_STEP 4.0f
#define ESCAPE_CROWD_MAX  20.0f
static void Escape_CrowdLane (edict_t *ent, int num)
{
	const usercmd_t *cmd = &svs.clients[num - 1].cmd;
	if (!cmd->forwardmove && !cmd->sidemove)
		return;
	const float yaw = ent->v.v_angle[1] * M_PI / 180.0f;
	vec3_t		fwd = {cosf (yaw), sinf (yaw), 0}, right = {sinf (yaw), -cosf (yaw), 0}, want;
	for (int a = 0; a < 2; ++a)
		want[a] = fwd[a] * cmd->forwardmove + right[a] * cmd->sidemove;
	want[2] = 0;
	if (VectorNormalize (want) < 0.5f)
		return;

	int		near_count = 0, moved = 0;
	edict_t *crowd[8];
	for (int e = 1; e < qcvm->num_edicts && near_count < 8; ++e)
	{
		edict_t *m = EDICT_NUM (e);
		if (m == ent || m->free || m->v.health <= 0 || !((int)m->v.flags & FL_MONSTER))
			continue;
		vec3_t d;
		VectorSubtract (m->v.origin, ent->v.origin, d);
		if (DotProduct (d, d) < 96.0f * 96.0f && fabsf (d[2]) < 48.0f)
			crowd[near_count++] = m;
	}
	if (near_count < 2)
		return; // one monster is a fight, not a crowd
	for (int i = 0; i < near_count; ++i)
	{
		edict_t *m = crowd[i];
		const char *cls = PR_GetString (m->v.classname);
		if (m->v.movetype != MOVETYPE_STEP || !((int)m->v.flags & FL_ONGROUND) || ((int)m->v.flags & (FL_FLY | FL_SWIM)) || m->v.solid != SOLID_SLIDEBOX ||
			m->v.maxs[0] - m->v.mins[0] > 40.0f || strstr (cls, "boss") || strstr (cls, "oldone") || SV_Terrain_IsCrawlerEnt (m))
			continue;
		vec3_t d;
		VectorSubtract (m->v.origin, ent->v.origin, d);
		d[2] = 0;
		const float dist = VectorNormalize (d);
		if (dist > 64.0f || DotProduct (d, want) < 0.35f)
			continue; // not in the way of where the player is pressing
		// slide it off the line: to whichever side of the player's heading it already stands
		const float side = d[0] * want[1] - d[1] * want[0];
		vec3_t		perp = {-want[1] * (side >= 0 ? -1.0f : 1.0f), want[0] * (side >= 0 ? -1.0f : 1.0f), 0};
		// per-monster budget so a monster is eased, not shoved around forever
		int slot = -1, free_slot = 0;
		const int en = NUM_FOR_EDICT (m);
		for (int b = 0; b < ESCAPE_CROWD_N; ++b)
		{
			if (sv_terrain_escape_budget[b].ent == en)
				slot = b;
			if (sv_terrain_escape_budget[b].reset < sv_terrain_escape_budget[free_slot].reset)
				free_slot = b;
		}
		if (slot < 0)
		{
			slot = free_slot;
			if (sv_terrain_escape_budget[slot].reset > qcvm->time)
				continue; // don't evict an active budget under load
			sv_terrain_escape_budget[slot].ent = en;
			sv_terrain_escape_budget[slot].reset = 0;
		}
		if (qcvm->time >= sv_terrain_escape_budget[slot].reset)
		{
			sv_terrain_escape_budget[slot].reset = qcvm->time + 1.0;
			sv_terrain_escape_budget[slot].used = 0;
		}
		if (sv_terrain_escape_budget[slot].used >= ESCAPE_CROWD_MAX)
			continue;
		vec3_t to, down;
		VectorMA (m->v.origin, ESCAPE_CROWD_STEP, perp, to);
		trace_t slide = SV_Move (m->v.origin, m->v.mins, m->v.maxs, to, MOVE_NORMAL, m);
		if (slide.startsolid || slide.allsolid || slide.fraction < 1.0f)
			continue;
		VectorCopy (to, down);
		down[2] -= 18.0f;
		trace_t floor = SV_Move (to, m->v.mins, m->v.maxs, down, MOVE_NOMONSTERS, m);
		if (floor.startsolid || floor.fraction == 1.0f || floor.plane.normal[2] < SV_Terrain_WalkNormal ())
			continue; // no sliding off a ledge
		VectorCopy (to, m->v.origin);
		SV_LinkEdict (m, false);
		sv_terrain_escape_budget[slot].used += ESCAPE_CROWD_STEP;
		++moved;
	}
	__typeof__ (sv_terrain_vaults[0]) *vs = &sv_terrain_vaults[num];
	if (moved && qcvm->time >= vs->crowd_log_at)
	{
		vs->crowd_log_at = qcvm->time + 0.5;
		Con_DPrintf ("escape: crowd lane eased %d of %d near monsters\n", moved, near_count);
	}
}

/*
Per-player terrain abilities, run once per server frame before the player moves.
Both work from fields every progs.dat has, so they need no QuakeC support.
*/
void SV_Terrain_PlayerFrame (edict_t *ent, int num)
{
	SV_Workshop_PlayerFrame (ent, num);
	const terrain_t *t = terrain_active; // none in the duel arena, which has the ledge vault only
	if ((!t && !SV_Giant_Duel ()) || ent->free || ent->v.health <= 0 || num < 1 || num > MAX_SCOREBOARD)
		return;

	if (t && sv_karst_version)
		KarstPlayerFrame (ent, num);

	// The edict's button fields are only valid while a queued move is being run, so read the
	// client's latest command instead.
	const int buttons = svs.clients[num - 1].cmd.buttons | (ent->v.button0 ? 1 : 0) | (ent->v.button2 ? 2 : 0);

	if (t && terrain_escape.value && ent->v.movetype == MOVETYPE_WALK)
		Escape_CrowdLane (ent, num);

	// Ledge vault: hold jump against a ledge no higher than terrain_vault_height above the feet
	// and the player is lifted over its lip. Detection: blocked ahead, a walkable top a little
	// further on, and room for the body above where it stands now.
	qboolean vaulting = false;
	if (terrain_vault.value && ent->v.movetype == MOVETYPE_WALK)
	{
		__typeof__ (sv_terrain_vaults[0]) *vs = &sv_terrain_vaults[num];
		const qboolean escape = terrain_escape.value != 0.0f || SV_Giant_Duel (); // the duel is always played with it
		const qboolean jump = (buttons & 2) != 0;
		if (escape)
		{
			if (jump && !vs->jump_was)
				vs->buffer_until = qcvm->time + ESCAPE_BUFFER; // a fresh press stays live for a moment
			vs->jump_was = jump;
			if ((int)ent->v.flags & FL_ONGROUND)
				vs->ground_at = qcvm->time;
			if (!jump && vs->until > qcvm->time && vs->buffer_until <= qcvm->time)
				Con_DPrintf ("escape: mantle cancelled (jump released)\n");
		}
		// A buffered tap can start a climb. Once it starts, release cancels the assist.
		if (!jump && !(escape && vs->buffer_until > qcvm->time))
			vs->until = 0;
		if (vs->until > qcvm->time && (jump || escape))
		{
			vaulting = true;
			ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
			if (ent->v.origin[2] < vs->top_z)
			{
				ent->v.velocity[0] = vs->dir[0] * 40.0f;
				ent->v.velocity[1] = vs->dir[1] * 40.0f;
				ent->v.velocity[2] = 260.0f;
			}
			else
			{
				ent->v.velocity[0] = vs->dir[0] * 190.0f;
				ent->v.velocity[1] = vs->dir[1] * 190.0f;
				ent->v.velocity[2] = 40.0f;
				// Carry across the checked lip instead of dropping the assist at its edge.
				const float remaining = (vs->landing_xy[0] - ent->v.origin[0]) * vs->dir[0] +
					(vs->landing_xy[1] - ent->v.origin[1]) * vs->dir[1];
				if (!escape || remaining <= 4)
				{
					vs->until = 0;
					vs->next = qcvm->time + 0.3;
				}
			}
		}
		else if ((jump || (escape && vs->buffer_until > qcvm->time)) && qcvm->time >= vs->next &&
				 (!escape || (qcvm->time - vs->ground_at <= ESCAPE_COYOTE && ent->v.velocity[2] <= 270.0f))) // escape: no climbing from the air
		{
			vs->until = 0;
			const char *why = "no wall";
			// Aim first; escape also tries the way the player is sliding and a glancing angle either side.
			float yaws[4];
			int	  ndirs = 1;
			yaws[0] = ent->v.v_angle[1] * M_PI / 180.0f;
			if (escape)
			{
				if (ent->v.velocity[0] * ent->v.velocity[0] + ent->v.velocity[1] * ent->v.velocity[1] > 60.0f * 60.0f)
					yaws[ndirs++] = atan2f (ent->v.velocity[1], ent->v.velocity[0]);
				yaws[ndirs++] = yaws[0] + 0.61f; // about 35 degrees
				yaws[ndirs++] = yaws[0] - 0.61f;
			}
			for (int di = 0; di < ndirs && !vs->until; ++di)
			{
				const float yaw = yaws[di];
				vec3_t		dir = {cosf (yaw), sinf (yaw), 0}, ahead;
				VectorMA (ent->v.origin, escape ? 32.0f : 26.0f, dir, ahead);
				trace_t wall = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, ahead, MOVE_NOMONSTERS, ent);
				if (wall.fraction >= 1.0f || wall.startsolid)
					continue;
				why = "no ledge";
				for (float reach = 24.0f; !vs->until && reach <= 64.0f; reach += 8.0f)
				{
					vec3_t top, bottom, above;
					VectorMA (ent->v.origin, reach, dir, top);
					VectorCopy (top, bottom);
					top[2] += CLAMP (20.0f, terrain_vault_height.value, 144.0f);
					bottom[2] += 19.0f; // anything lower is an ordinary step
					trace_t ledge = SV_Move (top, ent->v.mins, ent->v.maxs, bottom, MOVE_NOMONSTERS, ent);
					if (ledge.startsolid || ledge.allsolid || ledge.fraction == 1.0f || ledge.plane.normal[2] < SV_Terrain_WalkNormal ())
						continue;
					VectorCopy (ent->v.origin, above);
					above[2] = ledge.endpos[2] + 2.0f;
					const int sweep = escape ? MOVE_NORMAL : MOVE_NOMONSTERS;
					trace_t rise = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, above, sweep, ent);
					if (rise.fraction < 1.0f || rise.startsolid)
					{
						why = "no headroom";
						continue;
					}
					// A floor behind a thin wall is not a ledge. Sweep the whole body across the lip.
					vec3_t landing = {ledge.endpos[0], ledge.endpos[1], above[2]};
					trace_t across = SV_Move (above, ent->v.mins, ent->v.maxs, landing, sweep, ent);
					if (across.startsolid || across.allsolid || across.fraction < 1.0f)
					{
						why = "blocked across lip";
						continue;
					}
					vs->top_z = above[2];
					vs->dir[0] = dir[0];
					vs->dir[1] = dir[1];
					vs->until = qcvm->time + 0.25 + (above[2] - ent->v.origin[2]) / 200.0;
					vs->landing_xy[0] = landing[0];
					vs->landing_xy[1] = landing[1];
					if (jump)
						vs->buffer_until = 0;
					Con_DPrintf ("terrain: vault %.0f up\n", above[2] - ent->v.origin[2]);
					if (escape)
						Con_DPrintf ("escape: mantle ok %.0f up via %s\n", above[2] - ent->v.origin[2], di == 0 ? "aim" : "glance");
				}
			}
			if (escape && !vs->until && jump && qcvm->time >= vs->log_at)
			{
				vs->log_at = qcvm->time + 0.5;
				Con_DPrintf ("escape: mantle refused: %s\n", why);
			}
		}
	}

	if (!t)
		return;
	if (!vaulting && terrain_jetpack.value && (buttons & 2) && !((int)ent->v.flags & FL_ONGROUND) && ent->v.movetype == MOVETYPE_WALK)
	{
		const float top = terrain_jetpack_speed.value;
		if (ent->v.velocity[2] < top)
			ent->v.velocity[2] = q_min (top, ent->v.velocity[2] + terrain_jetpack_thrust.value * (float)host_frametime);
	}

	if ((buttons & 1) && SV_Mission_WantsImpacts () && ((int)ent->v.weapon == IT_AXE || (int)ent->v.weapon == IT_LIGHTNING))
	{
		vec3_t forward, right, up, eye;
		AngleVectors (ent->v.v_angle, forward, right, up);
		VectorAdd (ent->v.origin, ent->v.view_ofs, eye);
		SV_Mission_MeleeCheck (ent, eye, forward);
	}

	if (terrain_axedig.value && (buttons & 1) && (int)ent->v.weapon == IT_AXE && qcvm->time >= sv_terrain_next_dig[num])
	{
		const float reach = 96.0f, zero[3] = {0, 0, 0};
		vec3_t		forward, right, up, eye, end;
		AngleVectors (ent->v.v_angle, forward, right, up);
		VectorAdd (ent->v.origin, ent->v.view_ofs, eye);
		VectorMA (eye, reach, forward, end);
		// Bite where the view ray meets the terrain; when it meets nothing (a ledge below eye level
		// is what blocks the player), bite the space straight ahead anyway.
		terrain_hit_t hit;
		vec3_t		  center;
		float		  ahead = 40.0f;
		const qboolean hit_valid = Terrain_TraceBox (t, eye, zero, zero, end, &hit) ? true : false;
		if (hit_valid)
			ahead = (hit.startsolid ? 0.0f : hit.fraction * reach) + 20.0f;
		VectorMA (eye, ahead, forward, center);
		center[2] -= 6.0f; // keeps the floor of a dug passage near foot level
		// Only every few swings bite. One that finds nothing to dig keeps its turn for the next.
		const qboolean bites = ++sv_terrain_dig_swings[num] >= (int)terrain_axeswings.value;
		const int	   changed = bites ? SV_Terrain_Edit (TERRAIN_OP_DIG, center, 52.0f) : 0;
		if (changed > 0)
			sv_terrain_dig_swings[num] = 0;
		if (bites)
			Con_DPrintf ("terrain: axe bite at %.0f %.0f %.0f changed %d samples\n", center[0], center[1], center[2], changed);
		if (changed > 0 && terrain_axefx.value)
			SV_Terrain_AxeFeedback (ent, hit_valid ? &hit : NULL, eye, forward, reach, center);
		sv_terrain_next_dig[num] = qcvm->time + 0.5; // the length of an axe swing
	}
}

/*
Explosions dig. QuakeC announces one by broadcasting svc_temp_entity, an explosion type and three
coordinates, whoever caused it; the Write builtins pass each broadcast value through here.
kind: 0 byte, 1 coord, anything else resets.
*/
void SV_Terrain_SniffWrite (int dest, int kind, float value)
{
	if (!terrain_active || dest != MSG_BROADCAST)
		return;
	if (kind == 0 && sv_terrain_sniff_state == 0 && (int)value == svc_temp_entity)
		sv_terrain_sniff_state = 1;
	else if (kind == 0 && sv_terrain_sniff_state == 1 && ((int)value == TE_EXPLOSION || (int)value == TE_TAREXPLOSION || (int)value == TE_EXPLOSION2))
	{
		sv_terrain_sniff_state = 2;
		sv_terrain_sniff_count = 0;
	}
	else if (kind == 1 && sv_terrain_sniff_state == 2)
	{
		sv_terrain_sniff_pos[sv_terrain_sniff_count++] = value;
		if (sv_terrain_sniff_count == 3)
		{
			sv_terrain_sniff_state = 0;
			if (terrain_blast.value > 0.0f)
				SV_Terrain_Edit (TERRAIN_OP_DIG, sv_terrain_sniff_pos, terrain_blast.value);
			SV_Mission_Impact (sv_terrain_sniff_pos);
		}
	}
	else if (kind == 0 && sv_terrain_sniff_state == 1 && ((int)value == TE_GUNSHOT || (int)value == TE_SPIKE || (int)value == TE_SUPERSPIKE) &&
			 SV_Mission_WantsImpacts ())
	{
		// a bullet or nail hit something: the drill holdout's ice traps break on any shot (sv_mission.c)
		sv_terrain_sniff_state = 3;
		sv_terrain_sniff_count = 0;
	}
	else if (kind == 1 && sv_terrain_sniff_state == 3)
	{
		sv_terrain_sniff_pos[sv_terrain_sniff_count++] = value;
		if (sv_terrain_sniff_count == 3)
		{
			sv_terrain_sniff_state = 0;
			SV_Mission_Impact (sv_terrain_sniff_pos);
		}
	}
	else
		sv_terrain_sniff_state = 0;
}

// The burn fraction and settled origin travel in ordinary entity snapshots, so
// late observers and demo playback see the same state as the original thrower.
void SV_Terrain_UpdateFlare (edict_t *flare)
{
	if (flare->v.frame <= 0 || strcmp (PR_GetString (flare->v.classname), "terrain_flare"))
		return;
	const double duration = CLAMP (0.0, terrain_flare_burn.value, 3600.0);
	const double age = q_max (0.0, qcvm->time - flare->v.ltime);
	flare->v.frame = duration > 0 && age < duration ? ceil (255.0 * (1.0 - age / duration)) : 0;
}

static void SV_Terrain_MakeFlareRoom (void)
{
	edict_t *oldest = NULL, *oldest_lit = NULL;
	int count = 0, lit = 0;
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *e = EDICT_NUM (i);
		if (e->free || !((int)e->v.effects & EF_TERRAIN_FLARE) || strcmp (PR_GetString (e->v.classname), "terrain_flare"))
			continue;
		++count;
		if (!oldest || e->v.ltime < oldest->v.ltime)
			oldest = e;
		if (e->v.frame > 0)
		{
			++lit;
			if (!oldest_lit || e->v.ltime < oldest_lit->v.ltime)
				oldest_lit = e;
		}
	}
	if (lit >= MAX_FLARE_LIGHTS)
		oldest_lit->v.frame = 0;
	if (count >= MAX_FLARE_ENTITIES)
		ED_Free (oldest);
}

static qboolean SV_Terrain_Precached (const char *model)
{
	for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], model))
			return true;
	return false;
}

int SV_Terrain_ThrowFlare (edict_t *player, const float origin[3], const float velocity[3])
{
	const char *model = COM_FileExists (WORKSHOP_FLARE_MODEL, NULL) && SV_Terrain_Precached (WORKSHOP_FLARE_MODEL) ? WORKSHOP_FLARE_MODEL : FLARE_MODEL;
	if (!SV_Terrain_Precached (model))
	{
		Con_Printf ("terrain_flare: the flare model is not precached on this map\n");
		return 0;
	}
	SV_Terrain_MakeFlareRoom ();
	edict_t *flare = ED_Alloc ();
	flare->v.classname = PR_SetEngineString ("terrain_flare");
	flare->v.movetype = MOVETYPE_BOUNCE;
	flare->v.solid = SOLID_NOT;
	flare->v.model = PR_SetEngineString (model);
	flare->v.modelindex = SV_ModelIndex (model);
	flare->v.effects = EF_TERRAIN_FLARE;
	flare->v.ltime = qcvm->time;
	flare->v.frame = terrain_flare_burn.value > 0 ? 255 : 0;
	flare->v.owner = EDICT_TO_PROG (player);
	VectorCopy (origin, flare->v.origin);
	VectorCopy (velocity, flare->v.velocity);
	flare->v.avelocity[0] = 300.0f; // tumbles end over end
	flare->v.avelocity[1] = 120.0f;
	SV_LinkEdict (flare, false);
	return 1;
}

static void SV_Terrain_Flare_f (void)
{
	if (!terrain_active || !sv.active || !sv_player)
	{
		Con_Printf ("terrain_flare: needs a terrain and a local server\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	edict_t *player = sv_player;
	vec3_t	 forward, right, up, origin, velocity;
	AngleVectors (player->v.v_angle, forward, right, up);
	for (int i = 0; i < 3; ++i)
	{
		origin[i] = player->v.origin[i] + player->v.view_ofs[i] + forward[i] * 12.0f;
		velocity[i] = forward[i] * 650.0f + up[i] * 120.0f + player->v.velocity[i] * 0.5f;
	}
	SV_Terrain_ThrowFlare (player, origin, velocity);
	PR_SwitchQCVM (NULL);
}

/*
terrain_ents
Lists the monsters with where they stand relative to the terrain; the scripted check reads it.
*/
// Debug: every monster hunts the first player now, seen or not, so footing can be measured.
static void SV_Terrain_Wake_f (void)
{
	if (!terrain_active || !sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	dfunction_t *found = ED_FindFunction ("FoundTarget");
	int			 woke = 0;
	for (int i = svs.maxclients + 1; found && i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free || ed->v.health <= 0 || !((int)ed->v.flags & FL_MONSTER) || ed->v.enemy)
			continue;
		ed->v.enemy = EDICT_TO_PROG (EDICT_NUM (1));
		pr_global_struct->self = EDICT_TO_PROG (ed);
		pr_global_struct->time = qcvm->time;
		PR_ExecuteProgram (found - qcvm->functions);
		++woke;
	}
	Con_Printf ("terrain_wake: %d monsters\n", woke);
	PR_SwitchQCVM (NULL);
}

static void SV_Terrain_Ents_f (void)
{
	if (!terrain_active || !sv.active)
	{
		Con_Printf ("terrain_ents: needs a terrain and a local server\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	const float *player = EDICT_NUM (1)->v.origin;
	for (int i = 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free || (strncmp (PR_GetString (ed->v.classname), "monster_", 8) && strcmp (PR_GetString (ed->v.classname), "terrain_flare")))
			continue;
		const float *o = ed->v.origin;
		const float	 d[3] = {o[0] - player[0], o[1] - player[1], o[2] - player[2]};
		terrain_crawler_t *cr = CrawlerFind (ed);
		if (cr)
		{
			float low[3];
			VectorMA (o, 24.0f - cr->feet, cr->normal, low);
			const int cell = nav_dist ? NavIndex (terrain_active, low) : -1;
			Con_Printf (
				"terrain_crawler: %d attached %d cell %d mask %d normal %.1f %.1f %.1f stall %.1f dbg %d\n", i, cr->attached, cell < 0 ? -1 : nav_dist[cell],
				cell < 0 ? -1 : nav_air[cell], cr->normal[0], cr->normal[1], cr->normal[2], qcvm->time - cr->stall_since, cr->dbg);
		}
		Con_Printf (
			"terrain_ent: %d %s origin %.0f %.0f %.0f health %.0f onground %d overlap %d dist %.0f route %d\n", i, PR_GetString (ed->v.classname), o[0], o[1],
			o[2], ed->v.health, ((int)ed->v.flags & FL_ONGROUND) != 0, Terrain_BoxOverlaps (terrain_active, o, ed->v.mins, ed->v.maxs),
			sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), ed->v.health > 0 && ((int)ed->v.flags & FL_MONSTER) ? WalkSteps (ed, EDICT_NUM (1)) : -1);
	}
	Con_Printf ("terrain_nav: mode %d shell %d seeds %d reached %d field %.2f ms pounces %d\n", (int)terrain_crawler_nav.value, nav_stats[0], nav_stats[1], nav_stats[2], nav_ms, nav_stats[3]);
	Con_Printf (
		"terrain_steps: ok %d blocked %d edge %d footing %d (mid %d corners %d) crawlers %d\n", sv_terrain_step_stats[0], sv_terrain_step_stats[1],
		sv_terrain_step_stats[2], sv_terrain_step_stats[3], sv_terrain_step_stats[4], sv_terrain_step_stats[5], sv_terrain_num_crawlers);
	SV_Enemies_Report ();
	SV_Ruins_Report ();
	PR_SwitchQCVM (NULL);
}

/*
==============================================================================

NETSYNC

A client's copy of the cave is the seed's cave plus the op log replayed in order. Each spawned
client of this engine (the pinned QSVR protocol) gets the region's parameters once, then every op
it has not had yet, as hidden stuffed commands on its reliable channel: ordered, never lost, and a
plain Quake client simply never receives them. The op stream carries the index of its first op,
so a client can tell when it has missed or repeated one.

==============================================================================
*/
// as many ops as fit a stuffed command (the client takes up to 2047 characters) with room for the header
#define TERRAIN_OPS_PER_COMMAND ((2047 - 64) / (2 * TERRAIN_OP_BYTES))
static struct
{
	qboolean live, need_init, result_sent;
	unsigned epoch;
	int		 ops;
} sv_terrain_sent[MAX_SCOREBOARD];

static qboolean SV_Terrain_Stuff (client_t *client, const char *command)
{
	sizebuf_t *msg = &client->message;
	const int  need = (int)strlen (command) + 2;					  // svc_stufftext and the terminator
	if (msg->overflowed || msg->cursize + need > msg->maxsize / 2)	  // leave half for everything else
		return false;
	MSG_WriteByte (msg, svc_stufftext);
	MSG_WriteString (msg, command);
	return !msg->overflowed;
}

void SV_Terrain_SendToClient (client_t *client)
{
	const int slot = (int)(client - svs.clients);
	if (slot < 0 || slot >= MAX_SCOREBOARD)
		return;
	SV_Objective_SendToClient (client); // first: small, and on every map (hub and Titan too), cave or not
	__typeof__ (sv_terrain_sent[0]) *sent = &sv_terrain_sent[slot];
	if (!client->active || !client->spawned || !client->netconnection || client->protocol_qsvr != QSVR_PROTOCOL_PINNED)
	{
		sent->live = false;
		return;
	}
	if (!sent->live)
	{
		sent->live = true;
		sent->need_init = true;
		karst_reported[slot] = 0;
	}
	char command[2048];
	if (sent->need_init || sent->epoch != terrain_epoch)
	{
		const terrain_t *t = terrain_active;
		if (t)
		{
			char recipe[104] = "";
			if (sv_karst_version == TERRAIN_KARST_VAULT_VERSION)
				q_snprintf (recipe, sizeof (recipe), " %d %016llx %d %d %d %d %d %u %d %d %d %d", sv_karst_version, (unsigned long long)sv_terrain_base_hash,
					sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE], sv_karst_features,
					sv_vault[VAULT_HEIGHT], sv_vault[VAULT_ARCHES], sv_vault[VAULT_BRIDGES], sv_vault[VAULT_FRACTURE]);
			else if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
				// a crew cave goes out as its own recipe, so a client without it refuses the cave instead of building recipe 7
				q_snprintf (recipe, sizeof (recipe), " %d %016llx %d %d %d %d %d %u",
					SV_Terrain_MacroWire () ? TERRAIN_KARST_MACRO_VERSION :
					(sv_karst_features & KARST_GLACIER_ATRIUM) ? TERRAIN_KARST_ATRIUM_VERSION :
					(sv_karst_features & KARST_GLACIER_ROOMS) ? TERRAIN_KARST_GLACIER_CREW_VERSION : sv_karst_version, (unsigned long long)sv_terrain_base_hash,
					sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE], sv_karst_features);
			else if (sv_karst_version == TERRAIN_KARST_RELIEF_VERSION)
				q_snprintf (recipe, sizeof (recipe), " %d %016llx %d %d %d %d %d", sv_karst_version, (unsigned long long)sv_terrain_base_hash,
					sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE]);
			else if (sv_karst_version)
				q_snprintf (recipe, sizeof (recipe), " %d %016llx", sv_karst_version, (unsigned long long)sv_terrain_base_hash);
			q_snprintf (
				command, sizeof (command), "//terrain_init %u %d %d %d %d %d %d %d %.4f%s", t->seed, t->origin[0], t->origin[1], t->origin[2], t->size[0],
				t->size[1], t->size[2], sv_terrain_ice_used ? 1 : 0, t->walk_normal, recipe);
			// the arena's floor only for an arena, so clients from before it still get every cave
			if (sv_terrain_arena_floor != INT_MIN)
				q_strlcat (command, va (" %d", sv_terrain_arena_floor), sizeof (command));
			q_strlcat (command, "\n", sizeof (command));
		}
		else
			q_strlcpy (command, "//terrain_init none\n", sizeof (command));
		if (!SV_Terrain_Stuff (client, command))
			return;
		sent->need_init = false;
		sent->epoch = terrain_epoch;
		sent->ops = 0;
		sent->result_sent = false;
	}
	while (terrain_active && sent->ops < sv_terrain_num_ops)
	{
		const int count = q_min (TERRAIN_OPS_PER_COMMAND, sv_terrain_num_ops - sent->ops);
		int		  len = q_snprintf (command, sizeof (command), "//terrain_ops %d %d ", sent->ops, TERRAIN_OP_BYTES);
		for (int i = 0; i < count; ++i)
		{
			uint8_t packed[TERRAIN_OP_BYTES];
			Terrain_OpPack (&sv_terrain_ops[sent->ops + i], packed);
			for (int b = 0; b < TERRAIN_OP_BYTES && len + 3 < (int)sizeof (command); ++b)
				len += q_snprintf (command + len, sizeof (command) - len, "%02x", packed[b]);
		}
		q_strlcpy (command + len, "\n", sizeof (command) - len);
		if (!SV_Terrain_Stuff (client, command))
			return; // the rest goes in a later frame
		sent->ops += count;
	}
	if ((sv_karst_version || karst_external) && karst_finished == KARST_COMPLETE && !sent->result_sent)
	{
		q_snprintf (command, sizeof (command), "//karst_result %d %d %d\n", karst_result_seconds, karst_result_kills, karst_result_total);
		if (client->message.cursize + strlen (command) + 3 > client->message.maxsize / 2)
			return;
		MSG_WriteByte (&client->message, svc_intermission);
		if (SV_Terrain_Stuff (client, command))
			sent->result_sent = true;
	}
}

/*
terrain_dig_at / terrain_fill_at [x y z] [radius]
Applies one sphere op at a point on the server console, which has no view to aim with (for tests of a
dedicated server). Without a point, at the first player's feet. Radius is in Quake units, default 56.
*/
static void SV_Terrain_EditAt (int kind)
{
	if (!terrain_active || !sv.active)
	{
		Con_Printf ("no terrain here\n");
		return;
	}
	float pos[3] = {0, 0, 0}, radius = 56.0f;
	if (Cmd_Argc () >= 4)
	{
		for (int i = 0; i < 3; ++i)
			pos[i] = (float)atof (Cmd_Argv (1 + i));
		if (Cmd_Argc () > 4)
			radius = (float)atof (Cmd_Argv (4));
	}
	else
	{
		int i;
		for (i = 0; i < svs.maxclients; ++i)
			if (svs.clients[i].active && svs.clients[i].spawned && svs.clients[i].edict)
				break;
		if (i == svs.maxclients)
		{
			Con_Printf ("no player to dig at; give a point\n");
			return;
		}
		VectorCopy (svs.clients[i].edict->v.origin, pos);
		if (Cmd_Argc () > 1)
			radius = (float)atof (Cmd_Argv (1));
	}
	Con_Printf ("terrain: %s at %.0f %.0f %.0f r=%g changed %d samples\n", kind == TERRAIN_OP_DIG ? "dig" : "fill", pos[0], pos[1], pos[2], radius, SV_Terrain_Edit (kind, pos, radius));
}

static void SV_Terrain_DigAt_f (void)
{
	SV_Terrain_EditAt (TERRAIN_OP_DIG);
}

static void SV_Terrain_FillAt_f (void)
{
	SV_Terrain_EditAt (TERRAIN_OP_FILL);
}

// terrain_hash: the server's cave hash and op count now, to compare with a client's terrain_clhash / probe line.
static void SV_Terrain_Hash_f (void)
{
	Con_Printf (
		"terrain_hash: server %016llx ops %d\n", terrain_active ? (unsigned long long)Terrain_Hash (terrain_active) : 0ull,
		terrain_active ? sv_terrain_num_ops : 0);
}

// True once every client that can be sent the Karst result has been sent it (also with no clients).
qboolean SV_Terrain_KarstResultsSent (void)
{
	for (int i = 0; i < svs.maxclients; ++i)
		if (sv_terrain_sent[i].live && !sv_terrain_sent[i].result_sent)
			return false;
	return true;
}

// Debug: ends the Karst Survey the way reaching the beacon does (for tests that cannot play it).
static void SV_Karst_Finish_f (void)
{
	if (sv.active && !karst_finished && !sv_karst_version && SV_Mission_Type () == MISSION_WORM)
	{
		// the worm hunt has no Karst beacon: end it the way its drop point does
		const qboolean worm_switched = !qcvm;
		if (worm_switched)
			PR_SwitchQCVM (&sv.qcvm);
		SV_Terrain_MissionComplete (0);
		if (worm_switched)
			PR_SwitchQCVM (NULL);
		Con_Printf ("Mission ended by karst_finish\n");
		return;
	}
	if (!sv.active || !sv_karst_version || !karst_beacon || karst_finished)
	{
		Con_Printf ("karst_finish: no Karst Survey running\n");
		return;
	}
	const qboolean switched = !qcvm; // a dedicated server's console has no QuakeC VM selected
	if (switched)
		PR_SwitchQCVM (&sv.qcvm);
	karst_result_seconds = (int)CLAMP (0.0, qcvm->time - karst_started, 86400.0);
	karst_result_total = (int)pr_global_struct->total_monsters;
	karst_result_kills = (int)pr_global_struct->killed_monsters;
	if (switched)
		PR_SwitchQCVM (NULL);
	karst_finished = 1;
	Con_Printf ("Karst Survey ended by karst_finish\n");
}

static void SV_Karst_Features_f (void)
{
	static const struct { const char *name; unsigned bit; } options[] = {
		{"graph", KARST_FULL_GRAPH}, {"galleries", KARST_FULL_GALLERIES}, {"bends", KARST_FULL_BENDS},
		{"pockets", KARST_FULL_POCKETS}, {"cover", KARST_FULL_COVER}, {"bypasses", KARST_FULL_BYPASSES},
	};
	unsigned mask = KarstFeatureMask ();
	for (int i = 1; i < Cmd_Argc (); ++i)
	{
		const char *arg = Cmd_Argv (i);
		if (!strcmp (arg, "all") || !strcmp (arg, "none"))
		{
			mask = !strcmp (arg, "all") ? KARST_FULL_ALL : 0;
			continue;
		}
		size_t j = 0;
		if (*arg == '+' || *arg == '-')
		{
			for (; j < sizeof (options) / sizeof (*options); ++j)
				if (!strcmp (arg + 1, options[j].name))
					break;
		}
		else
			j = sizeof (options) / sizeof (*options);
		if (j == sizeof (options) / sizeof (*options))
		{
			Con_Printf ("karst_features: use all, none, or +/- graph galleries bends pockets cover bypasses\n");
			return;
		}
		mask = *arg == '+' ? mask | options[j].bit : mask & ~options[j].bit;
	}
	Cvar_SetValueQuick (&karst_features, (float)mask);
	Con_Printf ("Karst features for next map (%u):", mask);
	for (size_t i = 0; i < sizeof (options) / sizeof (*options); ++i)
		Con_Printf (" %c%s", mask & options[i].bit ? '+' : '-', options[i].name);
	Con_Printf ("\n");
}

static void SV_Karst_Rebuild_f (void)
{
	if (sv.active && terrain_active && sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		Cbuf_AddText ("restart noload\n");
}

static void SV_Karst_Next_f (void)
{
	if (!sv.active || !terrain_active || sv_karst_version < TERRAIN_KARST_FULL_VERSION)
		return;
	const unsigned seed = terrain_active->seed;
	Cvar_SetValueQuick (&terrain_seed, seed >= 80 ? 1 : seed + 1);
	SV_Karst_Rebuild_f ();
}

/*
terrain_spawnenemy <saucer|yeti|robotN|crawler> [distance] | <kind> x y z [yaw]
(robot0 Floyd, robot1 the walker, robot2 the elf on the hover disc), or any monster_* of the progs
Debug: puts one of the cave's enemies (or a plain progs monster) in front of the local player, on the
floor (a saucer above it), or exactly at x y z.
*/
static void SV_Terrain_SpawnEnemy_f (void)
{
	if (!terrain_active || !sv.active || !sv_player || Cmd_Argc () < 2)
	{
		Con_Printf ("terrain_spawnenemy <saucer|yeti|robot0-2> [distance]: needs a terrain and a local server\n");
		return;
	}
	static const char *const names[3] = {"saucer", "yeti", "robot"}, *const hosts[3] = {"scrag", "shambler", "enforcer"};
	static const char *const spawn[3] = {"monster_wizard", "monster_shambler", "monster_enforcer"};
	const int	crawler = !strcmp (Cmd_Argv (1), "crawler"); // a fiend that climbs
	const int	plain = crawler || !strncmp (Cmd_Argv (1), "monster_", 8); // the progs' own, as it is
	const int	kind = plain ? 1 : !strcmp (Cmd_Argv (1), "yeti") ? 1 : !strncmp (Cmd_Argv (1), "robot", 5) ? 2 : 0;
	const int	robot = kind == 2 ? CLAMP (0, atoi (Cmd_Argv (1) + 5), 2) : 0; // robot0, robot1, robot2 (no look: it stays an enforcer)
	const float distance = Cmd_Argc () == 3 ? (float)atof (Cmd_Argv (2)) : 200.0f;
	const int	absolute = Cmd_Argc () >= 5; // terrain_spawnenemy <kind> x y z [yaw]: exactly there
	PR_SwitchQCVM (&sv.qcvm);
	const char	*classname = crawler ? "monster_demon1" : plain ? Cmd_Argv (1) : spawn[kind];
	dfunction_t *func = ED_FindFunction (classname);
	if (func)
	{
		vec3_t forward, right, up, spot, below;
		vec3_t flat = {0, sv_player->v.v_angle[1], 0};
		AngleVectors (flat, forward, right, up);
		VectorMA (sv_player->v.origin, distance, forward, spot);
		VectorCopy (spot, below);
		below[2] -= 512.0f;
		const vec3_t  mins = {-32, -32, -24}, maxs = {32, 32, 64};
		const trace_t tr = SV_Move (spot, (float *)mins, (float *)maxs, below, MOVE_NOMONSTERS, sv_player);
		if (!tr.startsolid)
			VectorCopy (tr.endpos, spot);
		if (!kind)
			spot[2] += 64.0f;
		if (absolute)
			for (int a = 0; a < 3; ++a)
				spot[a] = (float)atof (Cmd_Argv (2 + a));
		edict_t *ed = ED_Alloc ();
		ed->v.classname = PR_SetEngineString (plain ? (func->s_name ? PR_GetString (func->s_name) : "monster") : spawn[kind]);
		VectorCopy (spot, ed->v.origin);
		ed->v.angles[1] = Cmd_Argc () >= 6 ? (float)atof (Cmd_Argv (5)) : anglemod (sv_player->v.v_angle[1] + 180.0f); // facing the player
		pr_global_struct->self = EDICT_TO_PROG (ed);
		PR_ExecuteProgram (func - qcvm->functions);
		if (!ed->free && crawler)
			CrawlerRegister (ed, 1.0f, CLAMP (1.0f, karst_fiend_health.value, 300.0f), CLAMP (0.1f, karst_fiend_speed.value, 2.0f));
		if (!ed->free && !plain && !SV_Enemies_Adopt (ed, kind + robot))
			Con_Printf ("terrain_spawnenemy: no %s look here, it stays a %s\n", names[kind], hosts[kind]);
	}
	PR_SwitchQCVM (NULL);
}

/*
terrain_nav_check
Debug: compares the crawlers' grid, kept up to date edit by edit, with one built from scratch.
*/
static void SV_Terrain_NavCheck_f (void)
{
	if (!terrain_active || !sv.active || !nav_air)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	NavUpdate (terrain_active);
	int wrong = 0, i = 0;
	for (int z = 0; z < nav_dim[2]; ++z)
		for (int y = 0; y < nav_dim[1]; ++y)
			for (int x = 0; x < nav_dim[0]; ++x, ++i)
				wrong += nav_air[i] != NavAirCell (terrain_active, x, y, z, i);
	Con_Printf ("terrain_nav_check: %d of %d cells differ after %d edits (seen %d); field %.1f ms over its frames, %d cells\n", wrong, i, sv_terrain_num_ops, nav_ops_seen, nav_ms, nav_stats[2]);
	PR_SwitchQCVM (NULL);
}

/*
terrain_clearmonsters [all]
Debug: removes the map's monsters (with "all", the cave's own saucers and yetis too), for tests
and pictures.
*/
static void SV_Terrain_ClearMonsters_f (void)
{
	if (!sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	int removed = 0;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t		  *ed = EDICT_NUM (e);
		const qboolean all = !strcmp (Cmd_Argv (1), "all");
		if (ed->free || !((int)ed->v.flags & FL_MONSTER) ||
			(!all && (SV_Enemies_IsSaucer (ed) || !strcmp (PR_GetString (ed->v.model), "progs/workshop/yeti.mdl"))))
			continue;
		ED_Free (ed);
		++removed;
	}
	sv_terrain_num_crawlers = 0;
	Con_Printf ("terrain_clearmonsters: %d removed\n", removed);
	PR_SwitchQCVM (NULL);
}

/*
Support for the spawn director (sv_director.c). All read-only views of state kept here, plus the two
places the director has to touch the crawlers and the stuck test.
*/
terrain_nav_t *SV_Terrain_DirectorNav (unsigned *version)
{
	if (!WalkNavUpdate ())
		return NULL;
	if (version)
		*version = walk_nav_version;
	return &walk_nav;
}

// The Karst mission: the glacier etc. version (0: not a mission), the mask of defeated targets, the two
// targets' and the beacon's edict numbers; returns the version.
int SV_Terrain_KarstState (unsigned *dead, int targets[2], int *beacon)
{
	if (dead)
		*dead = karst_dead;
	if (targets)
	{
		targets[0] = karst_targets[0];
		targets[1] = karst_targets[1];
	}
	if (beacon)
		*beacon = karst_beacon;
	return sv_karst_version >= TERRAIN_KARST_FULL_VERSION && karst_beacon ? sv_karst_version : 0;
}

// Seconds the engine's stuck test (SV_Terrain_MoveToGoal) has been finding this walker stuck; 0 when it is not.
double SV_Terrain_StuckFor (const edict_t *ent)
{
	const int num = NUM_FOR_EDICT ((edict_t *)ent);
	if (!walk_progress || num >= walk_progress_cap)
		return 0.0;
	const walk_progress_t *wp = &walk_progress[num];
	if (!wp->stuck_since || qcvm->time > wp->stuck_last + 6.0)
		return 0.0;
	return qcvm->time - wp->stuck_since;
}

void SV_Terrain_StuckClear (const edict_t *ent)
{
	const int num = NUM_FOR_EDICT ((edict_t *)ent);
	if (walk_progress && num < walk_progress_cap)
		walk_progress[num].stuck_since = walk_progress[num].stuck_last = 0.0;
}

// A surface crawler's seconds without headway toward its enemy (0 when it is not one).
double SV_Terrain_CrawlerStall (edict_t *ent)
{
	terrain_crawler_t *c = sv_terrain_num_crawlers ? CrawlerFind (ent) : NULL;
	return c && c->attached && c->sized ? q_max (0.0, qcvm->time - c->stall_since) : 0.0;
}

// Makes a monster_demon1 the director just spawned a surface crawler, with the Karst fiends' settings.
void SV_Terrain_KarstFiend (edict_t *ent)
{
	if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION && !CrawlerFind (ent))
		CrawlerRegister (ent, 1.0f, CLAMP (1.0f, karst_fiend_health.value, 300.0f), CLAMP (0.1f, karst_fiend_speed.value, 2.0f));
}

int SV_Terrain_WalkProbe (edict_t *ent, edict_t *goal, terrain_walkprobe_t *out)
{
	memset (out, 0, sizeof (*out));
	out->cell = out->field = -1;
	if (!terrain_active || ((int)ent->v.flags & (FL_FLY | FL_SWIM)) || !WalkNavUpdate ())
		return 0;
	out->cls = WalkClass (ent);
	out->cell = WalkStandCell (ent, out->cls, 2);
	out->stuck_for = SV_Terrain_StuckFor (ent);
	const int num = NUM_FOR_EDICT (ent);
	out->stock = walk_progress && num < walk_progress_cap && qcvm->time < walk_progress[num].stock_until;
	if (out->cell < 0 || !goal || goal->free)
		return 1;
	const uint16_t *field = WalkField (goal, out->cls, out->cell);
	if (!field)
		return 1;
	out->field = field[out->cell];
	if (out->field != TERRAIN_NAV_FAR)
	{
		const int next = Terrain_NavNext (&walk_nav, out->cls, field, out->cell);
		out->step = next < 0 ? 0 : Terrain_NavIsDrop (&walk_nav, out->cell, next) ? 2 : Terrain_NavIsClimb (&walk_nav, out->cell, next) ? 3 : 1;
	}
	return 1;
}

int SV_Terrain_WalkNudge (edict_t *ent, edict_t *goal)
{
	terrain_walkprobe_t pr;
	if (!SV_Terrain_WalkProbe (ent, goal, &pr) || pr.cell < 0 || pr.field < 0 || pr.field == TERRAIN_NAV_FAR)
		return 0;
	const uint16_t *field = WalkField (goal, pr.cls, pr.cell);
	const int		next = field ? Terrain_NavNext (&walk_nav, pr.cls, field, pr.cell) : -1;
	if (next < 0)
		return 0;
	WalkUnstick (ent);
	vec3_t p;
	Terrain_NavCellCenter (&walk_nav, next, p);
	const float yaw = atan2f (p[1] - ent->v.origin[1], p[0] - ent->v.origin[0]) * 180.0f / M_PI;
	if (pr.step == 3)
		WalkLeap (ent, next, yaw);
	else
	{
		const float rad = yaw * M_PI / 180.0f;
		ent->v.velocity[0] = cosf (rad) * 160.0f;
		ent->v.velocity[1] = sinf (rad) * 160.0f;
		ent->v.velocity[2] = 230.0f; // a hop over whatever it is wedged on
		ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
		ent->v.groundentity = 0;
	}
	ent->v.ideal_yaw = anglemod (yaw);
	SV_Terrain_StuckClear (ent);
	return 1;
}

void SV_Terrain_CrawlerDump (edict_t *ent, char *buf, int size)
{
	terrain_crawler_t *c = sv_terrain_num_crawlers ? CrawlerFind (ent) : NULL;
	if (!c)
	{
		q_snprintf (buf, size, "not a registered crawler (%d registered of %d)", sv_terrain_num_crawlers, MAX_CRAWLERS);
		return;
	}
	int air = -1, dist = -1;
	if (terrain_active && nav_air)
	{
		float low[3];
		VectorMA (ent->v.origin, -c->feet + 24.0f, c->normal, low);
		const int i = NavIndex (terrain_active, low);
		if (i >= 0)
		{
			air = nav_air[i];
			dist = nav_dist[i] == NAV_FAR ? 65535 : nav_dist[i];
		}
	}
	int	  cells = -1, flow_ok = -1;
	float flow[3] = {0, 0, 0}, enemy_dist = -1.0f;
	if (terrain_active && nav_air)
	{
		float low[3];
		VectorMA (ent->v.origin, -c->feet + 24.0f, c->normal, low);
		flow_ok = NavDirection (terrain_active, low, c->normal, flow, &cells);
	}
	edict_t *enemy = PROG_TO_EDICT (ent->v.enemy);
	if (enemy != qcvm->edicts)
	{
		float d[3];
		VectorSubtract (enemy->v.origin, ent->v.origin, d);
		enemy_dist = sqrtf (DotProduct (d, d));
	}
	q_snprintf (buf, size, "attached %d sized %d stall %.1f nav_until %.1f dbg %d best %d cell_air %d cell_dist %d dir_ok %d cells %d enemy_dist %.0f sense %.0f health %.0f/%.0f",
		c->attached, c->sized, qcvm->time - c->stall_since, c->nav_until > 0 ? c->nav_until - qcvm->time : 0.0, c->dbg, c->nav_best, air, dist, flow_ok, cells, enemy_dist,
		terrain_crawler_sense.value, ent->v.health, c->want_health);
}

void SV_Terrain_CrawlerForget (edict_t *ent)
{
	terrain_crawler_t *c = sv_terrain_num_crawlers ? CrawlerFind (ent) : NULL;
	if (c)
		*c = sv_terrain_crawlers[--sv_terrain_num_crawlers];
}

void SV_Terrain_Init (void)
{
	terrain_slab_runner = CL_Terrain_RunSlabs;
	Cvar_RegisterVariable (&terrain_seed);
	Cvar_RegisterVariable (&terrain_escape);
	Cvar_RegisterVariable (&terrain_karst);
	Cvar_RegisterVariable (&karst_finale);
	Cvar_RegisterVariable (&karst_features);
	Cvar_RegisterVariable (&karst_atrium);
	Cvar_RegisterVariable (&karst_room);
	Cvar_RegisterVariable (&karst_macro);
	Cvar_RegisterVariable (&karst_fiends);
	Cvar_RegisterVariable (&karst_roster_cap);
	Cvar_RegisterVariable (&karst_fiend_health);
	Cvar_RegisterVariable (&karst_fiend_speed);
	Cvar_RegisterVariable (&karst_ground_climb);
	Cvar_RegisterVariable (&karst_ground_normal);
	for (int i = 0; i < RELIEF_PARAM_COUNT; ++i)
		Cvar_RegisterVariable (&sv_relief_cvars[i]);
	for (int i = 0; i < VAULT_PARAM_COUNT; ++i)
		Cvar_RegisterVariable (&sv_vault_cvars[i]);
	Cvar_RegisterVariable (&terrain_axedig);
	Cvar_RegisterVariable (&terrain_axeswings);
	Cvar_RegisterVariable (&terrain_axefx);
	Cvar_RegisterVariable (&terrain_jetpack);
	Cvar_RegisterVariable (&terrain_jetpack_thrust);
	Cvar_RegisterVariable (&terrain_jetpack_speed);
	Cvar_RegisterVariable (&terrain_ice);
	Cvar_RegisterVariable (&terrain_roster_grunts);
	Cvar_RegisterVariable (&terrain_start_clear);
	Cvar_RegisterVariable (&terrain_flare_burn);
	Cvar_RegisterVariable (&terrain_blast);
	Cvar_RegisterVariable (&terrain_slope);
	Cvar_RegisterVariable (&terrain_vault);
	Cvar_RegisterVariable (&terrain_vault_height);
	Cvar_RegisterVariable (&terrain_crawlers);
	Cvar_RegisterVariable (&terrain_crawler_speed);
	Cvar_RegisterVariable (&terrain_crawler_types);
	Cvar_RegisterVariable (&terrain_crawler_sense);
	Cvar_RegisterVariable (&terrain_crawler_nav);
	Cvar_RegisterVariable (&terrain_crawler_pounce);
	Cvar_RegisterVariable (&terrain_monsterstep);
	Cvar_RegisterVariable (&terrain_pathfind);
	Cvar_RegisterVariable (&terrain_monsterclimb);
	Cmd_AddCommand ("terrain_ents", SV_Terrain_Ents_f);
	Cmd_AddCommand ("karst_features", SV_Karst_Features_f);
	Cmd_AddCommand ("karst_rebuild", SV_Karst_Rebuild_f);
	Cmd_AddCommand ("karst_next", SV_Karst_Next_f);
	Cmd_AddCommand ("karst_finish", SV_Karst_Finish_f);
	Cmd_AddCommand ("terrain_hash", SV_Terrain_Hash_f);
	Cmd_AddCommand ("terrain_dig_at", SV_Terrain_DigAt_f);
	Cmd_AddCommand ("terrain_fill_at", SV_Terrain_FillAt_f);
	Cmd_AddCommand ("terrain_wake", SV_Terrain_Wake_f);
	Cmd_AddCommand ("terrain_flare", SV_Terrain_Flare_f);
	SV_Terrain_WormInit ();
	SV_Terrain_IceInit ();
	SV_Terrain_LavaInit ();
	SV_Workshop_Init ();
	SV_Enemies_Init ();
	SV_Festive_Init ();
	SV_Ruins_Init ();
	SV_Kit_Init ();
	SV_Flight_Init ();
	SV_Director_Init ();
	Cmd_AddCommand ("terrain_spawnenemy", SV_Terrain_SpawnEnemy_f);
	Cmd_AddCommand ("terrain_clearmonsters", SV_Terrain_ClearMonsters_f);
	Cmd_AddCommand ("terrain_nav_check", SV_Terrain_NavCheck_f);
}

// The crew room's drill floor point and icicle sites in world coordinates. Returns how many sites it filled, or -1
// when the cave has no crew room.
int SV_Terrain_CrewRoomSites (float objective[3], float sites[][3], int max_sites)
{
	const terrain_t *t = terrain_active;
	if (!t || sv_karst_version != TERRAIN_KARST_GLACIER_VERSION || sv_room.kind == TERRAIN_ROOM_NONE)
		return -1;
	float centre[3];
	for (int a = 0; a < 3; ++a)
		centre[a] = (float)t->origin[a] + (float)(t->size[a] * TERRAIN_CHUNK_UNITS) * 0.5f;
	for (int a = 0; a < 3; ++a)
		objective[a] = centre[a] + (float)sv_room.point[ROOM_PT_OBJECTIVE][a];
	int n = 0;
	for (int i = 0; i < sv_room.num_traps && n < max_sites; ++i, ++n)
		for (int a = 0; a < 3; ++a)
			sites[n][a] = centre[a] + (float)sv_room.trap[i][a];
	return n;
}
