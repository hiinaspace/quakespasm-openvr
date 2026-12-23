/*
 * Mission variants (docs/missions.md). A hub portal row (sv_hub.c) names a variant; SV_Mission_Prepare
 * sets the cvars its cave needs and SV_Mission_NewMap makes it live for the next level. Everything here
 * is engine side: the progs are stock.
 *
 *   vaults   recipe 6. The ogre target (O1) drops a key when it dies. The death knight target (O2) is warded:
 *            frozen and unhurt until a player carrying the key comes near it (an interaction lock: the
 *            walls can be dug, so the lock is on the guardian, not on a door). Taking the key arms a
 *            return ambush that the director releases once the carrier has walked away from O1.
 *   holdout  recipe 7 in the larger drgbig shell. A relay (the drill) stands where the death knight target
 *            would have; a player who reaches it starts it, and the area must be held for
 *            mission_hold_time seconds in mission_hold_stages wave stages while the director sends groups
 *            from unseen spots around it. Then the beacon opens.
 *   worm     the plain sphere-carved cave in drgbig. Kill the ice worm, or outlast mission_worm_bursts of
 *            its attacks, then return to the drop point (the beacon at the start).
 *
 * The Karst-based variants keep the survey's targets, beacon, results screen and hub return; the worm
 * hunt ends the level through SV_Terrain_MissionComplete, which takes the same path.
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"
#include "sv_hub.h"
#include "sv_mission.h"
#include "objective.h"
#include "telemetry.h"

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif

static cvar_t mission_hold_time = {"mission_hold_time", "90", CVAR_NONE};		 // seconds the drill must run
static cvar_t mission_hold_stages = {"mission_hold_stages", "3", CVAR_NONE};	 // wave stages over the hold
static cvar_t mission_hold_radius = {"mission_hold_radius", "700", CVAR_NONE}; // the drill runs while a living player is this close
static cvar_t mission_hold_waves = {"mission_hold_waves", "1", CVAR_NONE};	 // multiplier on the hold's wave sizes
static cvar_t mission_hold_topup = {"mission_hold_topup", "15", CVAR_NONE};	 // seconds between extra groups within a stage; 0 is none
static cvar_t mission_key_return = {"mission_key_return", "900", CVAR_NONE};	 // units the key carrier walks from where it was taken before the ambush
static cvar_t mission_key_wave = {"mission_key_wave", "2", CVAR_NONE};		 // size of the return ambush, in threat targets
static cvar_t mission_ward_range = {"mission_ward_range", "220", CVAR_NONE};	 // how close the key must come to the warded guardian
static cvar_t mission_ice_traps = {"mission_ice_traps", "5", CVAR_NONE}; // icicles the drill grows over its arena, dropped by any shot; 0 is none
static cvar_t mission_worm_bursts = {"mission_worm_bursts", "8", CVAR_NONE};	 // worm attacks to outlast instead of killing it
static cvar_t mission_clear_hold_time = {"mission_clear_hold_time", "60", CVAR_NONE}; // seconds per big gallery hold in Deep Hold
static cvar_t mission_extract_hold_time = {"mission_extract_hold_time", "60", CVAR_NONE}; // seconds for extraction defense in Deep Hold
static cvar_t mission_gather_radius = {"mission_gather_radius", "650", CVAR_NONE}; // how close living crew must gather to start a gallery hold

#define KEY_MODEL	"progs/w_g_key.mdl"
#define KEY_SOUND	"misc/medkey.wav"
#define WARD_SOUND	"misc/runekey.wav"
#define DRILL_MODEL "progs/utw/drill.mdl" // skins: 0 idle, 1 running, 2 stalled; frames 1 and 2 turn the auger
#define DRILL_SOUND "misc/power.wav"
#define BEACON_MODEL UTW_LIFT_MODEL
#define CACHE_MODEL "progs/hyperborea/statue_seal.mdl"
#define M_SET(v, a, b, c) ((v)[0] = (a), (v)[1] = (b), (v)[2] = (c))
#define WARD_COLOR	208 // light blue in the Quake palette

static const char *const mission_names[MISSION_COUNT] = {"none", "survey", "vaults", "holdout", "worm", "clear"};

#define CLEAR_MAX_HOLDS	 3
#define CLEAR_MAX_GUARDS 16

static struct
{
	int		 pending, type;
	qboolean noted;		  // the start record went out (telemetry and the director's file)
	double	 started;	  // server time of the first frame with a player
	int		 reported[MAX_SCOREBOARD];
	// vaults
	int      pump, cache; // zero on short runs and after use
	int		 guardian, warded; // O1 and O2 edicts
	int		 key;			   // the key on the ground (edict), 0 when nobody dropped one
	int		 holder;		   // client slot + 1 of the key's carrier, 0 none
	qboolean key_spawned, ward_on, return_armed, return_sent;
	qboolean key_used;		   // the key broke the ward: it is spent, nobody carries or drops it any more
	vec3_t	 key_used_at;	   // where the carrier stood when the key broke the ward (the return ambush is measured from it)
	vec3_t	 key_from;
	double	 key_at;
	double	 next_fx;
	// holdout
	int		 drill;
	int		 hold;	 // 0 waiting, 1 running, 2 through
	double	 hold_left, hold_last, next_topup;
	int		 stage, shown;
	qboolean stalled, shown_stalled;
	double	 shown_at;
	struct
	{
		vec3_t	 root, tip;
		qboolean dropped;
	} trap[8];
	int ntraps, traps_dropped;
	// worm
	int		 beacon;
	qboolean worm_seen, worm_done, worm_timer;
	int		 worm_bursts0, worm_bursts_seen;
	double	 worm_deadline;
	// clear (Deep Hold: 3 big holdout galleries + quick-clear smaller rooms + furthest-room extraction defense)
	struct
	{
		int room;
		int ent;
		int state; // 0 waiting, 1 holding, 2 cleared
	} holds[CLEAR_MAX_HOLDS];
	int		 nholds, holds_done, active_hold, last_hold_room;
	int		 clear_stage; // 0 clearing, 1 final button ready, 2 extract traveling, 3 extract defending, 4 extract open
	unsigned cleared_mask, hold_mask, discovered_mask;
	int		 active_room, extract_room;
	int		 room_guards[TERRAIN_PLAN_ROOMS][CLEAR_MAX_GUARDS];
	int		 room_nguards[TERRAIN_PLAN_ROOMS];
	double	 btn_warn_at, melee_check_at;
	int		 rooms_seq;
} ms;

static void M_Marks (const int targets[2], int beacon);

static void M_Note (const char *phase, const char *detail)
{
	tel_json_t *j = Tel_SvEventBegin ("mission");
	if (j)
	{
		TJ_Str (j, "variant", mission_names[ms.type]);
		TJ_Str (j, "phase", phase);
		if (detail)
			TJ_Str (j, "detail", detail);
		Tel_SvEventEnd (j);
	}
	SV_Director_MissionNote (mission_names[ms.type], phase, detail);
	Con_Printf ("mission: %s %s%s%s\n", mission_names[ms.type], phase, detail ? " " : "", detail ? detail : "");
}

static void M_Centerprint (client_t *c, const char *text)
{
	if (!c->active || !c->spawned || c->message.overflowed || c->message.cursize + (int)strlen (text) + 4 > c->message.maxsize / 2)
		return;
	MSG_WriteByte (&c->message, svc_centerprint);
	MSG_WriteString (&c->message, text);
}

static void M_CenterprintAll (const char *text)
{
	for (int i = 0; i < svs.maxclients; ++i)
		M_Centerprint (&svs.clients[i], text);
}

static void M_SoundAll (const char *sample)
{
	for (int i = 0; i < svs.maxclients; ++i)
	{
		client_t *c = &svs.clients[i];
		if (c->active && c->spawned && c->edict && !c->edict->free)
			SV_StartSound (c->edict, NULL, 0, sample, 255, 0.0f);
	}
}

static edict_t *M_Player (int slot)
{
	if (slot < 0 || slot >= svs.maxclients)
		return NULL;
	client_t *c = &svs.clients[slot];
	if (!c->active || !c->spawned || !c->edict || c->edict->free || c->edict->v.health <= 0)
		return NULL;
	return c->edict;
}

static float M_Dist (const float a[3], const float b[3])
{
	vec3_t d;
	VectorSubtract (a, b, d);
	return VectorLength (d);
}

// The cave does not block the line between two points (the beacon's own test).
static qboolean M_Sight (const float a[3], const float b[3])
{
	terrain_hit_t hit;
	return !terrain_active || !Terrain_TraceBox (terrain_active, a, vec3_origin, vec3_origin, b, &hit);
}

static void M_Precache (const char *model)
{
	if (COM_FileExists (model, NULL))
		SV_Precache_Model (model);
}

static void M_PrecacheSound (const char *sample)
{
	if (COM_FileExists (va ("sound/%s", sample), NULL))
		SV_Precache_Sound (sample);
}

static qboolean M_ModelReady (const char *model)
{
	for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], model))
			return true;
	return false;
}

static edict_t *M_Marker (const char *classname, const char *model, const float origin[3])
{
	edict_t *e = ED_Alloc ();
	e->v.classname = PR_SetEngineString (classname);
	if (M_ModelReady (model))
	{
		e->v.model = PR_SetEngineString (model);
		e->v.modelindex = SV_ModelIndex (model);
	}
	e->v.solid = SOLID_NOT;
	e->v.movetype = MOVETYPE_NONE;
	VectorCopy (origin, e->v.origin);
	SV_LinkEdict (e, false);
	return e;
}

/* ---------------------------------------------------------------------------------------------
 * Variant selection
 * ------------------------------------------------------------------------------------------ */

void SV_Mission_Prepare (int type)
{
	ms.pending = CLAMP (MISSION_NONE, type, MISSION_COUNT - 1);
}

static void Obj_NewMap (void);

void SV_Mission_NewMap (void)
{
	const int type = ms.pending;
	memset (&ms, 0, sizeof (ms));
	ms.active_room = ms.extract_room = ms.last_hold_room = ms.active_hold = -1;
	Obj_NewMap ();
	if (!strncmp (sv.name, "drg", 3) && strncmp (sv.name, "drgarena", 8))
		ms.type = type;
	if (ms.type)
		Con_Printf ("mission: this level is a %s mission\n", mission_names[ms.type]);
}

int SV_Mission_Type (void)
{
	return ms.type;
}

const char *SV_Mission_Name (void)
{
	return mission_names[ms.type];
}

qboolean SV_Mission_KarstMap (const char *map)
{
	return !strcmp (map, "drgbig") || !strcmp (map, "drgtall");
}

/* ---------------------------------------------------------------------------------------------
 * Vaults: the key and the ward
 * ------------------------------------------------------------------------------------------ */

void SV_Mission_ExpeditionSites (const float pump[3], const float cache[3])
{
	M_Precache (DRILL_MODEL);
	M_Precache (CACHE_MODEL);
	edict_t *d = M_Marker ("mission_pump", DRILL_MODEL, pump);
	d->v.origin[2] -= 26;
	d->v.effects = EF_DIMLIGHT;
	SV_LinkEdict (d, false);
	ms.pump = NUM_FOR_EDICT (d);
	edict_t *s = M_Marker ("mission_cache", CACHE_MODEL, cache);
	s->v.effects = EF_DIMLIGHT;
	ms.cache = NUM_FOR_EDICT (s);
	Con_Printf ("mission: expedition pump %.0f %.0f %.0f cache %.0f %.0f %.0f\n", pump[0], pump[1], pump[2], cache[0], cache[1], cache[2]);
}

static void Vaults_Activated (int targets[2])
{
	ms.guardian = targets[0];
	ms.warded = targets[1];
	M_Precache (KEY_MODEL);
	M_PrecacheSound (KEY_SOUND);
	M_PrecacheSound (WARD_SOUND);
	edict_t *w = EDICT_NUM (ms.warded);
	// frozen until the ward breaks: no think runs (its spawn function's start has not run yet either, so it
	// cannot be hurt), and it keeps its glow so it can be found
	w->v.nextthink = 0;
	w->v.takedamage = DAMAGE_NO;
	ms.ward_on = true;
	Con_Printf ("mission: vaults, guardian %d drops the key, guardian %d is warded\n", ms.guardian, ms.warded);
}

static void Vaults_DropKey (const float at[3], const char *why)
{
	vec3_t o = {at[0], at[1], at[2] + 16};
	edict_t *k = M_Marker ("mission_key", KEY_MODEL, o);
	M_SET (k->v.mins, -8, -8, 0);
	M_SET (k->v.maxs, 8, 8, 16);
	k->v.effects = EF_DIMLIGHT; // it hangs where the body was (a toss could fall into a crack of the cave)
	SV_LinkEdict (k, false);
	ms.key = NUM_FOR_EDICT (k);
	ms.holder = 0;
	M_Note ("key_dropped", why);
}

static void Vaults_TakeKey (int slot)
{
	edict_t *pl = EDICT_NUM (slot + 1);
	if (ms.key)
	{
		edict_t *k = EDICT_NUM (ms.key);
		if (!k->free)
			ED_Free (k);
	}
	ms.key = 0;
	ms.holder = slot + 1;
	SV_StartSound (pl, NULL, 0, KEY_SOUND, 255, 0.0f);
	if (!ms.return_armed && !ms.return_sent)
	{
		ms.return_armed = true;
		VectorCopy (pl->v.origin, ms.key_from);
		ms.key_at = qcvm->time;
	}
	if (ms.pump)
		M_CenterprintAll ("Take the key to the drill to charge it.");
	else
		M_CenterprintAll (va ("%s has the vault key\n\nBring it to the warded death knight.\nSomething stirs on the way back.", svs.clients[slot].name));
	M_Note ("key_taken", svs.clients[slot].name);
}

// The key is spent on the ward: the carrier keeps nothing to drop, and a key still on the ground goes away. The
// return ambush, if it has not gone out yet, keeps following whoever brought the key.
static void Vaults_RetireKey (void)
{
	if (ms.key_used)
		return;
	ms.key_used = true;
	// a fixed spot, not a client slot: a player who later takes over the slot must not set off the ambush
	if (ms.holder)
		VectorCopy (EDICT_NUM (ms.holder)->v.origin, ms.key_used_at);
	else
		VectorCopy (ms.key_from, ms.key_used_at);
	if (ms.key)
	{
		edict_t *k = EDICT_NUM (ms.key);
		if (!k->free)
			ED_Free (k);
	}
	ms.key = 0;
	ms.holder = 0;
}

static void Vaults_BreakWard (const char *why)
{
	edict_t *w = EDICT_NUM (ms.warded);
	ms.ward_on = false;
	Vaults_RetireKey ();
	if (!w->free && w->v.health > 0)
	{
		w->v.nextthink = qcvm->time + 0.1; // the progs' own start runs now: it drops to the floor and can be hurt
		SV_StartSound (w, NULL, 0, WARD_SOUND, 255, 0.5f);
	}
	M_CenterprintAll ("The ward breaks\n\nDefeat the vault guardian.");
	M_Note ("ward_broken", why);
}

static void Vaults_ExpeditionFrame (void)
{
	for (int i = 0; i < svs.maxclients && (ms.cache || ms.pump); ++i)
	{
		edict_t *pl = M_Player (i);
		if (!pl)
			continue;
		if (ms.cache && M_Dist (pl->v.origin, EDICT_NUM (ms.cache)->v.origin) < 112 &&
			M_Sight (pl->v.origin, EDICT_NUM (ms.cache)->v.origin))
		{
			ED_Free (EDICT_NUM (ms.cache));
			ms.cache = 0;
			for (int j = 0; j < svs.maxclients; ++j)
			{
				edict_t *mate = M_Player (j);
				if (mate)
				{
					mate->v.items = (int)mate->v.items | IT_LIGHTNING;
					mate->v.ammo_cells = q_min (100, mate->v.ammo_cells + 24);
				}
			}
			M_Note ("cache_found", "seal");
			M_CenterprintAll ("Seal rescued!\nLiving crew get seal lightning and 24 cells.");
		}
		if (ms.pump && ms.holder == i + 1)
		{
			edict_t *pump = EDICT_NUM (ms.pump);
			vec3_t focus = {pump->v.origin[0], pump->v.origin[1], pump->v.origin[2] + 36};
			if (M_Dist (pl->v.origin, focus) < 160 && M_Sight (pl->v.origin, focus))
			{
				pump->v.skin = 1;
				ms.pump = 0;
				M_Note ("key_charged", "drill");
				M_CenterprintAll ("Key charged!\nBring it to the blue knight.");
			}
		}
	}
}

static void Vaults_Frame (void)
{
	unsigned dead = 0;
	SV_Terrain_KarstState (&dead, NULL, NULL);
	edict_t *g = EDICT_NUM (ms.guardian), *w = EDICT_NUM (ms.warded);
	// O1 down: its key falls where it died
	if (!ms.key_spawned && (dead & 1))
	{
		ms.key_spawned = true;
		Vaults_DropKey (g->v.origin, "guardian");
		M_CenterprintAll ("The ogre guardian dropped the vault key\n\nTake it.");
	}
	// the carrier dies or leaves: the key falls where they were (until it has been used on the ward)
	if (ms.holder && !ms.key_used)
	{
		edict_t *pl = EDICT_NUM (ms.holder);
		client_t *c = &svs.clients[ms.holder - 1];
		if (!c->active || !c->spawned || pl->free || pl->v.health <= 0)
		{
			const int was = ms.holder;
			Vaults_DropKey (pl->v.origin, "carrier down");
			M_CenterprintAll (va ("%s dropped the vault key", svs.clients[was - 1].name));
		}
	}
	// pick up: any living player at the key
	if (ms.key && !ms.key_used)
	{
		edict_t *k = EDICT_NUM (ms.key);
		for (int i = 0; i < svs.maxclients && ms.key; ++i)
		{
			edict_t *pl = M_Player (i);
			if (!pl)
				continue;
			const float dz = pl->v.origin[2] - k->v.origin[2];
			const float dx = pl->v.origin[0] - k->v.origin[0], dy = pl->v.origin[1] - k->v.origin[1];
			if (dx * dx + dy * dy < 56 * 56 && dz > -64 && dz < 80)
				Vaults_TakeKey (i);
		}
	}
	Vaults_ExpeditionFrame ();
	// the return ambush: released once the carrier has walked away from where the key was taken. After the key
	// broke the ward it still comes (the guardians can stand close together), measured from where it was used.
	if (ms.return_armed && !ms.return_sent && (ms.holder || ms.key_used))
	{
		const float far = M_Dist (ms.key_used ? ms.key_used_at : EDICT_NUM (ms.holder)->v.origin, ms.key_from);
		if (far >= mission_key_return.value || qcvm->time - ms.key_at > 45.0)
		{
			ms.return_sent = true;
			SV_Director_Beat ("keyreturn", mission_key_wave.value, 0); // ahead, toward the warded guardian
			SV_Director_Beat ("keychase", 0.8f * mission_key_wave.value, 1);
			M_CenterprintAll (ms.key_used ? "They are coming for you" : "They are coming for the key");
			M_Note ("return_ambush", va ("%.0f units from the key", far));
		}
	}
	if (!ms.ward_on)
		return;
	if (w->free || w->v.health <= 0)
	{
		ms.ward_on = false;
		Vaults_RetireKey ();
		return;
	}
	w->v.takedamage = DAMAGE_NO;
	w->v.nextthink = 0;
	if (qcvm->time >= ms.next_fx)
	{
		ms.next_fx = qcvm->time + 0.4;
		vec3_t o = {w->v.origin[0], w->v.origin[1], w->v.origin[2] + 8}, d = {0, 0, 8};
		SV_StartParticle (o, d, WARD_COLOR, 24);
	}
	if (ms.holder)
	{
		edict_t *pl = EDICT_NUM (ms.holder);
		const vec3_t eye = {pl->v.origin[0], pl->v.origin[1], pl->v.origin[2] + pl->v.view_ofs[2]};
		if (!ms.pump && M_Dist (pl->v.origin, w->v.origin) <= mission_ward_range.value && M_Sight (eye, w->v.origin))
			Vaults_BreakWard (svs.clients[ms.holder - 1].name);
	}
}

/* ---------------------------------------------------------------------------------------------
 * Holdout: the drill
 * ------------------------------------------------------------------------------------------ */

static void Holdout_Activated (int targets[2])
{
	M_Precache (DRILL_MODEL);
	M_PrecacheSound (DRILL_SOUND);
	edict_t *hk = EDICT_NUM (targets[1]), *og = EDICT_NUM (targets[0]);
	vec3_t	 at = {hk->v.origin[0], hk->v.origin[1], hk->v.origin[2] + hk->v.mins[2]};
	float	 room_sites[8][3];
	if (SV_Terrain_CrewRoomSites (at, room_sites, 8) >= 0) // crew layout: the drill stands in the room's clear core
		Con_Printf ("mission: holdout drill in the crew room\n");
	// the targets are ordinary monsters here; the death knight's spot is the drill's
	og->v.effects = (int)og->v.effects & ~(EF_BRIGHTFIELD | EF_DIMLIGHT);
	ED_Free (hk);
	pr_global_struct->total_monsters -= 1;
	edict_t *d = M_Marker ("mission_drill", DRILL_MODEL, at);
	d->v.health = 1; // the survey's own loop takes a target at 0 health as defeated
	d->v.skin = 0; // idle until someone stands by it
	d->v.effects = EF_BRIGHTFIELD | EF_DIMLIGHT;
	M_SET (d->v.mins, -16, -16, 0);
	M_SET (d->v.maxs, 16, 16, 56);
	SV_LinkEdict (d, false);
	ms.drill = NUM_FOR_EDICT (d);
	targets[0] = targets[1] = ms.drill; // the director's objective field and director_goto target0 lead here
	ms.hold_left = q_max (5.0f, mission_hold_time.value);
	Con_Printf ("mission: holdout, drill %d at %.0f %.0f %.0f, hold %.0f s in %d stages\n", ms.drill, at[0], at[1], at[2], ms.hold_left,
		(int)CLAMP (1.0f, mission_hold_stages.value, 6.0f));
}

static qboolean hold_paced; // terrain_holdout_pacing: the director's one scheduler owns this hold's defense (sv_director.c)

static void Holdout_Stage (int stage, int stages)
{
	ms.stage = stage;
	const float size = (0.8f + 0.5f * (float)(stage - 1)) * q_max (0.0f, mission_hold_waves.value);
	if (hold_paced)
		SV_Director_HoldStage (stage, stages, q_max (5.0f, mission_hold_time.value), ms.hold_left, size); // its waves, by drill seconds
	else if (size > 0)
		SV_Director_Beat (va ("hold%d", stage), size, 1); // around the arena: every cell farther from the drill than the party
	ms.next_topup = qcvm->time + q_max (5.0f, mission_hold_topup.value);
	M_Note ("hold_stage", va ("%d of %d", stage, stages));
}

// Icicles crack out of the ceiling around the drill as it starts: any shot near one (bullet, nail or blast) cuts its
// neck, and it falls as the falling ice does (sv_terrain_ice.c), crushing what is under it.
static void Holdout_Traps (const float at[3])
{
	const int want = (int)CLAMP (0.0f, mission_ice_traps.value, 8.0f);
	// crew layout: the room's own sites over its run-ins come first
	float	  sites[8][3];
	const int nsites = SV_Terrain_CrewRoomSites ((float[3]){0}, sites, 8);
	for (int k = 0; k < nsites && ms.ntraps < want; ++k)
	{
		const vec3_t p = {sites[k][0], sites[k][1], q_max (at[2] + 96.0f, sites[k][2] - 200.0f)};
		vec3_t		 root, tip;
		if (SV_Terrain_IceIcicle (p, 300.0f, root, tip) > 0.0f)
		{
			VectorCopy (root, ms.trap[ms.ntraps].root);
			VectorCopy (tip, ms.trap[ms.ntraps].tip);
			ms.trap[ms.ntraps++].dropped = false;
		}
	}
	for (int k = 0; k < 24 && ms.ntraps < want; ++k)
	{
		const float a = (float)k * 2.39996f, r = 160.0f + 260.0f * (float)((k * 7) % 11) / 10.0f;
		const vec3_t p = {at[0] + cosf (a) * r, at[1] + sinf (a) * r, at[2] + 96.0f};
		vec3_t root, tip;
		if (SV_Terrain_IceIcicle (p, 300.0f, root, tip) > 0.0f)
		{
			VectorCopy (root, ms.trap[ms.ntraps].root);
			VectorCopy (tip, ms.trap[ms.ntraps].tip);
			ms.trap[ms.ntraps++].dropped = false;
		}
	}
	if (ms.ntraps)
		M_Note ("ice_traps", va ("%d icicles over the drill", ms.ntraps));
}

static void Clear_ButtonHit (int hold_idx, edict_t *who);
static void Clear_StartExtractHold (void);

qboolean SV_Mission_WantsImpacts (void)
{
	if (ms.type == MISSION_CLEAR)
		return (ms.clear_stage == 0 && ms.active_room < 0) || ms.clear_stage == 1 || ms.clear_stage == 2 || ms.ntraps > ms.traps_dropped;
	return ms.type == MISSION_HOLDOUT && ms.ntraps > ms.traps_dropped;
}

void SV_Mission_Impact (const float pos[3])
{
	if (!SV_Mission_WantsImpacts () || !terrain_active)
		return;
	if (ms.type == MISSION_CLEAR)
	{
		if ((ms.clear_stage == 0 && ms.active_room < 0) || ms.clear_stage == 1)
		{
			for (int h = 0; h < ms.nholds; ++h)
			{
				if (ms.holds[h].ent <= 0 || EDICT_NUM (ms.holds[h].ent)->free)
					continue;
				edict_t	  *btn = EDICT_NUM (ms.holds[h].ent);
				const vec3_t ctr = {btn->v.origin[0], btn->v.origin[1], btn->v.origin[2] + 30.0f};
				if (M_Dist (pos, ctr) <= 96.0f)
				{
					Clear_ButtonHit (h, NULL);
					return;
				}
			}
		}
		else if (ms.clear_stage == 2 && ms.beacon > 0 && !EDICT_NUM (ms.beacon)->free)
		{
			edict_t	  *b = EDICT_NUM (ms.beacon);
			const vec3_t ctr = {b->v.origin[0], b->v.origin[1], b->v.origin[2] + 32.0f};
			if (M_Dist (pos, ctr) <= 112.0f)
			{
				Clear_StartExtractHold ();
				return;
			}
		}
	}
	for (int i = 0; i < ms.ntraps; ++i)
	{
		if (ms.trap[i].dropped)
			continue;
		// distance from the shot to the icicle's axis
		vec3_t ax, rel;
		VectorSubtract (ms.trap[i].tip, ms.trap[i].root, ax);
		VectorSubtract (pos, ms.trap[i].root, rel);
		const float l2 = DotProduct (ax, ax), tt = l2 > 0 ? CLAMP (0.0f, DotProduct (rel, ax) / l2, 1.0f) : 0.0f;
		vec3_t near;
		VectorMA (ms.trap[i].root, tt, ax, near);
		if (M_Dist (pos, near) > 60.0f)
			continue;
		ms.trap[i].dropped = true;
		++ms.traps_dropped;
		SV_Terrain_Edit (TERRAIN_OP_DIG, ms.trap[i].root, 40.0f);
		SV_Terrain_Edit (TERRAIN_OP_DIG, ms.trap[i].root, 52.0f); // a ceiling that bulges around the neck needs more
		M_Note ("ice_trap_dropped", va ("%d of %d", ms.traps_dropped, ms.ntraps));
	}
}

static void Holdout_Through (const char *why)
{
	ms.hold = 2;
	ms.hold_left = 0;
	edict_t *d = EDICT_NUM (ms.drill);
	d->v.skin = 0;
	d->v.frame = 0;
	d->v.effects = EF_DIMLIGHT | EF_QEX_CANDLELIGHT; // steady green: done
	M_CenterprintAll ("The drill is through\n\nGet to the extraction beacon.");
	M_SoundAll (DRILL_SOUND);
	M_Note ("hold_done", why);
}

static void Holdout_Frame (void)
{
	if (!ms.drill)
		return;
	if (ms.hold == 2)
	{
		if (hold_paced)
			SV_Director_HoldEnd ("through"), hold_paced = false;
		return;
	}
	edict_t *d = EDICT_NUM (ms.drill);
	int near = 0;
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t *pl = M_Player (i);
		if (!pl)
			continue;
		const float dist = M_Dist (pl->v.origin, d->v.origin);
		if (ms.hold == 0 && dist < 200)
		{
			ms.hold = 1;
			ms.hold_last = qcvm->time;
			d->v.skin = 1;
			d->v.effects = EF_BRIGHTFIELD | EF_DIMLIGHT; // pulsing yellow (no EF_BRIGHTLIGHT white blowout)
			M_SoundAll (DRILL_SOUND);
			M_Note ("hold_started", svs.clients[i].name);
			Holdout_Traps (d->v.origin);
			hold_paced = SV_Director_HoldBegin (d->v.origin);
			Holdout_Stage (1, (int)CLAMP (1.0f, mission_hold_stages.value, 6.0f));
		}
		if (dist <= mission_hold_radius.value)
			++near;
	}
	if (ms.hold != 1)
		return;
	const int	 stages = (int)CLAMP (1.0f, mission_hold_stages.value, 6.0f);
	const double total = q_max (5.0f, mission_hold_time.value), dt = qcvm->time - ms.hold_last;
	ms.hold_last = qcvm->time;
	static double stall_shown;
	if (hold_paced)
		SV_Director_HoldTick (near ? dt : 0.0, ms.hold_left - (near ? dt : 0.0));
	if (!near)
	{
		if (!ms.stalled)
		{
			ms.stalled = true;
			stall_shown = 0;
			M_Note ("hold_stalled", NULL);
		}
		if (hold_paced && qcvm->time >= stall_shown + 4.0)
		{
			// the countdown does not change while it is stalled, so it would never say so: say it now and every few seconds
			stall_shown = qcvm->time;
			const int left = (int)ceil (ms.hold_left);
			M_CenterprintAll (va ("DRILL STALLED  %d:%02d\n\nGet back to the drill!", left / 60, left % 60));
			M_Note ("stall_shown", NULL);
		}
	}
	else
	{
		if (ms.stalled)
			M_Note ("hold_resumed", NULL);
		ms.stalled = false;
		ms.hold_left -= dt;
	}
	d->v.skin = ms.stalled ? 2 : 1;
	d->v.frame = ms.stalled ? 0 : 1 + ((int)(qcvm->time * 4.0) & 1);
	if (ms.hold_left <= 0)
	{
		Holdout_Through ("timer");
		if (hold_paced)
			SV_Director_HoldEnd ("timer"), hold_paced = false;
		return;
	}
	const int stage = 1 + (int)((total - ms.hold_left) / (total / stages));
	if (stage > ms.stage && stage <= stages)
		Holdout_Stage (stage, stages);
	else if (!hold_paced && mission_hold_topup.value > 0 && qcvm->time >= ms.next_topup && !ms.stalled)
	{
		SV_Director_Beat ("holdtop", 0.5f * q_max (0.0f, mission_hold_waves.value), 1);
		ms.next_topup = qcvm->time + q_max (5.0f, mission_hold_topup.value);
	}
	// the stall state is its own change (the seconds do not move while it stalls), and a stalled drill says so again
	// every few seconds rather than going quiet
	const int left = (int)ceil (ms.hold_left);
	if (left != ms.shown || ms.stalled != ms.shown_stalled || (ms.stalled && qcvm->time - ms.shown_at >= 3.0))
	{
		ms.shown = left;
		ms.shown_stalled = ms.stalled;
		ms.shown_at = qcvm->time;
		M_CenterprintAll (ms.stalled ? va ("DRILL STALLED  %d:%02d\n\nGet back to the drill!", left / 60, left % 60) :
			va ("DRILL RUNNING  %d:%02d\nWave %d of %d\nHold the area%s%s%s", left / 60, left % 60, ms.stage, stages,
				ms.ntraps > ms.traps_dropped ? "\nShoot the icicles to drop them on them" : "", hold_paced && *SV_Director_HoldWarning () ? "\n" : "",
				hold_paced ? SV_Director_HoldWarning () : ""));
	}
}

/* ---------------------------------------------------------------------------------------------
 * Worm hunt
 * ------------------------------------------------------------------------------------------ */

void SV_Mission_PlainActivated (const float start[3])
{
	if (ms.type != MISSION_WORM)
		return;
	M_Precache (BEACON_MODEL);
	vec3_t o = {start[0], start[1], start[2] - 3};
	edict_t *b = M_Marker ("mission_extraction", BEACON_MODEL, o);
	b->v.effects = EF_DIMLIGHT;
	SV_LinkEdict (b, false);
	ms.beacon = NUM_FOR_EDICT (b);
	// the coop starts stand on the start: spread them so nobody spawns inside anybody else
	static const float offsets[][2] = {{64, 0}, {-64, 0}, {0, 64}, {0, -64}, {64, 64}, {-64, -64}, {64, -64}, {-64, 64}};
	int next = 0;
	for (int e = 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		if (ed->free || strcmp (PR_GetString (ed->v.classname), "info_player_coop"))
			continue;
		float mins[3] = {-16, -16, -24}, maxs[3] = {16, 16, 32};
		for (; next < (int)countof (offsets); ++next)
		{
			vec3_t p = {start[0] + offsets[next][0], start[1] + offsets[next][1], start[2]};
			trace_t tr = SV_Move (p, mins, maxs, p, MOVE_NOMONSTERS, ed);
			if (!tr.startsolid && !tr.allsolid && M_Sight (start, p))
			{
				VectorCopy (p, ed->v.origin);
				SV_LinkEdict (ed, false);
				++next;
				break;
			}
		}
	}
	Con_Printf ("mission: worm hunt, drop point at %.0f %.0f %.0f\n", o[0], o[1], o[2]);
	M_Marks (NULL, ms.beacon);
}

static void Worm_Done (const char *why)
{
	ms.worm_done = true;
	edict_t *b = EDICT_NUM (ms.beacon);
	b->v.effects = EF_BRIGHTFIELD | EF_DIMLIGHT;
	M_CenterprintAll (va ("%s\n\nReturn to the drop point.", why));
	M_Note ("worm_done", why);
}

static void Worm_Frame (void)
{
	if (!ms.beacon)
		return;
	int bursts = 0, hunts = 0;
	const int alive = SV_Terrain_WormStatus (&bursts, &hunts);
	if (!ms.worm_done)
	{
		if (alive && !ms.worm_seen)
		{
			ms.worm_seen = true;
			ms.worm_bursts0 = bursts;
			M_Note ("worm_seen", NULL);
		}
		const int need = q_max (1, (int)mission_worm_bursts.value);
		if (ms.worm_seen && !alive)
			Worm_Done ("The worm is dead");
		else if (ms.worm_seen && bursts - ms.worm_bursts0 != ms.worm_bursts_seen)
		{
			ms.worm_bursts_seen = bursts - ms.worm_bursts0;
			M_Note ("worm_burst", va ("%d of %d", ms.worm_bursts_seen, need));
			if (ms.worm_bursts_seen >= need)
				Worm_Done (va ("You outlasted %d of its attacks", need));
			else
				M_CenterprintAll (va ("The worm struck: %d of %d\n\nKill it, or outlast it.", ms.worm_bursts_seen, need));
		}
		else if (!ms.worm_seen && ms.started && qcvm->time - ms.started > 15.0 && !ms.worm_timer)
		{
			// no worm came (terrain_worm 0, or no rock to start in): a timer stands in for it
			ms.worm_timer = true;
			ms.worm_deadline = qcvm->time + 150.0;
			M_Note ("worm_missing", "a 150 s timer stands in");
			M_CenterprintAll ("The worm is quiet\n\nHold out for two and a half minutes.");
		}
		else if (ms.worm_timer && qcvm->time >= ms.worm_deadline)
			Worm_Done ("You held out");
	}
	edict_t *b = EDICT_NUM (ms.beacon);
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t *pl = M_Player (i);
		if (!pl)
			continue;
		const qboolean near = M_Dist (pl->v.origin, b->v.origin) < 72 && M_Sight (pl->v.origin, b->v.origin);
		if (near && ms.worm_done)
		{
			M_Note ("extracted", svs.clients[i].name);
			SV_Terrain_MissionComplete (ms.started);
			return;
		}
		const int state = 1 + ms.worm_done * 2 + near;
		if (ms.reported[i] != state && !(state == 1 && ms.reported[i]))
		{
			ms.reported[i] = state;
			if (state == 2)
				M_Centerprint (&svs.clients[i], "The drop point\n\nKill the worm, or outlast it, first.");
			else if (state == 1)
				M_Centerprint (&svs.clients[i], va ("Worm Hunt\nAn ice worm hunts these caves.\nKill it, or outlast %d of its attacks,\nthen come back here.", q_max (1, (int)mission_worm_bursts.value)));
		}
	}
}

/* ---------------------------------------------------------------------------------------------
 * Deep Hold (MISSION_CLEAR): 3 big holdout caverns + quick-clear galleries + furthest-room
 * extraction defense, tied to the connector Christmas lights via //mission_rooms.
 * ------------------------------------------------------------------------------------------ */

static int Clear_RoomGuardsAlive (int r)
{
	if (r < 0 || r >= TERRAIN_PLAN_ROOMS || !terrain_active || !terrain_active->plan || r >= terrain_active->plan->num_rooms)
		return 0;
	const terrain_plan_room_t *rm = &terrain_active->plan->rooms[r];
	const float				   limit = q_max (rm->rx, rm->ry) + 380.0f;
	int						   alive = 0;
	for (int i = 0; i < ms.room_nguards[r]; ++i)
	{
		const int e = ms.room_guards[r][i];
		if (e <= 0 || e >= qcvm->num_edicts)
			continue;
		edict_t *ed = EDICT_NUM (e);
		if (ed->free || ed->v.health <= 0)
			continue;
		const float dx = ed->v.origin[0] - rm->center[0], dy = ed->v.origin[1] - rm->center[1];
		if (dx * dx + dy * dy <= limit * limit)
			++alive;
	}
	return alive;
}

static void Clear_PickFurthestExtract (int from_room, int *out_room, vec3_t out_spot)
{
	const terrain_plan_t *plan = terrain_active ? terrain_active->plan : NULL;
	*out_room = -1;
	if (!plan || plan->num_rooms <= 0)
		return;
	int hop[TERRAIN_PLAN_ROOMS];
	for (int i = 0; i < TERRAIN_PLAN_ROOMS; ++i)
		hop[i] = 999;
	int q[TERRAIN_PLAN_ROOMS], head = 0, tail = 0;
	if (from_room >= 0 && from_room < plan->num_rooms)
	{
		hop[from_room] = 0;
		q[tail++] = from_room;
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
	// Tier 0 (preferred): the 3 non-drill gallery caverns (role == 2, not in hold_mask) — spacious fights without repeating a drill room.
	// Tier 1 (fallback): another big gallery cavern (role == 2, != from_room).
	// Tier 2 (last resort): any non-pocket room (!= from_room).
	for (int tier = 0; tier < 3 && *out_room < 0; ++tier)
	{
		float best_score = -1e9f;
		for (int r = 0; r < plan->num_rooms; ++r)
		{
			if (r == from_room)
				continue;
			const terrain_plan_room_t *rm = &plan->rooms[r];
			const qboolean			   is_gallery = rm->role == 2;
			const qboolean			   is_drill = ((ms.hold_mask >> r) & 1u) != 0;
			if (tier == 0 && (!is_gallery || is_drill))
				continue;
			if (tier == 1 && !is_gallery)
				continue;
			if (tier == 2 && rm->role == 4)
				continue;
			vec3_t spot;
			if (!SV_Terrain_FindFloorNear (rm->center, 220.0f, spot))
				continue;
			const float d = from_room >= 0 ? M_Dist (rm->center, plan->rooms[from_room].center) : 0.0f;
			const float hscore = hop[r] < 999 ? (float)hop[r] * 900.0f : 0.0f;
			const float area = rm->rx * rm->ry;
			const float shaft_pen = (rm->macro == 5) ? -1200.0f : 0.0f; // avoid narrow vertical shafts when a wide gallery exists
			const float score = hscore + d + area * 0.008f + shaft_pen;
			if (score > best_score)
			{
				best_score = score;
				*out_room = r;
				VectorCopy (spot, out_spot);
			}
		}
	}
}

static void Clear_Activated (int targets[2], int beacon)
{
	M_Precache (DRILL_MODEL);
	M_Precache (BEACON_MODEL);
	M_PrecacheSound (DRILL_SOUND);
	M_PrecacheSound (KEY_SOUND);
	M_PrecacheSound (WARD_SOUND);
	// Strip highlight from stock targets; all galleries have normal guards here
	for (int i = 0; i < 2; ++i)
		if (targets[i] > 0 && targets[i] < qcvm->num_edicts && !EDICT_NUM (targets[i])->free)
			EDICT_NUM (targets[i])->v.effects = (int)EDICT_NUM (targets[i])->v.effects & ~(EF_BRIGHTFIELD | EF_DIMLIGHT);
	ms.beacon = beacon;
	if (beacon > 0 && beacon < qcvm->num_edicts && !EDICT_NUM (beacon)->free)
	{
		edict_t *b = EDICT_NUM (beacon);
		b->v.modelindex = 0; // lift stays hidden until the extraction button calls it
		b->v.effects = 0;
		SV_LinkEdict (b, false);
	}
	const terrain_plan_t *plan = terrain_active ? terrain_active->plan : NULL;
	if (!plan || plan->num_rooms <= 0)
	{
		// Fallback on non-macro caves: behave like a single hold at targets[1]
		edict_t *hk = EDICT_NUM (targets[1]);
		vec3_t	 at = {hk->v.origin[0], hk->v.origin[1], hk->v.origin[2] + hk->v.mins[2]};
		edict_t *d = M_Marker ("mission_button", DRILL_MODEL, at);
		d->v.solid = SOLID_BBOX;
		d->v.takedamage = DAMAGE_NO;
		d->v.effects = EF_DIMLIGHT;
		M_SET (d->v.mins, -20, -20, 0);
		M_SET (d->v.maxs, 20, 20, 60);
		SV_LinkEdict (d, false);
		ms.holds[0].room = 0;
		ms.holds[0].ent = NUM_FOR_EDICT (d);
		ms.holds[0].state = 0;
		ms.nholds = 1;
		ms.hold_mask = 1u;
		ms.rooms_seq++;
		return;
	}
	int entry_room = 0;
	for (int r = 0; r < plan->num_rooms; ++r)
		if (plan->rooms[r].role == 0)
		{
			entry_room = r;
			break;
		}
	ms.cleared_mask = 1u << entry_room;
	ms.discovered_mask = 1u << entry_room;

	// Rank galleries (role == 2) by horizontal floor area, preferring non-shaft (macro != 5) for the 3 big holds
	int	  cands[TERRAIN_PLAN_ROOMS];
	float cscore[TERRAIN_PLAN_ROOMS];
	int	  ncands = 0;
	for (int r = 0; r < plan->num_rooms; ++r)
	{
		if (plan->rooms[r].role != 2)
			continue;
		cands[ncands] = r;
		cscore[ncands] = plan->rooms[r].rx * plan->rooms[r].ry + (plan->rooms[r].macro != 5 ? 200000.0f : 0.0f);
		++ncands;
	}
	for (int a = 0; a < ncands; ++a)
	{
		int best = a;
		for (int b = a + 1; b < ncands; ++b)
			if (cscore[b] > cscore[best])
				best = b;
		if (best != a)
		{
			const int	tr = cands[a];
			const float ts = cscore[a];
			cands[a] = cands[best];
			cscore[a] = cscore[best];
			cands[best] = tr;
			cscore[best] = ts;
		}
	}
	for (int i = 0; i < ncands && ms.nholds < CLEAR_MAX_HOLDS; ++i)
	{
		const int				   r = cands[i];
		const terrain_plan_room_t *rm = &plan->rooms[r];
		vec3_t					   spot;
		if (!SV_Terrain_FindFloorNear (rm->center, 220.0f, spot))
			continue;
		spot[2] -= 24.0f; // KarstFloor returns player origin 26u above floor
		edict_t *d = M_Marker ("mission_button", DRILL_MODEL, spot);
		d->v.solid = SOLID_BBOX;
		d->v.takedamage = DAMAGE_NO;
		d->v.skin = 0;
		d->v.effects = EF_DIMLIGHT;
		M_SET (d->v.mins, -20, -20, 0);
		M_SET (d->v.maxs, 20, 20, 60);
		SV_LinkEdict (d, false);
		ms.holds[ms.nholds].room = r;
		ms.holds[ms.nholds].ent = NUM_FOR_EDICT (d);
		ms.holds[ms.nholds].state = 0;
		ms.hold_mask |= 1u << r;
		++ms.nholds;
	}
	// Assign initial placed monsters to their nearest non-entrance room
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		if (ed->free || ed->v.health <= 0 || !((int)ed->v.flags & FL_MONSTER))
			continue;
		int	  best_r = -1;
		float best_d = 1e9f;
		for (int r = 0; r < plan->num_rooms; ++r)
		{
			if (r == entry_room)
				continue;
			const float d = M_Dist (ed->v.origin, plan->rooms[r].center);
			if (d < best_d)
			{
				best_d = d;
				best_r = r;
			}
		}
		if (best_r >= 0 && ms.room_nguards[best_r] < CLEAR_MAX_GUARDS)
			ms.room_guards[best_r][ms.room_nguards[best_r]++] = e;
	}
	ms.rooms_seq++;
	Con_Printf ("mission: clear, %d rooms (%d edges), %d holdout caverns (mask 0x%x), entry %d\n", plan->num_rooms, plan->num_edges, ms.nholds, ms.hold_mask,
		entry_room);
}

static void Clear_StartHold (int h, edict_t *btn, double duration, qboolean heavy)
{
	const int stages = (int)CLAMP (1.0f, mission_hold_stages.value, 6.0f);
	ms.hold_left = q_max (5.0, duration);
	ms.hold_last = qcvm->time;
	ms.stage = 0;
	ms.stalled = ms.shown_stalled = false;
	ms.shown = -1;
	ms.shown_at = 0;
	ms.ntraps = ms.traps_dropped = 0;
	if (h >= 0)
	{
		ms.holds[h].state = 1;
		ms.active_hold = h;
		ms.active_room = ms.holds[h].room;
		btn->v.skin = 1;
		btn->v.effects = EF_BRIGHTFIELD | EF_DIMLIGHT; // pulsing yellow defend status (no EF_BRIGHTLIGHT blowout)
		Holdout_Traps (btn->v.origin);
	}
	else
	{
		ms.active_hold = -1;
		ms.active_room = ms.extract_room;
	}
	ms.rooms_seq++;
	M_SoundAll (DRILL_SOUND);
	SV_Director_HoldHeavy (heavy);
	hold_paced = SV_Director_HoldBegin (btn->v.origin);
	const float size = (heavy ? 1.15f : 0.85f) * q_max (0.0f, mission_hold_waves.value);
	ms.stage = 1;
	if (hold_paced)
		SV_Director_HoldStage (1, stages, q_max (5.0, duration), ms.hold_left, size);
	else if (size > 0)
		SV_Director_Beat (heavy ? "extract1" : "clear1", size, 1);
	ms.next_topup = qcvm->time + q_max (5.0f, mission_hold_topup.value);
	M_Note (heavy ? "extract_hold_started" : "clear_hold_started", va ("room %d", ms.active_room));
}

static void Clear_StartExtractHold (void)
{
	if (ms.clear_stage != 2 || ms.beacon <= 0 || EDICT_NUM (ms.beacon)->free)
		return;
	ms.clear_stage = 3;
	edict_t *b = EDICT_NUM (ms.beacon);
	Clear_StartHold (-1, b, q_max (5.0f, mission_extract_hold_time.value), true);
	M_CenterprintAll ("EXTRACTION DEFENSE!\nHold the lift against heavy resistance!");
}

static void Clear_ButtonHit (int h, edict_t *who)
{
	(void)who;
	if (ms.type != MISSION_CLEAR || ms.active_room >= 0 || h < 0 || h >= ms.nholds)
		return;
	if (ms.clear_stage == 1)
	{
		// Final button: pick the furthest room on the graph for extraction and reverse all Christmas lights!
		int	   ex_room = -1;
		vec3_t ex_spot = {0};
		Clear_PickFurthestExtract (ms.last_hold_room, &ex_room, ex_spot);
		if (ex_room >= 0 && ms.beacon > 0 && !EDICT_NUM (ms.beacon)->free)
		{
			edict_t *b = EDICT_NUM (ms.beacon);
			ex_spot[2] -= 4.0f;
			VectorCopy (ex_spot, b->v.origin);
			b->v.model = PR_SetEngineString (BEACON_MODEL);
			b->v.modelindex = SV_ModelIndex (BEACON_MODEL);
			b->v.effects = EF_BRIGHTFIELD | EF_DIMLIGHT;
			b->v.solid = SOLID_NOT;
			SV_LinkEdict (b, false);
			ms.extract_room = ex_room;
		}
		else if (ms.beacon > 0 && !EDICT_NUM (ms.beacon)->free)
		{
			edict_t *b = EDICT_NUM (ms.beacon);
			b->v.model = PR_SetEngineString (BEACON_MODEL);
			b->v.modelindex = SV_ModelIndex (BEACON_MODEL);
			b->v.effects = EF_BRIGHTFIELD | EF_DIMLIGHT;
			SV_LinkEdict (b, false);
			ms.extract_room = 0;
		}
		for (int i = 0; i < ms.nholds; ++i)
			if (ms.holds[i].ent > 0 && !EDICT_NUM (ms.holds[i].ent)->free)
				EDICT_NUM (ms.holds[i].ent)->v.effects = EF_DIMLIGHT | EF_QEX_CANDLELIGHT; // steady green: done
		ms.clear_stage = 2;
		ms.rooms_seq++;
		SV_Director_HoldHeavy (true);
		SV_Director_Beat ("extract_call", 1.15f, 0);
		M_SoundAll (WARD_SOUND);
		M_CenterprintAll ("Extraction lift dispatched to the far cavern!\nFollow the blinking lights back!");
		M_Note ("extract_called", va ("room %d", ms.extract_room));
		return;
	}
	if (ms.clear_stage != 0 || ms.holds[h].state != 0)
		return;
	const int r = ms.holds[h].room;
	const int alive = Clear_RoomGuardsAlive (r);
	if (alive > 0)
	{
		if (qcvm->time >= ms.btn_warn_at)
		{
			ms.btn_warn_at = qcvm->time + 2.0;
			M_CenterprintAll (va ("Clear the cavern's guards first! (%d left)", alive));
		}
		return;
	}
	edict_t *btn = EDICT_NUM (ms.holds[h].ent);
	int		 living = 0, gathered = 0;
	const float gather_r = q_max (160.0f, mission_gather_radius.value);
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t *pl = M_Player (i);
		if (!pl)
			continue;
		++living;
		if (M_Dist (pl->v.origin, btn->v.origin) <= gather_r)
			++gathered;
	}
	if (living > 1 && gathered < living)
	{
		if (qcvm->time >= ms.btn_warn_at)
		{
			ms.btn_warn_at = qcvm->time + 2.0;
			M_CenterprintAll (va ("Gather the crew by the beacon (%d/%d)\nthen hit it again to start!", gathered, living));
		}
		return;
	}
	Clear_StartHold (h, btn, q_max (5.0f, mission_clear_hold_time.value), false);
}

void SV_Mission_MeleeCheck (edict_t *player, const float eye[3], const float forward[3])
{
	if (ms.type != MISSION_CLEAR || qcvm->time < ms.melee_check_at)
		return;
	const float range = ((int)player->v.weapon == IT_LIGHTNING) ? 550.0f : 112.0f;
	if ((ms.clear_stage == 0 && ms.active_room < 0) || ms.clear_stage == 1)
	{
		for (int h = 0; h < ms.nholds; ++h)
		{
			if (ms.holds[h].ent <= 0 || EDICT_NUM (ms.holds[h].ent)->free)
				continue;
			edict_t	  *btn = EDICT_NUM (ms.holds[h].ent);
			const vec3_t ctr = {btn->v.origin[0], btn->v.origin[1], btn->v.origin[2] + 30.0f};
			vec3_t		 to;
			VectorSubtract (ctr, eye, to);
			const float proj = DotProduct (to, forward);
			if (proj < 0.0f || proj > range)
				continue;
			vec3_t closest;
			VectorMA (eye, proj, forward, closest);
			if (M_Dist (closest, ctr) <= 52.0f)
			{
				ms.melee_check_at = qcvm->time + 0.4;
				Clear_ButtonHit (h, player);
				return;
			}
		}
	}
	else if (ms.clear_stage == 2 && ms.beacon > 0 && !EDICT_NUM (ms.beacon)->free)
	{
		edict_t	  *b = EDICT_NUM (ms.beacon);
		const vec3_t ctr = {b->v.origin[0], b->v.origin[1], b->v.origin[2] + 32.0f};
		vec3_t		 to;
		VectorSubtract (ctr, eye, to);
		const float proj = DotProduct (to, forward);
		if (proj >= 0.0f && proj <= range)
		{
			vec3_t closest;
			VectorMA (eye, proj, forward, closest);
			if (M_Dist (closest, ctr) <= 64.0f)
			{
				ms.melee_check_at = qcvm->time + 0.4;
				Clear_StartExtractHold ();
			}
		}
	}
}

static void Clear_FinishActiveHold (const char *why)
{
	if (hold_paced)
		SV_Director_HoldEnd (why), hold_paced = false;
	SV_Director_HoldHeavy (false);
	if (ms.clear_stage == 3)
	{
		ms.clear_stage = 4;
		ms.active_room = -1;
		ms.hold_left = 0;
		ms.rooms_seq++;
		M_SoundAll (WARD_SOUND);
		M_CenterprintAll ("Extraction lift ready!\nStep onto the lift to escape!");
		M_Note ("extract_ready", why);
		return;
	}
	const int h = ms.active_hold;
	if (h < 0 || h >= ms.nholds)
		return;
	const int r = ms.holds[h].room;
	edict_t	 *btn = EDICT_NUM (ms.holds[h].ent);
	ms.holds[h].state = 2;
	ms.cleared_mask |= 1u << r;
	ms.last_hold_room = r;
	ms.active_room = -1;
	ms.active_hold = -1;
	ms.hold_left = 0;
	++ms.holds_done;
	ms.rooms_seq++;
	btn->v.skin = 0;
	btn->v.frame = 0;
	SV_Director_DropSupply (btn->v.origin, 2); // reward the hold with tailored ammo backpacks
	M_SoundAll (DRILL_SOUND);
	if (ms.holds_done >= ms.nholds)
	{
		ms.clear_stage = 1;
		btn->v.effects = EF_BRIGHTFIELD | EF_DIMLIGHT | EF_QEX_CANDLELIGHT; // pulsing green: ready to call extraction
		M_CenterprintAll ("All caverns secured!\nHit the green beacon to call extraction!");
		M_Note ("clear_all_holds_done", va ("%d/%d", ms.holds_done, ms.nholds));
	}
	else
	{
		btn->v.effects = EF_DIMLIGHT | EF_QEX_CANDLELIGHT; // steady green: done
		M_CenterprintAll (va ("Cavern secured! (%d/%d)\nFollow the blinking lights to the next cavern.", ms.holds_done, ms.nholds));
		M_Note ("clear_hold_done", va ("room %d (%d/%d)", r, ms.holds_done, ms.nholds));
	}
}

static void Clear_Frame (void)
{
	const terrain_plan_t *plan = terrain_active ? terrain_active->plan : NULL;
	// 1. Track room discovery and auto-clear smaller non-holdout rooms once visited and cleared of initial guards
	if (plan && plan->num_rooms > 0)
	{
		for (int i = 0; i < svs.maxclients; ++i)
		{
			edict_t *pl = M_Player (i);
			if (!pl)
				continue;
			for (int r = 0; r < plan->num_rooms; ++r)
			{
				if ((ms.discovered_mask >> r) & 1u)
					continue;
				const terrain_plan_room_t *rm = &plan->rooms[r];
				const float				   dx = pl->v.origin[0] - rm->center[0], dy = pl->v.origin[1] - rm->center[1];
				const float				   rad = q_max (rm->rx, rm->ry) + 140.0f;
				if (dx * dx + dy * dy <= rad * rad && pl->v.origin[2] >= rm->center[2] - 96.0f && pl->v.origin[2] <= rm->center[2] + rm->h + 96.0f)
					ms.discovered_mask |= 1u << r;
			}
		}
		for (int r = 0; r < plan->num_rooms; ++r)
		{
			if (((ms.cleared_mask >> r) & 1u) || ((ms.hold_mask >> r) & 1u) || !((ms.discovered_mask >> r) & 1u))
				continue;
			if (Clear_RoomGuardsAlive (r) == 0)
			{
				ms.cleared_mask |= 1u << r;
				ms.rooms_seq++;
				M_SoundAll (KEY_SOUND);
				M_Note ("room_cleared", va ("room %d (%s)", r, plan->rooms[r].name));
				if (plan->rooms[r].role == 2 && ms.active_room < 0 && ms.clear_stage == 0)
					M_CenterprintAll ("Passage secured!\nLights updated - follow the blinking path.");
			}
		}
	}
	// 2. Extraction travel: start extraction defense when any living player approaches the lift
	if (ms.clear_stage == 2 && ms.beacon > 0 && !EDICT_NUM (ms.beacon)->free)
	{
		edict_t *b = EDICT_NUM (ms.beacon);
		for (int i = 0; i < svs.maxclients; ++i)
		{
			edict_t *pl = M_Player (i);
			if (pl && M_Dist (pl->v.origin, b->v.origin) <= 520.0f)
			{
				Clear_StartExtractHold ();
				break;
			}
		}
	}
	// 3. Active holdout tick (big gallery hold or extraction defense)
	if (ms.active_room < 0)
		return;
	const qboolean extract_hold = (ms.clear_stage == 3);
	edict_t		  *anchor = extract_hold ? EDICT_NUM (ms.beacon) : (ms.active_hold >= 0 ? EDICT_NUM (ms.holds[ms.active_hold].ent) : NULL);
	if (!anchor || anchor->free)
		return;
	int near = 0;
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t *pl = M_Player (i);
		if (pl && M_Dist (pl->v.origin, anchor->v.origin) <= q_max (mission_hold_radius.value, 750.0f))
			++near;
	}
	const int	 stages = (int)CLAMP (1.0f, mission_hold_stages.value, 6.0f);
	const double total = q_max (5.0f, extract_hold ? mission_extract_hold_time.value : mission_clear_hold_time.value);
	const double dt = qcvm->time - ms.hold_last;
	ms.hold_last = qcvm->time;
	if (hold_paced)
		SV_Director_HoldTick (near ? dt : 0.0, ms.hold_left - (near ? dt : 0.0));
	if (!near)
	{
		if (!ms.stalled)
		{
			ms.stalled = true;
			M_Note ("hold_stalled", NULL);
		}
	}
	else
	{
		if (ms.stalled)
			M_Note ("hold_resumed", NULL);
		ms.stalled = false;
		ms.hold_left -= dt;
	}
	if (!extract_hold)
	{
		anchor->v.skin = ms.stalled ? 2 : 1;
		anchor->v.frame = ms.stalled ? 0 : 1 + ((int)(qcvm->time * 4.0) & 1);
	}
	if (ms.hold_left <= 0.0)
	{
		Clear_FinishActiveHold ("timer");
		return;
	}
	const int stage = 1 + (int)((total - ms.hold_left) / (total / stages));
	if (stage > ms.stage && stage <= stages)
	{
		ms.stage = stage;
		const float size = ((extract_hold ? 1.15f : 0.85f) + 0.45f * (float)(stage - 1)) * q_max (0.0f, mission_hold_waves.value);
		if (hold_paced)
			SV_Director_HoldStage (stage, stages, total, ms.hold_left, size);
		else if (size > 0)
			SV_Director_Beat (va ("%s%d", extract_hold ? "extract" : "clear", stage), size, 1);
		ms.next_topup = qcvm->time + q_max (5.0f, mission_hold_topup.value);
		M_Note ("hold_stage", va ("%d of %d", stage, stages));
	}
	const int left = (int)ceil (ms.hold_left);
	if (left != ms.shown || ms.stalled != ms.shown_stalled || (ms.stalled && qcvm->time - ms.shown_at >= 3.0))
	{
		ms.shown = left;
		ms.shown_stalled = ms.stalled;
		ms.shown_at = qcvm->time;
		const char *title = extract_hold ? "EXTRACTION DEFENSE" : "CAVERN HOLD";
		M_CenterprintAll (ms.stalled ? va ("%s PAUSED  %d:%02d\n\nReturn to the %s!", title, left / 60, left % 60, extract_hold ? "lift" : "beacon") :
			va ("%s  %d:%02d\nWave %d of %d%s%s", title, left / 60, left % 60, ms.stage, stages,
				hold_paced && *SV_Director_HoldWarning () ? "\n" : "", hold_paced ? SV_Director_HoldWarning () : ""));
	}
}

/* ---------------------------------------------------------------------------------------------
 * Hooks
 * ------------------------------------------------------------------------------------------ */

// One line with where things are, for tools/session/topdown.py and tests.
static void M_PrintMarks (const char *what, int e)
{
	if (e > 0 && e < qcvm->num_edicts && !EDICT_NUM (e)->free)
		Con_Printf (" %s:%.0f,%.0f,%.0f", what, EDICT_NUM (e)->v.origin[0], EDICT_NUM (e)->v.origin[1], EDICT_NUM (e)->v.origin[2]);
}

static void M_Marks (const int targets[2], int beacon)
{
	Con_Printf ("mission: marks");
	for (int e = 1; e < qcvm->num_edicts; ++e)
		if (!EDICT_NUM (e)->free && !strcmp (PR_GetString (EDICT_NUM (e)->v.classname), "info_player_start"))
		{
			M_PrintMarks ("start", e);
			break;
		}
	if (targets)
	{
		M_PrintMarks (ms.type == MISSION_HOLDOUT ? "drill" : "target0", targets[0]);
		if (targets[1] != targets[0])
			M_PrintMarks (ms.type == MISSION_VAULTS ? "warded" : "target1", targets[1]);
	}
	M_PrintMarks ("beacon", beacon);
	Con_Printf ("\n");
}

void SV_Mission_KarstActivated (int targets[2], int beacon)
{
	if (ms.type == MISSION_VAULTS)
		Vaults_Activated (targets);
	else if (ms.type == MISSION_HOLDOUT)
		Holdout_Activated (targets);
	else if (ms.type == MISSION_CLEAR)
		Clear_Activated (targets, beacon);
	M_Marks (targets, beacon);
}

unsigned SV_Mission_Gate (unsigned dead)
{
	if (ms.type == MISSION_HOLDOUT)
		return ms.hold == 2 ? 3u : 0u; // the drill, not the targets, opens extraction
	if (ms.type == MISSION_CLEAR)
		return ms.clear_stage == 4 ? 3u : 0u; // extraction opens only after the extraction defense completes
	return dead;
}

const char *SV_Mission_Message (unsigned dead, qboolean near)
{
	if (ms.type == MISSION_VAULTS)
	{
		if ((dead & 3) == 3)
			return "Both guardians defeated\nGet to the extraction beacon.";
		if (ms.pump)
			return dead & 1 ? "Charge the key at the drill before the ward." :
				ms.cache ? "Defeat the ogre, charge its key at the drill.\nOptional: rescue the seal for lightning." : "Defeat the ogre and charge its key at the drill.";
		if (near)
			return ms.ward_on ? "Extraction locked\nDefeat the ogre guardian, carry its key\nto the warded death knight and defeat it."
							  : "Extraction locked\nThe ward is down: defeat the death knight first.";
		if (!ms.ward_on && ms.warded)
			return "The ward is down\nDefeat the death knight.";
		if (dead & 1)
			return "The ogre guardian is down\nCarry its key to the warded death knight.";
		return "Vault Run\nDefeat the glowing ogre guardian and take its key.\nThe death knight in the vaults is warded until the key comes.";
	}
	if (ms.type == MISSION_HOLDOUT)
	{
		if ((dead & 3) == 3)
			return "The drill is through\nGet to the extraction beacon.";
		if (near)
			return "Extraction locked\nStart the drill and hold the area first.";
		return "Drill Holdout\nFind the glowing relay in the galleries and stand by it.\nHold the area until the drill is through.";
	}
	if (ms.type == MISSION_CLEAR)
	{
		if ((dead & 3) == 3)
			return "Extraction lift ready\nStep onto the lift to escape.";
		if (ms.clear_stage == 3)
			return "Extraction Defense\nHold the lift until the timer finishes.";
		if (ms.clear_stage == 2)
			return "Extraction Called\nFollow the blinking lights to the far cavern lift.";
		if (ms.clear_stage == 1)
			return "All caverns secured\nHit the beacon button to call extraction.";
		return "Deep Hold\nFollow the blinking lights into uncleared caverns.\nClear guards, gather by the beacon, and hit it to start the hold.";
	}
	return NULL;
}

void SV_Mission_Frame (void)
{
	if (!ms.type || !sv.active || SV_Terrain_KarstComplete ())
		return;
	if (!ms.started)
		for (int i = 0; i < svs.maxclients && !ms.started; ++i)
			if (M_Player (i))
				ms.started = qcvm->time;
	if (!ms.started)
		return;
	if (!ms.noted && (SV_Director_Active () || ms.type == MISSION_WORM || qcvm->time - ms.started > 2.0))
	{
		ms.noted = true;
		M_Note ("start", va ("map %s seed %u", sv.name, terrain_active ? terrain_active->seed : 0u));
	}
	if (ms.type == MISSION_VAULTS)
		Vaults_Frame ();
	else if (ms.type == MISSION_HOLDOUT)
		Holdout_Frame ();
	else if (ms.type == MISSION_WORM)
		Worm_Frame ();
	else if (ms.type == MISSION_CLEAR)
		Clear_Frame ();
}

/* ---------------------------------------------------------------------------------------------
 * The objective snapshot (objective.h): derived each frame from the state above, the Karst Survey's, the hub's
 * and the Titan's; never a second script. Sent to each pinned client as "//mission_obj".
 * ------------------------------------------------------------------------------------------ */

static struct
{
	int			   generation;
	obj_snapshot_t cur;	   // the last committed snapshot (what clients are sent)
	double		   cur_at; // server realtime it was committed
	int			   built_frame;
	int			   logged_kind, logged_phase, logged_count, logged_carrier;
	struct
	{
		qboolean live;
		int		 seq;
		int		 rooms_seq;
		double	 at;
	} sent[MAX_SCOREBOARD];
} obj;

static void Obj_NewMap (void)
{
	const int generation = obj.generation + 1;
	memset (&obj, 0, sizeof (obj));
	obj.generation = generation;
	obj.built_frame = -1;
	obj.logged_kind = obj.logged_phase = -1;
	obj.cur.generation = generation;
	obj.cur.timer = -1;
}

static void Obj_Target (obj_snapshot_t *o, int type, int id, const float pos[3])
{
	if (o->num_targets >= OBJ_MAX_TARGETS)
		return;
	obj_target_t *t = &o->targets[o->num_targets++];
	t->type = type;
	t->id = id;
	VectorCopy (pos, t->pos);
}

// an edict that still stands for something (not freed, alive if it can die)
static void Obj_EdictTarget (obj_snapshot_t *o, int type, int e)
{
	if (e <= 0 || e >= qcvm->num_edicts)
		return;
	edict_t *ed = EDICT_NUM (e);
	if (ed->free || (ed->v.takedamage && ed->v.health <= 0))
		return;
	Obj_Target (o, type, e, ed->v.origin);
}

static void Obj_Clock (char *out, size_t size, int seconds)
{
	seconds = q_max (0, seconds);
	q_snprintf (out, size, "%d:%02d", seconds / 60, seconds % 60);
}

static void Obj_Build (obj_snapshot_t *o)
{
	memset (o, 0, sizeof (*o));
	o->generation = obj.generation;
	o->timer = -1;
	if (SV_Giant_Objective (o))
		return;
	unsigned  dead = 0;
	int		  targets[2] = {0, 0}, beacon = 0;
	SV_Terrain_KarstState (&dead, targets, &beacon);
	// any Karst recipe (1-7): its targets and beacon exist (KarstState's return is only nonzero from recipe 5 up)
	const qboolean karst = beacon > 0 && targets[0] > 0 && targets[1] > 0;
	const int	   type = ms.type;
	if (!karst && type != MISSION_WORM)
	{
		SV_Hub_Objective (o); // the hub, or nothing (kind none)
		return;
	}
	o->kind = type == MISSION_VAULTS ? OBJ_KIND_VAULTS : type == MISSION_HOLDOUT ? OBJ_KIND_HOLDOUT : type == MISSION_WORM ? OBJ_KIND_WORM :
			  type == MISSION_CLEAR ? OBJ_KIND_CLEAR : OBJ_KIND_SURVEY;
	if (SV_Terrain_KarstComplete ())
	{
		o->phase = OBJ_PHASE_DONE;
		q_strlcpy (o->action, SV_Hub_RunActive () ? "Mission complete - back to the hub" : "Mission complete", sizeof (o->action));
		return;
	}
	char clock[16];
	if (type == MISSION_WORM)
	{
		if (ms.worm_done)
		{
			o->phase = OBJ_PHASE_EXTRACT;
			q_strlcpy (o->action, "Return to the drop point", sizeof (o->action));
			Obj_EdictTarget (o, OBJ_TARGET_EXTRACT, ms.beacon);
		}
		else if (ms.worm_timer)
		{
			o->phase = OBJ_PHASE_WORM_TIMER;
			o->timer = (int)ceil (q_max (0.0, ms.worm_deadline - qcvm->time));
			Obj_Clock (clock, sizeof (clock), o->timer);
			q_snprintf (o->action, sizeof (o->action), "Hold out - %s", clock);
		}
		else
		{
			// the worm's position is never in the snapshot: a buried worm stays hidden
			o->phase = OBJ_PHASE_WORM_HUNT;
			o->count = ms.worm_bursts_seen;
			o->total = q_max (1, (int)mission_worm_bursts.value);
			q_snprintf (o->action, sizeof (o->action), "Kill the worm or outlast it - %d/%d", o->count, o->total);
		}
		return;
	}
	if (type == MISSION_CLEAR)
	{
		const int stages = (int)CLAMP (1.0f, mission_hold_stages.value, 6.0f);
		if (ms.clear_stage == 4)
		{
			o->phase = OBJ_PHASE_EXTRACT;
			q_strlcpy (o->action, "Step onto the extraction lift", sizeof (o->action));
			Obj_EdictTarget (o, OBJ_TARGET_EXTRACT, ms.beacon);
			return;
		}
		if (ms.clear_stage == 3)
		{
			o->phase = OBJ_PHASE_CLEAR_EXTRACT_DEFEND;
			o->timer = (int)ceil (ms.hold_left);
			o->count = ms.stage;
			o->total = stages;
			Obj_Clock (clock, sizeof (clock), o->timer);
			Obj_EdictTarget (o, OBJ_TARGET_EXTRACT, ms.beacon);
			q_snprintf (o->action, sizeof (o->action), ms.stalled ? "Paused - return to the lift - %s" : "Defend extraction - %s - wave %d/%d", clock, ms.stage,
				stages);
			return;
		}
		if (ms.clear_stage == 2)
		{
			o->phase = OBJ_PHASE_EXTRACT;
			q_strlcpy (o->action, "Follow the lights to extraction", sizeof (o->action));
			Obj_EdictTarget (o, OBJ_TARGET_EXTRACT, ms.beacon);
			return;
		}
		if (ms.clear_stage == 1)
		{
			o->phase = OBJ_PHASE_CLEAR_FINAL_BTN;
			o->count = ms.holds_done;
			o->total = ms.nholds;
			q_strlcpy (o->action, "Hit the beacon button to call extraction", sizeof (o->action));
			for (int h = 0; h < ms.nholds; ++h)
				if (ms.holds[h].room == ms.last_hold_room)
					Obj_EdictTarget (o, OBJ_TARGET_DRILL, ms.holds[h].ent);
			return;
		}
		if (ms.active_room >= 0 && ms.active_hold >= 0)
		{
			o->phase = ms.stalled ? OBJ_PHASE_CLEAR_HOLD_STALLED : OBJ_PHASE_CLEAR_HOLD;
			o->timer = (int)ceil (ms.hold_left);
			o->count = ms.stage;
			o->total = stages;
			Obj_Clock (clock, sizeof (clock), o->timer);
			Obj_EdictTarget (o, OBJ_TARGET_DRILL, ms.holds[ms.active_hold].ent);
			q_snprintf (o->action, sizeof (o->action), ms.stalled ? "Paused - return to the beacon - %s" : "Hold the cavern - %s - wave %d/%d", clock,
				ms.stage, stages);
			return;
		}
		// Exploration phase: do NOT wallhack unvisited rooms; only show discovered unheld beacons
		o->phase = OBJ_PHASE_CLEAR_EXPLORE;
		o->count = ms.holds_done;
		o->total = ms.nholds;
		for (int h = 0; h < ms.nholds; ++h)
			if (ms.holds[h].state == 0 && ((ms.discovered_mask >> ms.holds[h].room) & 1u))
				Obj_EdictTarget (o, OBJ_TARGET_DRILL, ms.holds[h].ent);
		q_snprintf (o->action, sizeof (o->action), "Follow the lights - hold caverns %d/%d", ms.holds_done, ms.nholds);
		return;
	}
	if ((dead & 3) == 3)
	{
		o->phase = OBJ_PHASE_EXTRACT;
		q_strlcpy (o->action, "Get to the extraction beacon", sizeof (o->action));
		Obj_EdictTarget (o, OBJ_TARGET_EXTRACT, beacon);
		return;
	}
	if (type == MISSION_VAULTS && ms.warded)
	{
		if (!ms.ward_on)
		{
			o->phase = OBJ_PHASE_WARD_DOWN;
			q_strlcpy (o->action, (dead & 1) ? "Ward down - kill the knight" : "Ward down - kill the knight and the ogre", sizeof (o->action));
			if (!(dead & 2))
				Obj_EdictTarget (o, OBJ_TARGET_MONSTER, ms.warded);
			if (!(dead & 1))
				Obj_EdictTarget (o, OBJ_TARGET_MONSTER, ms.guardian);
		}
		else if (ms.holder)
		{
			o->phase = OBJ_PHASE_KEY_CARRIED;
			o->carrier = ms.holder;
			q_snprintf (o->action, sizeof (o->action), "Escort %.15s to the blue knight", svs.clients[ms.holder - 1].name);
			Obj_Target (o, OBJ_TARGET_CARRIER, ms.holder, EDICT_NUM (ms.holder)->v.origin);
			if (ms.pump)
			{
				q_strlcpy (o->action, "Carry the key to the drill", sizeof (o->action));
				Obj_EdictTarget (o, OBJ_TARGET_DRILL, ms.pump);
			}
			else
				Obj_Target (o, OBJ_TARGET_WARD, ms.warded, EDICT_NUM (ms.warded)->v.origin);
		}
		else if (ms.key)
		{
			o->phase = OBJ_PHASE_KEY_GROUND;
			q_strlcpy (o->action, "Take the vault key", sizeof (o->action));
			Obj_EdictTarget (o, OBJ_TARGET_KEY, ms.key);
		}
		else
		{
			o->phase = OBJ_PHASE_KEY_GUARDIAN;
			q_strlcpy (o->action, "Kill the glowing ogre for the key", sizeof (o->action));
			Obj_EdictTarget (o, OBJ_TARGET_MONSTER, ms.guardian);
			if (ms.cache)
				q_strlcpy (o->action, "Kill ogre / optional: rescue seal", sizeof (o->action));
		}
		if (ms.cache)
			Obj_EdictTarget (o, OBJ_TARGET_RELAY, ms.cache);
		return;
	}
	if (type == MISSION_HOLDOUT && ms.drill)
	{
		const int stages = (int)CLAMP (1.0f, mission_hold_stages.value, 6.0f);
		if (ms.hold == 2)
		{
			o->phase = OBJ_PHASE_EXTRACT;
			q_strlcpy (o->action, "Get to the extraction beacon", sizeof (o->action));
			Obj_EdictTarget (o, OBJ_TARGET_EXTRACT, beacon);
			return;
		}
		Obj_EdictTarget (o, OBJ_TARGET_DRILL, ms.drill);
		if (ms.hold == 0)
		{
			o->phase = OBJ_PHASE_DRILL_FIND;
			q_strlcpy (o->action, "Find the drill and stand by it", sizeof (o->action));
			return;
		}
		o->timer = (int)ceil (ms.hold_left);
		o->count = ms.stage;
		o->total = stages;
		Obj_Clock (clock, sizeof (clock), o->timer);
		o->phase = ms.stalled ? OBJ_PHASE_DRILL_STALLED : OBJ_PHASE_DRILL_RUNNING;
		if (ms.stalled)
			q_snprintf (o->action, sizeof (o->action), "Paused - return to the drill - %s", clock);
		else
			q_snprintf (o->action, sizeof (o->action), "Stay by the drill - %s - wave %d/%d", clock, ms.stage, stages);
		return;
	}
	// the survey (and a variant whose own objective is not set up yet): both glowing targets, then the survivor
	o->kind = OBJ_KIND_SURVEY;
	o->phase = OBJ_PHASE_TARGETS;
	o->total = 2;
	o->count = (int)(dead & 1) + (int)((dead >> 1) & 1);
	for (int i = 0; i < 2; ++i)
		if (!(dead & (1u << i)))
			Obj_EdictTarget (o, OBJ_TARGET_MONSTER, targets[i]);
	q_snprintf (o->action, sizeof (o->action), o->count ? "Kill the last glowing target - %d/2" : "Kill both glowing targets - %d/2", o->count);
}

static qboolean Obj_SameButMoved (const obj_snapshot_t *a, const obj_snapshot_t *b, qboolean *moved)
{
	*moved = false;
	if (a->kind != b->kind || a->phase != b->phase || a->count != b->count || a->total != b->total || a->timer != b->timer ||
		a->carrier != b->carrier || a->num_targets != b->num_targets || strcmp (a->action, b->action))
		return false;
	for (int i = 0; i < a->num_targets; ++i)
	{
		if (a->targets[i].type != b->targets[i].type || a->targets[i].id != b->targets[i].id)
			return false;
		if (M_Dist (a->targets[i].pos, b->targets[i].pos) > OBJ_MOVE_EPSILON)
			*moved = true;
	}
	return true;
}

// once a server frame: rebuild, and commit a new sequence on a change (a move alone at most every OBJ_MOVE_INTERVAL)
static void Obj_Update (void)
{
	if (obj.built_frame == host_framecount)
		return;
	obj.built_frame = host_framecount;
	obj_snapshot_t next;
	Obj_Build (&next);
	qboolean	   moved;
	const qboolean same = obj.cur.seq && Obj_SameButMoved (&next, &obj.cur, &moved);
	if (same && (!moved || realtime - obj.cur_at < OBJ_MOVE_INTERVAL))
		return;
	next.seq = obj.cur.seq + 1;
	obj.cur = next;
	obj.cur_at = realtime;
	// one console line per step (not per second of a countdown or per move), for logs and tests
	if (next.kind != obj.logged_kind || next.phase != obj.logged_phase || next.count != obj.logged_count || next.carrier != obj.logged_carrier)
	{
		obj.logged_kind = next.kind;
		obj.logged_phase = next.phase;
		obj.logged_count = next.count;
		obj.logged_carrier = next.carrier;
		Con_Printf ("objective: gen %d seq %d kind %d phase %d count %d/%d carrier %d targets %d \"%s\"\n", next.generation, next.seq, next.kind, next.phase,
			next.count, next.total, next.carrier, next.num_targets, next.action);
	}
}

static void Obj_Clean (char *out, size_t size, const char *in)
{
	size_t n = 0;
	for (; *in && n + 1 < size; ++in)
	{
		const unsigned char c = (unsigned char)*in;
		out[n++] = (c < 32 || c == '"' || c == ';' || c == '\\' || c == 127) ? ' ' : (char)c;
	}
	out[n] = 0;
}

void SV_Objective_SendToClient (client_t *client)
{
	const int slot = (int)(client - svs.clients);
	if (slot < 0 || slot >= MAX_SCOREBOARD || !sv.active || qcvm != &sv.qcvm)
		return;
	if (!client->active || !client->spawned || !client->netconnection || client->protocol_qsvr != QSVR_PROTOCOL_PINNED)
	{
		obj.sent[slot].live = false;
		return;
	}
	Obj_Update ();
	if (!obj.sent[slot].live)
	{
		obj.sent[slot].live = true;
		obj.sent[slot].seq = 0; // a new or returning client gets the snapshot now
		obj.sent[slot].rooms_seq = -1;
	}
	// Sync //mission_rooms for Deep Hold (hallway Christmas lights + cleared room lights)
	if (ms.type == MISSION_CLEAR && obj.sent[slot].rooms_seq != ms.rooms_seq)
	{
		const int guide = (ms.clear_stage == 1) ? ms.last_hold_room : -1;
		char	  rcmd[128];
		q_snprintf (rcmd, sizeof (rcmd), "//mission_rooms %d %u %u %d %d %d\n", obj.generation, ms.cleared_mask, ms.hold_mask, ms.active_room,
			ms.extract_room, guide);
		sizebuf_t *rmsg = &client->message;
		if (!rmsg->overflowed && rmsg->cursize + (int)strlen (rcmd) + 2 <= rmsg->maxsize / 2)
		{
			MSG_WriteByte (rmsg, svc_stufftext);
			MSG_WriteString (rmsg, rcmd);
			if (!rmsg->overflowed)
				obj.sent[slot].rooms_seq = ms.rooms_seq;
		}
	}
	if (obj.sent[slot].seq == obj.cur.seq && realtime - obj.sent[slot].at < OBJ_HEARTBEAT)
		return;
	const obj_snapshot_t *o = &obj.cur;
	char				  command[512], action[OBJ_ACTION_SIZE];
	int					  len = q_snprintf (command, sizeof (command), "//mission_obj %d %d %d %d %d %d %d %d %d %d", OBJ_VERSION, o->generation, o->seq,
							o->kind, o->phase, o->count, o->total, o->timer, o->carrier, o->num_targets);
	for (int i = 0; i < o->num_targets && len < (int)sizeof (command); ++i)
		len += q_snprintf (command + len, sizeof (command) - len, " %d %d %.0f %.0f %.0f", o->targets[i].type, o->targets[i].id, o->targets[i].pos[0],
			o->targets[i].pos[1], o->targets[i].pos[2]);
	Obj_Clean (action, sizeof (action), o->action);
	if (len >= (int)sizeof (command) - (int)strlen (action) - 5)
		return;
	q_snprintf (command + len, sizeof (command) - len, " \"%s\"\n", action);
	sizebuf_t *msg = &client->message;
	const int  need = (int)strlen (command) + 2;
	if (msg->overflowed || msg->cursize + need > msg->maxsize / 2)
		return; // retried next frame
	MSG_WriteByte (msg, svc_stufftext);
	MSG_WriteString (msg, command);
	if (msg->overflowed)
		return;
	obj.sent[slot].seq = o->seq;
	obj.sent[slot].at = realtime;
}

/* ---------------------------------------------------------------------------------------------
 * Console commands (server; for tests and admins)
 * ------------------------------------------------------------------------------------------ */

static edict_t *M_FirstPlayer (int *slot)
{
	for (int i = 0; i < svs.maxclients; ++i)
		if (M_Player (i))
		{
			if (slot)
				*slot = i;
			return EDICT_NUM (i + 1);
		}
	return NULL;
}

// mission_status: the live variant and its state
static void Mission_Status_f (void)
{
	if (!sv.active)
		return;
	Con_Printf ("mission: %s", mission_names[ms.type]);
	if (ms.type == MISSION_VAULTS)
		Con_Printf (" key %s holder %d ward %s return %s", ms.key_used ? "used" : ms.key ? "on the ground" : ms.key_spawned ? "carried" : "not dropped", ms.holder,
			ms.ward_on ? "on" : "broken", ms.return_sent ? "sent" : ms.return_armed ? "armed" : "no");
	else if (ms.type == MISSION_HOLDOUT)
		Con_Printf (" drill %d hold %s left %.0f stage %d%s", ms.drill, ms.hold == 0 ? "waiting" : ms.hold == 1 ? "running" : "through", ms.hold_left, ms.stage,
			ms.stalled ? " stalled" : "");
	else if (ms.type == MISSION_WORM)
	{
		int bursts = 0, hunts = 0;
		const int alive = SV_Terrain_WormStatus (&bursts, &hunts);
		Con_Printf (" worm %s bursts %d hunts %d objective %s", alive ? "alive" : ms.worm_seen ? "dead" : "not seen", bursts, hunts, ms.worm_done ? "done" : "open");
	}
	else if (ms.type == MISSION_CLEAR)
		Con_Printf (" stage %d holds %d/%d cleared 0x%x hold_mask 0x%x active %d extract %d left %.0f", ms.clear_stage, ms.holds_done, ms.nholds,
			ms.cleared_mask, ms.hold_mask, ms.active_room, ms.extract_room, ms.hold_left);
	Con_Printf ("\n");
	Con_Printf ("objective: gen %d seq %d kind %d phase %d count %d/%d timer %d carrier %d targets %d \"%s\"\n", obj.cur.generation, obj.cur.seq, obj.cur.kind,
		obj.cur.phase, obj.cur.count, obj.cur.total, obj.cur.timer, obj.cur.carrier, obj.cur.num_targets, obj.cur.action);
}

// mission_key: the first living player takes the vault key wherever it is (dropped or not yet)
static void Mission_Key_f (void)
{
	if (!sv.active || ms.type != MISSION_VAULTS)
	{
		Con_Printf ("mission_key: no vault mission\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	int slot;
	if (ms.key_used)
		Con_Printf ("mission_key: the key was used on the ward\n");
	else if (ms.holder)
		Con_Printf ("mission_key: %s already has the key\n", svs.clients[ms.holder - 1].name);
	else if (M_FirstPlayer (&slot))
	{
		ms.key_spawned = true;
		Vaults_TakeKey (slot);
	}
	PR_SwitchQCVM (NULL);
}

// holdout_finish: the drill or active Deep Hold defense is through now
static void Holdout_Finish_f (void)
{
	if (!sv.active)
		return;
	if (ms.type == MISSION_CLEAR && ms.active_room >= 0)
	{
		PR_SwitchQCVM (&sv.qcvm);
		Clear_FinishActiveHold ("holdout_finish");
		PR_SwitchQCVM (NULL);
		return;
	}
	if (ms.type != MISSION_HOLDOUT || ms.hold == 2)
	{
		Con_Printf ("holdout_finish: no drill running\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	Holdout_Through ("holdout_finish");
	PR_SwitchQCVM (NULL);
}

// mission_button [idx]: hits a Deep Hold beacon button (default: nearest/next unheld, or final button)
static void Mission_Button_f (void)
{
	if (!sv.active || ms.type != MISSION_CLEAR)
	{
		Con_Printf ("mission_button: no Deep Hold mission\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	if (ms.clear_stage == 2)
		Clear_StartExtractHold ();
	else if (ms.clear_stage == 1)
		Clear_ButtonHit (0, NULL);
	else
	{
		int h = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : -1;
		if (h < 0 || h >= ms.nholds)
		{
			edict_t *pl = M_FirstPlayer (NULL);
			float	 best = 1e9f;
			for (int i = 0; i < ms.nholds; ++i)
			{
				if (ms.holds[i].state != 0 || ms.holds[i].ent <= 0)
					continue;
				const float d = pl ? M_Dist (pl->v.origin, EDICT_NUM (ms.holds[i].ent)->v.origin) : (float)i;
				if (d < best)
					best = d, h = i;
			}
		}
		if (h >= 0 && h < ms.nholds)
			Clear_ButtonHit (h, NULL);
	}
	PR_SwitchQCVM (NULL);
}

// mission_gather: teleports all living players beside the first living player (test helper)
static void Mission_Gather_f (void)
{
	if (!sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	int		 first = -1;
	edict_t *lead = M_FirstPlayer (&first);
	if (lead)
	{
		for (int i = 0; i < svs.maxclients; ++i)
		{
			if (i == first)
				continue;
			edict_t *pl = M_Player (i);
			if (!pl)
				continue;
			vec3_t p = {lead->v.origin[0] + 40.0f * (float)(i + 1), lead->v.origin[1], lead->v.origin[2] + 8.0f};
			trace_t tr = SV_Move (p, pl->v.mins, pl->v.maxs, p, MOVE_NOMONSTERS, pl);
			if (tr.startsolid || tr.allsolid)
				VectorCopy (lead->v.origin, p);
			VectorCopy (p, pl->v.origin);
			VectorCopy (vec3_origin, pl->v.velocity);
			SV_LinkEdict (pl, false);
		}
		Con_Printf ("mission_gather: gathered crew at %.0f %.0f %.0f\n", lead->v.origin[0], lead->v.origin[1], lead->v.origin[2]);
	}
	PR_SwitchQCVM (NULL);
}

// mission_clear_guards [room]: kills initial guards assigned to the active/nearest hold room (test helper)
static void Mission_ClearGuards_f (void)
{
	if (!sv.active || ms.type != MISSION_CLEAR)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	int r = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : -1;
	if (r < 0 && terrain_active && terrain_active->plan)
	{
		edict_t *pl = M_FirstPlayer (NULL);
		float	 best = 1e9f;
		for (int i = 0; i < terrain_active->plan->num_rooms; ++i)
			if (pl && M_Dist (pl->v.origin, terrain_active->plan->rooms[i].center) < best)
				best = M_Dist (pl->v.origin, terrain_active->plan->rooms[i].center), r = i;
	}
	int killed = 0;
	if (r >= 0 && r < TERRAIN_PLAN_ROOMS)
		for (int i = 0; i < ms.room_nguards[r]; ++i)
		{
			edict_t *ed = EDICT_NUM (ms.room_guards[r][i]);
			if (!ed->free && ed->v.health > 0)
			{
				ed->v.health = 0;
				ed->v.deadflag = DEAD_DEAD;
				ed->v.solid = SOLID_NOT;
				ed->v.takedamage = DAMAGE_NO;
				SV_LinkEdict (ed, false);
				++killed;
			}
		}
	Con_Printf ("mission_clear_guards: cleared %d guards in room %d\n", killed, r);
	PR_SwitchQCVM (NULL);
}

// mission_trap [n]: a shot at the middle of ice trap n (default the first still hanging)
static void Mission_Trap_f (void)
{
	if (!sv.active || ms.type != MISSION_HOLDOUT || !ms.ntraps)
	{
		Con_Printf ("mission_trap: no ice traps\n");
		return;
	}
	int i = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : 0;
	while (Cmd_Argc () <= 1 && i < ms.ntraps && ms.trap[i].dropped)
		++i;
	if (i < 0 || i >= ms.ntraps)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	vec3_t mid;
	VectorAdd (ms.trap[i].root, ms.trap[i].tip, mid);
	VectorScale (mid, 0.5f, mid);
	SV_Mission_Impact (mid);
	Con_Printf ("mission_trap: shot trap %d at %.0f %.0f %.0f\n", i, mid[0], mid[1], mid[2]);
	PR_SwitchQCVM (NULL);
}

// worm_kill: the worm's head loses all its health (the worm code then kills it as a weapon would)
static void Worm_Kill_f (void)
{
	if (!sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	Con_Printf ("worm_kill: %s\n", SV_Terrain_WormKillHead () ? "head at 0 health" : "no worm");
	PR_SwitchQCVM (NULL);
}

// mission_goto <key|ward|pump|cache|drill|beacon>: puts the first living player by the thing
static void Mission_Goto_f (void)
{
	if (!sv.active || Cmd_Argc () < 2)
	{
		Con_Printf ("mission_goto <key|ward|pump|cache|drill|beacon>\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	const char *what = Cmd_Argv (1);
	int			e = !strcmp (what, "key") ? ms.key : !strcmp (what, "ward") ? ms.warded : !strcmp (what, "drill") ? ms.drill : !strcmp (what, "beacon") ? ms.beacon : 0;
	if (!strcmp (what, "pump"))
		e = ms.pump;
	if (!strcmp (what, "cache"))
		e = ms.cache;
	if (!strncmp (what, "hold", 4) && what[4] >= '0' && what[4] <= '2')
	{
		const int idx = what[4] - '0';
		if (idx < ms.nholds)
			e = ms.holds[idx].ent;
	}
	if (!strcmp (what, "small") && terrain_active && terrain_active->plan)
	{
		edict_t *pl = M_FirstPlayer (NULL);
		for (int r = 0; r < terrain_active->plan->num_rooms && pl; ++r)
			if (terrain_active->plan->rooms[r].role == 2 && !((ms.hold_mask >> r) & 1u) && !((ms.cleared_mask >> r) & 1u))
			{
				vec3_t spot;
				if (SV_Terrain_FindFloorNear (terrain_active->plan->rooms[r].center, 200.0f, spot))
				{
					VectorCopy (spot, pl->v.origin);
					VectorCopy (vec3_origin, pl->v.velocity);
					SV_LinkEdict (pl, false);
					Con_Printf ("mission_goto: small room %d at %.0f %.0f %.0f\n", r, spot[0], spot[1], spot[2]);
				}
				PR_SwitchQCVM (NULL);
				return;
			}
	}
	if (!strcmp (what, "beacon") && !e)
		SV_Terrain_KarstState (NULL, NULL, &e);
	edict_t *pl = M_FirstPlayer (NULL);
	if (pl && e && !EDICT_NUM (e)->free)
	{
		edict_t *t = EDICT_NUM (e);
		qboolean ok = false;
		for (int k = 0; k < 72 && !ok; ++k)
		{
			const float a = (float)(k % 24) * (float)M_PI / 8.0f, r = (k % 24 < 8 ? 40.0f : 90.0f + 40.0f * (float)((k % 24) / 16));
			vec3_t		p = {t->v.origin[0] + cosf (a) * r, t->v.origin[1] + sinf (a) * r, t->v.origin[2] + 28.0f - 24.0f * (float)(k / 24)};
			trace_t		tr = SV_Move (p, pl->v.mins, pl->v.maxs, p, MOVE_NOMONSTERS, pl);
			if (!tr.startsolid && !tr.allsolid)
			{
				VectorCopy (p, pl->v.origin);
				VectorCopy (vec3_origin, pl->v.velocity);
				SV_LinkEdict (pl, false);
				Con_Printf ("mission_goto: %s at %.0f %.0f %.0f\n", what, p[0], p[1], p[2]);
				ok = true;
			}
		}
		if (!ok)
			Con_Printf ("mission_goto: no room by '%s'\n", what);
	}
	else
		Con_Printf ("mission_goto: no '%s' here\n", what);
	PR_SwitchQCVM (NULL);
}

// mission_next <survey|vaults|holdout|worm|none>: the next map loaded is that variant (as its hub portal would make
// it, without changing any cvar: set terrain_karst and load the shell map yourself; for tests)
static void Mission_Next_f (void)
{
	if (Cmd_Argc () < 2)
	{
		Con_Printf ("mission_next <survey|vaults|holdout|worm|none>\n");
		return;
	}
	for (int i = 0; i < MISSION_COUNT; ++i)
		if (!q_strcasecmp (Cmd_Argv (1), mission_names[i]))
		{
			SV_Mission_Prepare (i);
			Con_Printf ("mission_next: the next map is a %s mission\n", mission_names[i]);
			return;
		}
	Con_Printf ("mission_next: no variant '%s'\n", Cmd_Argv (1));
}

void SV_Mission_Init (void)
{
	Cmd_AddCommand ("mission_next", Mission_Next_f);
	Cvar_RegisterVariable (&mission_hold_time);
	Cvar_RegisterVariable (&mission_hold_stages);
	Cvar_RegisterVariable (&mission_hold_radius);
	Cvar_RegisterVariable (&mission_hold_waves);
	Cvar_RegisterVariable (&mission_hold_topup);
	Cvar_RegisterVariable (&mission_key_return);
	Cvar_RegisterVariable (&mission_key_wave);
	Cvar_RegisterVariable (&mission_ward_range);
	Cvar_RegisterVariable (&mission_worm_bursts);
	Cvar_RegisterVariable (&mission_ice_traps);
	Cvar_RegisterVariable (&mission_clear_hold_time);
	Cvar_RegisterVariable (&mission_extract_hold_time);
	Cvar_RegisterVariable (&mission_gather_radius);
	Cmd_AddCommand ("mission_status", Mission_Status_f);
	Cmd_AddCommand ("mission_key", Mission_Key_f);
	Cmd_AddCommand ("mission_goto", Mission_Goto_f);
	Cmd_AddCommand ("holdout_finish", Holdout_Finish_f);
	Cmd_AddCommand ("mission_button", Mission_Button_f);
	Cmd_AddCommand ("mission_gather", Mission_Gather_f);
	Cmd_AddCommand ("mission_clear_guards", Mission_ClearGuards_f);
	Cmd_AddCommand ("worm_kill", Worm_Kill_f);
	Cmd_AddCommand ("mission_trap", Mission_Trap_f);
}
