/*
 * The workshop's tools, server side: the platform gun, the festive grapple and flares thrown off a
 * VR wrist. Everything runs in the engine, so a stock progs.dat needs no changes: a tool takes the
 * weapon slot on screen while it is out (SV_Workshop_ViewModel), holds QuakeC's own weapon back by
 * keeping attack_finished ahead of time, and does its damage through the progs' own T_Damage.
 * GPL-2.0-or-later, as the rest of the engine.
 *
 * Platform gun, after the Engineer's in Deep Rock Galactic (numbers read from its weapon and
 * projectile assets, then scaled to Quake: 1 unit is about 3.2 cm):
 *   4 platforms a magazine, 16 carried, one shot a second, a 2 second automatic reload; the shot
 *   flies at 4000 cm/s under half gravity and a platform forms a quarter second after it lands.
 * Here the shot is a blob of gingerbread dough. On a wall, floor or ceiling it spreads into a flat
 * disk of gingerbread added to the cave (a terrain op, so it is networked and walkable like any
 * other ground); on a monster or player it shatters and hurts them.
 *
 * Lava sprayer ("molten candy"): a red-and-white striped hose gun with a glass tank of glowing lava.
 * Holding fire sprays the particle lava of sv_terrain_lava.c from the player's view (the weapon hand
 * in VR) through that file's emitter for the player, so it works for any client. The tank (shown
 * as the ammo count, in percent) drains while the nozzle is open, and refills slowly once it has
 * been shut a moment; once run dry it waits until the tank is partly full again.
 *
 * Grapple: a star-shaped hook on a string of Christmas lights. Hold fire to throw it; once it
 * bites into the cave or the map it pulls the player in, and letting go reels it back. A monster
 * it hits takes a little damage. Clients draw the light string from the thrower to the hook
 * (cl_workshop.c); the hook entity's skin carries the thrower's player number for that.
 */
#include "quakedef.h"
#include "terrain.h"

#define PLATGUN_VIEWMODEL "progs/workshop/v_platgun.mdl"
#define PLATGUN_BLOB	  "progs/workshop/gingerblob.mdl"
#define PLATGUN_SHARD	  "progs/workshop/gingershard.mdl"
#define GRAPPLE_VIEWMODEL "progs/workshop/v_grapple.mdl"
#define GRAPPLE_HOOK	  "progs/workshop/starhook.mdl"
#define GRAPPLE_BULB	  "progs/workshop/bulb.mdl"
#define WRISTBAND_MODEL	  "progs/workshop/wristband.mdl"
#define LAVAGUN_VIEWMODEL "progs/workshop/v_lavagun.mdl"

// QuakeC's sound channels and attenuation (defs.qc)
#define CHAN_AUTO	0
#define CHAN_WEAPON 1
#define CHAN_ITEM	3
#define ATTN_NORM	1

extern cvar_t sv_gravity;

enum
{
	TOOL_NONE,
	TOOL_PLATGUN,
	TOOL_GRAPPLE,
	TOOL_LAVAGUN
};

#define IMPULSE_PLATGUN 70
#define IMPULSE_GRAPPLE 71
#define IMPULSE_LAVAGUN 72
#define IMPULSE_NEXT	10 // Quake's next and previous weapon (the mouse wheel)
#define IMPULSE_PREV	12

/*
The tools in wheel order. Each has its own impulse (a key) that takes it out or puts it away. The
next-weapon impulse goes from Quake's last usable weapon to the first tool here, through the rest
in order, then back to Quake's first weapon; previous-weapon goes the other way. A new tool is one
more line here (plus its TOOL_ value, its fire code in SV_Workshop_PreThink and its view model);
its key bind is in cl_workshop.c.
*/
static const struct
{
	int			tool, impulse;
	const char *name;
} ws_tools[] = {
	{TOOL_GRAPPLE, IMPULSE_GRAPPLE, "grapple"},
	{TOOL_PLATGUN, IMPULSE_PLATGUN, "platgun"},
	{TOOL_LAVAGUN, IMPULSE_LAVAGUN, "lavagun"},
};
#define NUM_WS_TOOLS ((int)(sizeof (ws_tools) / sizeof (ws_tools[0])))

// Quake's own weapons in its cycle order (weapons.qc CycleWeaponCommand), with the impulse that selects each
static const struct
{
	int item, impulse;
} ws_stock[] = {
	{IT_AXE, 1},		   {IT_SHOTGUN, 2},			 {IT_SUPER_SHOTGUN, 3},	  {IT_NAILGUN, 4},
	{IT_SUPER_NAILGUN, 5}, {IT_GRENADE_LAUNCHER, 6}, {IT_ROCKET_LAUNCHER, 7}, {IT_LIGHTNING, 8},
};
#define NUM_WS_STOCK ((int)(sizeof (ws_stock) / sizeof (ws_stock[0])))
#define MAX_BLOBS		32
#define MAX_GROWS		32

static cvar_t workshop_tools = {"workshop_tools", "1", CVAR_NONE}; // the tools on drg* maps
static cvar_t workshop_platform_radius = {"workshop_platform_radius", "60", CVAR_NONE};
static cvar_t workshop_platform_thickness = {"workshop_platform_thickness", "20", CVAR_NONE};
static cvar_t workshop_platgun_speed = {"workshop_platgun_speed", "1250", CVAR_NONE};
static cvar_t workshop_platgun_damage = {"workshop_platgun_damage", "40", CVAR_NONE};
static cvar_t workshop_platgun_regen = {"workshop_platgun_regen", "10", CVAR_NONE}; // seconds per platform restored; 0 none
static cvar_t workshop_grapple_speed = {"workshop_grapple_speed", "1100", CVAR_NONE};
static cvar_t workshop_grapple_pull = {"workshop_grapple_pull", "620", CVAR_NONE};
static cvar_t workshop_grapple_range = {"workshop_grapple_range", "1600", CVAR_NONE};
static cvar_t workshop_lava = {"workshop_lava", "0", CVAR_NONE};			   // 1 offers the lava sprayer at all (off for the friends' missions)
static cvar_t workshop_grapple_damage = {"workshop_grapple_damage", "0", CVAR_NONE};   // damage when the hook hits a monster (0: the grapple is not a weapon)
static cvar_t workshop_grapple_rethrow = {"workshop_grapple_rethrow", "0.5", CVAR_NONE}; // seconds after a monster hit before fire throws the hook again
static cvar_t workshop_grapple_cooldown = {"workshop_grapple_cooldown", "3.5", CVAR_NONE}; // seconds after a cave grapple pull releases before it can fire again (0 off; boss duel stays unlimited)
static cvar_t workshop_grapple_mantle = {"workshop_grapple_mantle", "1", CVAR_NONE}; // climb over the lip the hook caught (the duel arena; caves keep the jump vault)
static cvar_t workshop_lava_coop = {"workshop_lava_coop", "0", CVAR_NONE};	   // 1 offers the lava sprayer on dedicated and multi-slot servers (remote clients cannot see its particles)
static cvar_t workshop_lava_drain = {"workshop_lava_drain", "12", CVAR_NONE};	   // tank percent used per second of spraying
static cvar_t workshop_lava_refill = {"workshop_lava_refill", "5", CVAR_NONE};	   // tank percent restored per second once the nozzle is shut; 0 never
static cvar_t workshop_lava_delay = {"workshop_lava_delay", "1.0", CVAR_NONE};	   // seconds the nozzle stays shut before the tank starts to refill
static cvar_t workshop_lava_restart = {"workshop_lava_restart", "20", CVAR_NONE};  // tank percent needed to spray again after running dry
static cvar_t workshop_flares = {"workshop_flares", "6", CVAR_NONE};			// flares a VR wrist carries
static cvar_t workshop_flare_regen = {"workshop_flare_regen", "10", CVAR_NONE}; // seconds per flare restored

#define PLATGUN_CLIP	  4
#define PLATGUN_MAX		  16
#define PLATGUN_RATE	  1.0
#define PLATGUN_RELOAD	  2.0
#define PLATFORM_DELAY	  0.25
#define PLATGUN_GRAVITY	  0.5f
#define PLATGUN_BLOB_LIFE 4.0

typedef struct
{
	int		 tool;
	int		 clip, reserve;
	double	 next_fire, reload_until, regen_at;
	double	 hook_rethrow_at; // no new throw before this time (after a monster hit or cave pull cooldown)
	qboolean hook_cd_armed;	  // play the ready click once hook_rethrow_at passes
	qboolean hook_cd_dry;	  // already clicked on this trigger pull while recharging
	double	 fire_frame_until;
	edict_t *hook;
	int		 hook_state; // 0 none, 1 flying, 2 holding
	qboolean escape_pulled; // terrain_escape: the first pull of this hook has been logged
	vec3_t	 anchor, anchor_normal;
	int		 mantle; // climbing a lip: 0 no, 1 beside the edge and up, 2 in over the top
	vec3_t	 mantle_up, mantle_in;
	double	 mantle_until;
	qboolean hook_spent; // the hook was used up by a climb: fire again to throw
	int		 on_giant; // the hook caught the giant (sv_giant.c) and rides giant_at
	giant_attach_t giant_at;
	vec3_t	 anchor_vel; // how fast a riding anchor moves, added to the pull
	int		 flares;
	double	 flare_regen_at;
	int		 flares_sent;
	qboolean holding;		 // attack_finished is being held ahead of time for a tool
	float	 progs_finished; // the progs' own attack_finished when the hold began
	float	 lava_tank;		 // lava sprayer tank, percent
	double	 lava_last;		 // when the tank was last drained
	double	 lava_until;	 // the nozzle counts as open until then (a command can lag a frame)
	qboolean lava_dry;		 // ran empty: no spray until the tank is back to workshop_lava_restart
	qboolean lava_snd;		 // the spray's sound is playing
} ws_player_t;

typedef struct
{
	edict_t *ent;
	int		 owner; // player number
	double	 born;
} ws_blob_t;

typedef struct
{
	vec3_t center, normal;
	double start;
	int	   stage;
} ws_grow_t;

static ws_player_t ws_players[MAX_SCOREBOARD + 1];
static ws_blob_t   ws_blobs[MAX_BLOBS];
static ws_grow_t   ws_grows[MAX_GROWS];
static int		   ws_num_blobs, ws_num_grows;
static qboolean	   ws_precached, ws_sweep;
static int		   ws_attack_finished = -1; // its offset in the running progs, looked up as a map loads

static void WS_ResetSlot (ws_player_t *p, qboolean release_hook);

static const char *WS_Model (const char *own, const char *fallback)
{
	return COM_FileExists (own, NULL) ? own : fallback;
}

static const char *WS_GrappleViewModel (void)
{
	return COM_FileExists (GRAPPLE_VIEWMODEL, NULL) ? GRAPPLE_VIEWMODEL
													: (COM_FileExists ("progs/v_grpple.mdl", NULL) ? "progs/v_grpple.mdl" : "progs/v_nail.mdl");
}

static const char *WS_HookModel (void)
{
	return COM_FileExists (GRAPPLE_HOOK, NULL) ? GRAPPLE_HOOK : (COM_FileExists ("progs/hook.mdl", NULL) ? "progs/hook.mdl" : "progs/spike.mdl");
}

void SV_Workshop_Clear (void)
{
	memset (ws_players, 0, sizeof (ws_players));
	ws_num_blobs = ws_num_grows = 0;
	ws_precached = false;
}

static qboolean WS_Active (void)
{
	return (terrain_active || SV_Giant_Active ()) && workshop_tools.value && ws_precached;
}

void SV_Workshop_LoadingSave (void)
{
	// the edicts about to be read replace everything held here (a fast load keeps the map, so the
	// pointers would otherwise go on pointing at whatever the save puts in those slots); hooks and
	// blobs the save brings back are swept once the game runs again
	for (int i = 1; i <= MAX_SCOREBOARD; ++i)
		WS_ResetSlot (&ws_players[i], false);
	ws_num_blobs = ws_num_grows = 0;
	ws_sweep = true;
}

void SV_Workshop_Precache (void)
{
	SV_Workshop_Clear ();
	ws_attack_finished = ED_FindFieldOffset ("attack_finished");
	if (!workshop_tools.value)
		return;
	SV_Precache_Model (WS_Model (PLATGUN_VIEWMODEL, "progs/v_rock.mdl"));
	SV_Precache_Model (WS_Model (PLATGUN_BLOB, "progs/grenade.mdl"));
	SV_Precache_Model (WS_Model (PLATGUN_SHARD, "progs/gib1.mdl"));
	SV_Precache_Model (WS_Model (LAVAGUN_VIEWMODEL, "progs/v_rock.mdl"));
	SV_Precache_Model (WS_GrappleViewModel ());
	SV_Precache_Model (WS_HookModel ());
	if (COM_FileExists (GRAPPLE_BULB, NULL))
		SV_Precache_Model (GRAPPLE_BULB);
	if (COM_FileExists (WRISTBAND_MODEL, NULL))
		SV_Precache_Model (WRISTBAND_MODEL);
	SV_Precache_Sound ("weapons/grenade.wav");
	SV_Precache_Sound ("zombie/z_hit.wav");
	SV_Precache_Sound ("zombie/z_gib.wav");
	SV_Precache_Sound ("weapons/tink1.wav");
	SV_Precache_Sound ("weapons/ax1.wav");
	SV_Precache_Sound ("weapons/lock4.wav");
	SV_Precache_Sound ("weapons/pkup.wav");
	SV_Precache_Sound ("ambience/fire1.wav");
	SV_Precache_Sound ("misc/null.wav");
	ws_precached = true;
	ws_sweep = true;
	for (int i = 1; i <= MAX_SCOREBOARD; ++i)
		WS_ResetSlot (&ws_players[i], false);
}

// T_Damage (targ, inflictor, attacker, damage) from the running progs.
void SV_Workshop_Damage (edict_t *targ, edict_t *inflictor, edict_t *attacker, float damage)
{
	dfunction_t *f = ED_FindFunction ("T_Damage");
	if (!f || !targ->v.takedamage)
		return;
	// the engine's own tools do not pass through the QuakeC callback shield (sv_phys.c)
	const int t = NUM_FOR_EDICT (targ), a = NUM_FOR_EDICT (attacker);
	if (sv_nofriendlyfire.value && coop.value && t != a && t >= 1 && t <= svs.maxclients && a >= 1 && a <= svs.maxclients)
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

// attack_finished is a QuakeC field (defs.qc), not one the engine knows by name
static eval_t *WS_AttackFinished (edict_t *ent)
{
	return ws_attack_finished >= 0 ? GetEdictFieldValue (ent, ws_attack_finished) : NULL;
}

static void WS_SetModel (edict_t *ent, const char *model)
{
	ent->v.model = PR_SetEngineString (model);
	ent->v.modelindex = SV_ModelIndex (model);
}

static void WS_Scale (edict_t *ent, float scale)
{
	eval_t *val = GetEdictFieldValue (ent, qcvm->extfields.scale);
	if (val)
		val->_float = scale;
}

// Throws a few gingerbread shards that the progs' SUB_Remove clears up.
static void WS_Shatter (const float origin[3], const float dir[3])
{
	dfunction_t *remove = ED_FindFunction ("SUB_Remove");
	const char	*model = WS_Model (PLATGUN_SHARD, "progs/gib1.mdl");
	for (int i = 0; i < 6; ++i)
	{
		edict_t *shard = ED_Alloc ();
		shard->v.classname = PR_SetEngineString ("workshop_shard");
		shard->v.movetype = MOVETYPE_BOUNCE;
		shard->v.solid = SOLID_NOT;
		WS_SetModel (shard, model);
		VectorCopy (origin, shard->v.origin);
		for (int a = 0; a < 3; ++a)
			shard->v.velocity[a] = -dir[a] * 120.0f + ((float)(COM_Rand () % 401) - 200.0f);
		shard->v.velocity[2] += 220.0f;
		shard->v.avelocity[0] = (float)(COM_Rand () % 600);
		shard->v.avelocity[1] = (float)(COM_Rand () % 600);
		if (remove)
		{
			shard->v.think = remove - qcvm->functions;
			shard->v.nextthink = qcvm->time + 1.5 + (COM_Rand () % 100) * 0.01;
		}
		SV_LinkEdict (shard, false);
	}
	SV_StartParticle ((float *)origin, vec3_origin, 0x60 + 4, 48); // a puff of crumbs (the palette's browns)
}

/*
Where a tool points from. In VR that is the weapon hand (the command carries its pose relative to the body;
v_angle is the head there), otherwise the eye and the view. Returns true for a hand.
*/
static qboolean WS_Aim (const edict_t *player, int num, vec3_t from, vec3_t forward, vec3_t right, vec3_t up)
{
	const usercmd_t *cmd = &svs.clients[num - 1].cmd;
	vec3_t			 angles;
	qboolean		 hand = cmd->vr_active && cmd->vr_handpos_relative && VectorLength (cmd->vr_handpos) <= 96.0f;
	for (int a = 0; a < 3; ++a)
		hand = hand && isfinite (cmd->vr_handpos[a]) && isfinite (cmd->vr_handrot[a]);
	VectorAdd (player->v.origin, hand ? cmd->vr_handpos : player->v.view_ofs, from);
	VectorCopy (hand ? cmd->vr_handrot : player->v.v_angle, angles);
	AngleVectors (angles, forward, right, up);
	return hand;
}

// The same for something launched: a hand poked through a wall launches from the eye instead.
static qboolean WS_LaunchAim (edict_t *player, int num, vec3_t from, vec3_t forward, vec3_t right, vec3_t up)
{
	if (!WS_Aim (player, num, from, forward, right, up))
		return false;
	vec3_t eye;
	VectorAdd (player->v.origin, player->v.view_ofs, eye);
	const trace_t tr = SV_Move (eye, vec3_origin, vec3_origin, from, MOVE_NOMONSTERS, player);
	if (tr.fraction == 1.0f && !tr.startsolid)
		return true;
	VectorCopy (eye, from);
	return false;
}

/*
==============================================================================

PLATFORM GUN

==============================================================================
*/

static void Platgun_Fire (edict_t *player, int num, ws_player_t *p)
{
	if (ws_num_blobs == MAX_BLOBS)
	{
		if (!ws_blobs[0].ent->free)
			ED_Free (ws_blobs[0].ent);
		memmove (ws_blobs, ws_blobs + 1, (MAX_BLOBS - 1) * sizeof (ws_blobs[0]));
		--ws_num_blobs;
	}
	vec3_t		   from, forward, right, up;
	const qboolean hand = WS_LaunchAim (player, num, from, forward, right, up);
	const float	   side = hand ? 0.0f : 4.0f; // the view model sits right of and below the eye; a hand is already there
	edict_t		  *blob = ED_Alloc ();
	blob->v.classname = PR_SetEngineString ("workshop_blob");
	blob->v.movetype = MOVETYPE_NONE; // moved in SV_Workshop_Frame, under half gravity
	blob->v.solid = SOLID_NOT;
	blob->v.owner = EDICT_TO_PROG (player);
	WS_SetModel (blob, WS_Model (PLATGUN_BLOB, "progs/grenade.mdl"));
	WS_Scale (blob, 0.6f);
	for (int a = 0; a < 3; ++a)
	{
		blob->v.origin[a] = from[a] + forward[a] * 14.0f + right[a] * side - up[a] * side;
		blob->v.velocity[a] = forward[a] * workshop_platgun_speed.value;
	}
	blob->v.avelocity[0] = 400.0f;
	blob->v.avelocity[2] = 250.0f;
	SV_LinkEdict (blob, false);
	ws_blobs[ws_num_blobs].ent = blob;
	ws_blobs[ws_num_blobs].owner = num;
	ws_blobs[ws_num_blobs].born = qcvm->time;
	++ws_num_blobs;
	SV_StartSound (player, NULL, CHAN_WEAPON, "weapons/grenade.wav", 255, ATTN_NORM);
	--p->clip;
	p->next_fire = qcvm->time + PLATGUN_RATE;
	p->fire_frame_until = qcvm->time + 0.3;
	if (!p->clip && p->reserve)
		p->reload_until = qcvm->time + PLATGUN_RELOAD; // automatic reload
}

// Where a disk goes for a blob that landed at pos on a surface facing normal: flat (walkable),
// half of it out of a wall as a ledge, on a floor lying on it, under a ceiling hanging from it.
static void Platform_Place (const float pos[3], const float normal[3], float center[3])
{
	const float radius = workshop_platform_radius.value, half = workshop_platform_thickness.value * 0.5f;
	const float flat = sqrtf (normal[0] * normal[0] + normal[1] * normal[1]);
	VectorCopy (pos, center);
	if (flat > 0.5f)
	{
		center[0] += normal[0] / flat * radius * 0.45f;
		center[1] += normal[1] / flat * radius * 0.45f;
	}
	if (normal[2] > 0.5f)
		center[2] += half * 0.3f;
	else if (normal[2] < -0.5f)
		center[2] -= half * 0.6f;
}

// A dough blob spreads over the platform delay in three steps, each a logged terrain op.
static void Platform_Grow (const float pos[3], const float normal[3])
{
	if (ws_num_grows == MAX_GROWS)
		return;
	ws_grow_t *g = &ws_grows[ws_num_grows++];
	Platform_Place (pos, normal, g->center);
	g->normal[0] = g->normal[1] = 0.0f;
	g->normal[2] = 1.0f;
	g->start = qcvm->time;
	g->stage = 0;
}

// Anyone the growing disk would bury is lifted onto its top, as a platform in Deep Rock does.
static void Platform_Lift (const float center[3], float radius, float half)
{
	for (int e = 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ent = EDICT_NUM (e);
		if (ent->free || ent->v.health <= 0 || !((int)ent->v.flags & (FL_CLIENT | FL_MONSTER)) ||
			!Terrain_BoxOverlaps (terrain_active, ent->v.origin, ent->v.mins, ent->v.maxs))
			continue;
		const float dx = ent->v.origin[0] - center[0], dy = ent->v.origin[1] - center[1];
		const float dz = ent->v.origin[2] + ent->v.mins[2] - center[2];
		if (dx * dx + dy * dy > (radius + 24.0f) * (radius + 24.0f) || dz < -half - 64.0f || dz > half + 8.0f)
			continue;
		vec3_t top = {ent->v.origin[0], ent->v.origin[1], center[2] + half - ent->v.mins[2] + 1.0f};
		if (SV_Terrain_BoxInBrushes (top, ent->v.mins, ent->v.maxs))
			continue; // no room on top: leave them where they are
		VectorCopy (top, ent->v.origin);
		SV_LinkEdict (ent, false);
	}
}

static void Platform_GrowFrame (void)
{
	static const float steps[3][2] = {{0.0f, 0.45f}, {PLATFORM_DELAY * 0.5f, 0.75f}, {PLATFORM_DELAY, 1.0f}}; // time, share of the radius
	for (int i = 0; i < ws_num_grows;)
	{
		ws_grow_t *g = &ws_grows[i];
		while (g->stage < 3 && qcvm->time >= g->start + steps[g->stage][0])
		{
			const float share = steps[g->stage][1];
			const float radius = workshop_platform_radius.value * share, half = workshop_platform_thickness.value * 0.5f * (0.6f + 0.4f * share);
			SV_Terrain_Disk (g->center, g->normal, radius, half);
			Platform_Lift (g->center, radius, half);
			++g->stage;
		}
		if (g->stage == 3)
			*g = ws_grows[--ws_num_grows];
		else
			++i;
	}
}

static void Blob_Frame (void)
{
	const float dt = (float)host_frametime;
	for (int i = 0; i < ws_num_blobs;)
	{
		ws_blob_t *b = &ws_blobs[i];
		edict_t	  *blob = b->ent;
		qboolean   done = blob->free || qcvm->time > b->born + PLATGUN_BLOB_LIFE;
		if (!done)
		{
			edict_t *owner = EDICT_NUM (b->owner);
			vec3_t	 end;
			blob->v.velocity[2] -= sv_gravity.value * PLATGUN_GRAVITY * dt;
			VectorMA (blob->v.origin, dt, blob->v.velocity, end);
			trace_t tr = SV_Move (blob->v.origin, vec3_origin, vec3_origin, end, MOVE_MISSILE, owner);
			// the dough swells in flight
			WS_Scale (blob, CLAMP (0.6f, 0.6f + (float)(qcvm->time - b->born) * 2.0f, 1.4f));
			if (tr.fraction < 1.0f || tr.startsolid)
			{
				vec3_t dir;
				VectorCopy (blob->v.velocity, dir);
				VectorNormalize (dir);
				if (tr.ent && tr.ent != qcvm->edicts && tr.ent->v.takedamage)
				{
					// a body: the dough shatters on it
					WS_Shatter (tr.endpos, dir);
					SV_StartSound (blob, NULL, CHAN_AUTO, "zombie/z_gib.wav", 255, ATTN_NORM);
					SV_Workshop_Damage (tr.ent, blob, owner, workshop_platgun_damage.value);
				}
				else if (!tr.startsolid)
				{
					// anything else: it sticks and spreads into a platform
					SV_StartSound (blob, NULL, CHAN_AUTO, "zombie/z_hit.wav", 255, ATTN_NORM);
					Platform_Grow (tr.endpos, tr.plane.normal);
				}
				done = true;
			}
			else
			{
				VectorCopy (end, blob->v.origin);
				for (int a = 0; a < 3; ++a)
					blob->v.angles[a] = anglemod (blob->v.angles[a] + blob->v.avelocity[a] * dt);
				SV_LinkEdict (blob, false);
			}
		}
		if (done)
		{
			if (!blob->free)
				ED_Free (blob);
			*b = ws_blobs[--ws_num_blobs];
		}
		else
			++i;
	}
}

/*
==============================================================================

GRAPPLE

==============================================================================
*/

static void Grapple_Release (ws_player_t *p)
{
	if (p->hook_state == 2 && terrain_active && !SV_Giant_Duel () && workshop_grapple_cooldown.value > 0.0f)
	{
		const double ready = qcvm->time + (double)workshop_grapple_cooldown.value;
		if (ready > p->hook_rethrow_at)
			p->hook_rethrow_at = ready;
		p->hook_cd_armed = true;
	}
	if (p->hook && !p->hook->free)
		ED_Free (p->hook);
	p->hook = NULL;
	p->hook_state = 0;
	p->on_giant = 0;
	VectorCopy (vec3_origin, p->anchor_vel);
}

enum
{
	ESC_FLYING,
	ESC_WORLD,
	ESC_GIANT,
	ESC_MONSTER,
	ESC_MISS
};
extern cvar_t terrain_escape; // sv_terrain.c: 1 = the escape tuning (instant hook, mantle, crowd lane)
static int Grapple_Sweep (edict_t *player, ws_player_t *p, edict_t *hook, vec3_t end);

static void Grapple_Throw (edict_t *player, int num, ws_player_t *p)
{
	vec3_t from, forward, right, up;
	WS_LaunchAim (player, num, from, forward, right, up);
	edict_t *hook = ED_Alloc ();
	hook->v.classname = PR_SetEngineString ("workshop_hook");
	hook->v.movetype = MOVETYPE_NONE; // moved in SV_Workshop_Frame
	hook->v.solid = SOLID_NOT;
	hook->v.owner = EDICT_TO_PROG (player);
	hook->v.skin = 0;
	hook->v.colormap = num; // which player's light string ends here; the client draws it
	WS_SetModel (hook, WS_HookModel ());
	for (int a = 0; a < 3; ++a)
	{
		hook->v.origin[a] = from[a] + forward[a] * 16.0f;
		hook->v.velocity[a] = forward[a] * workshop_grapple_speed.value;
	}
	VectorAngles (forward, NULL, hook->v.angles);
	SV_LinkEdict (hook, false);
	p->hook = hook;
	p->hook_state = 1;
	SV_StartSound (player, NULL, CHAN_WEAPON, "weapons/ax1.wav", 255, ATTN_NORM);
	p->escape_pulled = false;
	if (terrain_escape.value || SV_Giant_Duel ())
	{
		// Instant, authoritative: one full sweep from the eye or hand to the first contact inside the range, through the same
		// attach / monster / occlusion rules as the flying hook, so the pull starts this frame.
		vec3_t end;
		VectorCopy (from, hook->v.origin);
		VectorMA (from, workshop_grapple_range.value * SV_Giant_GrappleReach (), forward, end);
		Con_DPrintf ("escape: grapple fire at %.2f\n", qcvm->time);
		const int result = Grapple_Sweep (player, p, hook, end);
		static const char *names[] = {"miss", "hit world", "hit giant", "hit monster", "miss"};
		if (result == ESC_FLYING)
		{
			Grapple_Release (p); // nothing within range
			p->hook_rethrow_at = qcvm->time + 0.2; // a held button does not throw every frame
		}
		else if (result == ESC_MISS)
			p->hook_rethrow_at = qcvm->time + 0.2;
		Con_DPrintf ("escape: grapple %s\n", names[result == ESC_FLYING ? ESC_MISS : result]);
	}
}

static void Grapple_HookFrame (int num, ws_player_t *p)
{
	edict_t *player = EDICT_NUM (num), *hook = p->hook;
	if (hook && !hook->free && (player->free || player->v.health <= 0))
		Grapple_Release (p); // its thrower died: the hook goes with them
	hook = p->hook;
	if (!hook || hook->free)
	{
		p->hook = NULL;
		p->hook_state = 0;
		return;
	}
	const float dt = (float)host_frametime;
	if (p->hook_state == 2 && p->on_giant)
	{
		// riding the giant: the anchor follows its triangle as the body moves
		vec3_t now;
		if (!SV_Giant_AttachPoint (&p->giant_at, now))
		{
			Grapple_Release (p);
			return;
		}
		for (int a = 0; a < 3; ++a)
			p->anchor_vel[a] = dt > 0 ? (now[a] - p->anchor[a]) / dt : 0;
		VectorCopy (now, p->anchor);
		SV_Giant_RigHook (player, now, true);
		VectorCopy (now, hook->v.origin);
		SV_LinkEdict (hook, false);
		return;
	}
	if (p->hook_state != 1)
		return;
	vec3_t end;
	VectorMA (hook->v.origin, dt, hook->v.velocity, end);
	Grapple_Sweep (player, p, hook, end);
}

// One sweep of the hook from its origin to end: bites the giant, a monster (released) or the world (held), or
// moves the hook on. Returns what happened (ESC_*), used by the instant throw and its probes.
static int Grapple_Sweep (edict_t *player, ws_player_t *p, edict_t *hook, vec3_t end)
{
	vec3_t	from_player;
	trace_t tr = SV_Move (hook->v.origin, vec3_origin, vec3_origin, end, MOVE_MISSILE, player);
	float	giant_frac;
	if (SV_Giant_TraceRay (hook->v.origin, end, tr.startsolid ? 0.0f : tr.fraction, &giant_frac, &p->giant_at))
	{
		// the giant's body is nearer than anything else: the hook bites and rides it
		p->on_giant = 1;
		p->hook_state = 2;
		VectorCopy (vec3_origin, p->anchor_vel);
		SV_Giant_AttachPoint (&p->giant_at, p->anchor);
		VectorCopy (p->anchor, hook->v.origin);
		SV_LinkEdict (hook, false);
		SV_StartSound (hook, NULL, CHAN_AUTO, "weapons/tink1.wav", 255, ATTN_NORM);
		return ESC_GIANT;
	}
	VectorSubtract (tr.endpos, player->v.origin, from_player);
	if (tr.fraction < 1.0f || tr.startsolid)
	{
		if (tr.ent && tr.ent != qcvm->edicts && tr.ent->v.takedamage)
		{
			if (workshop_grapple_damage.value > 0.0f)
				SV_Workshop_Damage (tr.ent, hook, player, workshop_grapple_damage.value);
			p->hook_rethrow_at = qcvm->time + workshop_grapple_rethrow.value;
			SV_StartSound (hook, NULL, CHAN_AUTO, "weapons/tink1.wav", 255, ATTN_NORM);
			Grapple_Release (p);
			return ESC_MONSTER;
		}
		VectorCopy (tr.endpos, hook->v.origin);
		VectorCopy (tr.endpos, p->anchor);
		VectorCopy (tr.plane.normal, p->anchor_normal);
		if (tr.ent == qcvm->edicts)
			SV_Giant_RigHook (player, tr.endpos, false);
		p->hook_state = 2;
		SV_LinkEdict (hook, false);
		SV_StartSound (hook, NULL, CHAN_AUTO, "weapons/tink1.wav", 255, ATTN_NORM);
		return ESC_WORLD;
	}
	const float range = workshop_grapple_range.value * SV_Giant_GrappleReach ();
	if (DotProduct (from_player, from_player) > range * range)
	{
		Grapple_Release (p);
		return ESC_MISS;
	}
	VectorCopy (end, hook->v.origin);
	SV_LinkEdict (hook, false);
	return ESC_FLYING;
}

/*
The hook caught the side, the top or the underside of a ledge: finds the way over its lip. The body must
fit beside the edge all the way up, then in over a walkable top. Fills in the two points to fly through.
*/
static qboolean Grapple_FindLip (edict_t *player, ws_player_t *p)
{
	vec3_t out = {p->anchor_normal[0], p->anchor_normal[1], 0};
	if (VectorNormalize (out) <= 0.5f)
	{
		VectorSubtract (player->v.origin, p->anchor, out);
		out[2] = 0;
		if (VectorNormalize (out) < 1)
			return false;
	}
	// A mech is rounder and deeper than a slab: look higher, and further in.
	const float highest = p->on_giant ? 456 : 200, deepest = p->on_giant ? 220 : 60;
	for (float in_by = 60; in_by <= deepest; in_by += 80)
	for (float reach = 20; reach <= 236.0f; reach += 24) // the lip may overhang the face that was hit
	{
		vec3_t column, over, floor;
		VectorMA (p->anchor, reach, out, column);
		VectorMA (p->anchor, reach - in_by, out, over);
		for (float lift = 72; lift <= highest; lift += 64)
		{
			over[2] = p->anchor[2] + lift;
			VectorCopy (over, floor);
			floor[2] = p->anchor[2] - 16;
			trace_t top = SV_Move (over, player->v.mins, player->v.maxs, floor, MOVE_NOMONSTERS, player);
			if (top.startsolid || top.allsolid || top.fraction == 1.0f || top.plane.normal[2] < 0.7f)
				continue;
			column[2] = top.endpos[2] + 4;
			vec3_t below = {column[0], column[1], q_min (player->v.origin[2], column[2])};
			trace_t rise = SV_Move (below, player->v.mins, player->v.maxs, column, MOVE_NOMONSTERS, player);
			if (rise.startsolid || rise.fraction < 1.0f)
				continue;
			vec3_t in = {top.endpos[0], top.endpos[1], column[2]};
			trace_t across = SV_Move (column, player->v.mins, player->v.maxs, in, MOVE_NOMONSTERS, player);
			if (across.startsolid || across.fraction < 1.0f)
				continue;
			if (p->on_giant && (SV_Giant_Overlaps (below, player->v.mins, player->v.maxs) || SV_Giant_Overlaps (in, player->v.mins, player->v.maxs)))
				continue;
			VectorCopy (column, p->mantle_up);
			VectorCopy (in, p->mantle_in);
			return true;
		}
	}
	return false;
}

static void Grapple_Mantle (edict_t *player, ws_player_t *p)
{
	vec3_t to;
	if (qcvm->time >= p->mantle_until || player->v.movetype != MOVETYPE_WALK)
	{
		p->mantle = 0;
		return;
	}
	player->v.flags = (int)player->v.flags & ~FL_ONGROUND;
	if (p->mantle == 1)
	{
		VectorSubtract (p->mantle_up, player->v.origin, to);
		if (to[2] <= 1)
			p->mantle = 2;
		else
		{
			// Out from under the slab first, then up beside it.
			const float off = sqrtf (to[0] * to[0] + to[1] * to[1]);
			const float speed = off > 0 ? q_min (560.0f, off * 14) / off : 0;
			player->v.velocity[0] = to[0] * speed;
			player->v.velocity[1] = to[1] * speed;
			player->v.velocity[2] = off < 20 ? CLAMP (120.0f, to[2] * 14, 620.0f) : 0;
		}
	}
	if (p->mantle == 2)
	{
		VectorSubtract (p->mantle_in, player->v.origin, to);
		to[2] = 0;
		const float left = VectorNormalize (to);
		VectorScale (to, left > 10 ? 380 : 220, player->v.velocity);
		if (left <= 10)
		{
			p->mantle = 0;
			Con_DPrintf ("grapple: over the lip\n");
			return;
		}
	}
	player->v.velocity[2] += sv_gravity.value * (float)host_frametime;
}

// Letting go beside a mech: over the edge if there is one to climb, else a hop clear with some speed left to
// steer or throw again with.
static void Grapple_LetGo (edict_t *player, ws_player_t *p)
{
	vec3_t to, forward, right, up;
	VectorSubtract (p->anchor, player->v.origin, to);
	if (!SV_Giant_Duel () || !p->on_giant || p->hook_state != 2 || VectorLength (to) > 200 || player->v.movetype != MOVETYPE_WALK)
	{
		Grapple_Release (p);
		return;
	}
	VectorSubtract (player->v.origin, p->anchor, p->anchor_normal);
	VectorNormalize (p->anchor_normal);
	const qboolean lip = workshop_grapple_mantle.value && Grapple_FindLip (player, p);
	AngleVectors (player->v.v_angle, forward, right, up);
	VectorCopy (p->anchor_vel, to);
	Grapple_Release (p);
	if (lip)
	{
		p->mantle = 1;
		p->mantle_until = qcvm->time + 1.6;
		Con_DPrintf ("grapple: climbing the mech\n");
		Grapple_Mantle (player, p);
		return;
	}
	player->v.velocity[0] = CLAMP (-300.0f, to[0], 300.0f) + forward[0] * 260;
	player->v.velocity[1] = CLAMP (-300.0f, to[1], 300.0f) + forward[1] * 260;
	player->v.velocity[2] = CLAMP (0.0f, to[2], 300.0f) + 330;
	player->v.flags = (int)player->v.flags & ~FL_ONGROUND;
}

// While the hook holds, the line pulls the player toward it; near it, the player hangs there.
static void Grapple_Pull (edict_t *player, ws_player_t *p)
{
	vec3_t eye, to;
	VectorAdd (player->v.origin, player->v.view_ofs, eye);
	VectorSubtract (p->anchor, eye, to);
	// Leave room for the rider to look back under the curled fingers.
	// The cable still ends on the actual animated surface.
	if (p->on_giant && !strcmp (sv.name, "giant_rig"))
	{
		const vec3_t offset = RIG_RIDER_OFFSET;
		VectorAdd (to, offset, to);
	}
	const float dist = VectorNormalize (to);
	if (workshop_grapple_mantle.value && SV_Giant_Duel () && !p->on_giant && dist < 170 && player->v.movetype == MOVETYPE_WALK && Grapple_FindLip (player, p))
	{
		Grapple_Release (p);
		p->hook_spent = true;
		p->mantle = 1;
		p->mantle_until = qcvm->time + 1.3;
		Grapple_Mantle (player, p);
		return;
	}
	player->v.flags = (int)player->v.flags & ~FL_ONGROUND;
	if (dist > 48.0f)
		VectorScale (to, workshop_grapple_pull.value * SV_Giant_GrapplePull (), player->v.velocity);
	else
		VectorScale (to, dist * 4.0f, player->v.velocity); // hang at the hook
	VectorAdd (player->v.velocity, p->anchor_vel, player->v.velocity); // carried along by a moving anchor (the giant)
	// the server's own player move cancels gravity for this frame against the pull
	player->v.velocity[2] += sv_gravity.value * (float)host_frametime;
}

/*
==============================================================================

PER PLAYER

==============================================================================
*/

// The sprayer's particles are drawn from server memory, so a remote client cannot see them. Off on a dedicated
// or multi-slot server unless workshop_lava_coop is set; solo and a one-slot listen server are unchanged.
qboolean SV_Workshop_LavaAllowed (void)
{
	if (!workshop_lava.value)
		return false;
	return workshop_lava_coop.value || !(isDedicated || svs.maxclients > 1);
}

static qboolean WS_ToolOffered (int i)
{
	return ws_tools[i].tool != TOOL_LAVAGUN || SV_Workshop_LavaAllowed ();
}

static void WS_SetTool (edict_t *player, ws_player_t *p, int tool)
{
	if (p->tool == tool)
		return;
	if (tool == TOOL_LAVAGUN && !SV_Workshop_LavaAllowed ())
	{
		if (host_client && host_client->edict == player)
			SV_ClientPrintf ("lava sprayer is off\n");
		return;
	}
	if (!terrain_active && tool != TOOL_NONE && tool != TOOL_GRAPPLE)
		return; // the platform gun and lava sprayer work on cave terrain only (a giant map has none)
	if (p->tool == TOOL_GRAPPLE)
		Grapple_Release (p);
	if (p->tool == TOOL_LAVAGUN)
		p->lava_until = 0.0; // the nozzle shuts; its emitter lapses by itself
	p->tool = tool;
	// putting a tool away gives the progs back their own cooldown, so a weapon impulse in the same
	// command (a key, or the wheel going past the last tool) is not dropped by W_WeaponFrame
	if (tool == TOOL_NONE && p->holding)
	{
		eval_t *finished = player->free ? NULL : WS_AttackFinished (player);
		if (finished)
			finished->_float = p->progs_finished;
		p->holding = false;
	}
	if (tool != TOOL_NONE)
		SV_StartSound (player, NULL, CHAN_ITEM, "weapons/lock4.wav", 160, ATTN_NORM);
}

// Once a server frame per player, before its commands run: things that follow the clock.
void SV_Workshop_PlayerFrame (edict_t *ent, int num)
{
	if (num < 1 || num > MAX_SCOREBOARD)
		return;
	ws_player_t *p = &ws_players[num];
	client_t	*client = &svs.clients[num - 1];

	// The count also tells the client that the tools work here, which its VR holster and weapon wheel wait for.
	// A giant's arena has the grapple but nowhere to use a flare: 0. No number: the tools are gone.
	const int count = !WS_Active () ? -1 : terrain_active ? p->flares : 0;
	if (count != p->flares_sent && client->spawned && client->protocol_qsvr == QSVR_PROTOCOL_PINNED && !client->message.overflowed &&
		client->message.cursize + 64 < client->message.maxsize)
	{
		MSG_WriteByte (&client->message, svc_stufftext);
		MSG_WriteString (&client->message, count < 0 ? "//workshop_flarecount\n" : va ("//workshop_flarecount %d\n", count));
		p->flares_sent = count;
	}
	if (!WS_Active ())
		return;

	// flares on the wrist come back over time
	if (p->flares < (int)workshop_flares.value && workshop_flare_regen.value > 0)
	{
		if (!p->flare_regen_at)
			p->flare_regen_at = qcvm->time + workshop_flare_regen.value;
		else if (qcvm->time >= p->flare_regen_at)
		{
			++p->flares;
			p->flare_regen_at = 0;
		}
	}

	// platform reserve comes back slowly, the way resupply would
	if (p->clip + p->reserve < PLATGUN_MAX && workshop_platgun_regen.value > 0)
	{
		if (!p->regen_at)
			p->regen_at = qcvm->time + workshop_platgun_regen.value;
		else if (qcvm->time >= p->regen_at)
		{
			++p->reserve;
			p->regen_at = 0;
		}
	}
	if (p->reload_until && qcvm->time >= p->reload_until)
	{
		const int take = q_min (PLATGUN_CLIP - p->clip, p->reserve);
		p->clip += take;
		p->reserve -= take;
		p->reload_until = 0;
	}
	else if (!p->reload_until && !p->clip && p->reserve)
		p->reload_until = qcvm->time + PLATGUN_RELOAD;

	// lava tank: refills once the nozzle has been shut a moment, and the spray's sound stops with it
	const qboolean spraying = qcvm->time < p->lava_until;
	if (!spraying && p->lava_snd && !ent->free)
	{
		SV_StartSound (ent, NULL, CHAN_WEAPON, "misc/null.wav", 255, ATTN_NORM);
		p->lava_snd = false;
	}
	if (!spraying && p->lava_tank < 100.0f && workshop_lava_refill.value > 0 && qcvm->time >= p->lava_until + workshop_lava_delay.value)
	{
		p->lava_tank = q_min (100.0f, p->lava_tank + workshop_lava_refill.value * (float)host_frametime);
		if (p->lava_dry && p->lava_tank >= workshop_lava_restart.value)
			p->lava_dry = false;
	}

	if (p->hook_cd_armed && qcvm->time >= p->hook_rethrow_at)
	{
		p->hook_cd_armed = false;
		if (!ent->free && ent->v.health > 0 && p->tool == TOOL_GRAPPLE)
			SV_StartSound (ent, NULL, CHAN_ITEM, "weapons/lock4.wav", 95, ATTN_NORM);
	}

	if (ent->free || ent->v.health <= 0)
		WS_SetTool (ent, p, TOOL_NONE);
	else if (p->hook_state == 2)
		Grapple_Pull (ent, p);
}

static void WS_Wheel (edict_t *ent, ws_player_t *p, int dir);

/*
==============================================================================

LAVA SPRAYER

==============================================================================
*/

// Holding fire: one call per command. In VR the nozzle follows the weapon hand (the command carries
// its pose relative to the body); otherwise it comes from the view.
static void Lavagun_Spray (edict_t *player, int num, ws_player_t *p)
{
	if (p->lava_dry || p->lava_tank <= 0.0f)
	{
		if (!p->lava_dry)
		{
			p->lava_dry = true;
			SV_ClientPrintf ("Lava tank empty\n");
		}
		return;
	}
	vec3_t forward, right, up, eye;
	WS_Aim (player, num, eye, forward, right, up);
	if (!SV_Terrain_LavaSpray (num, eye, forward, up, player->v.velocity))
		return; // nozzle against rock: nothing comes out, and nothing is used
	const double dt = (qcvm->time - p->lava_last) < 0.1 ? qcvm->time - p->lava_last : 0.0;
	p->lava_last = qcvm->time;
	p->lava_until = qcvm->time + 0.15;
	p->lava_tank -= workshop_lava_drain.value * (float)dt;
	if (p->lava_tank <= 0.0f)
	{
		p->lava_tank = 0.0f;
		p->lava_dry = true;
		SV_ClientPrintf ("Lava tank empty\n");
	}
	if (!p->lava_snd)
	{
		SV_StartSound (player, NULL, CHAN_WEAPON, "ambience/fire1.wav", 200, ATTN_NORM);
		p->lava_snd = true;
	}
}

/*
Right before PlayerPreThink, for each command the player sends: the command's impulse and buttons
are on the edict here. A tool takes its impulse before the progs see it, and while a tool is out
the progs' own weapon is held back (attack_finished stays ahead of time).
*/
void SV_Workshop_PreThink (edict_t *ent)
{
	SV_Flight_PreThink (ent); // a flight's vote keys, before anything reads the impulse
	const int num = NUM_FOR_EDICT (ent);
	if (!WS_Active () || num < 1 || num > MAX_SCOREBOARD || ent->free || ent->v.health <= 0)
		return;
	ws_player_t *p = &ws_players[num];

	if (p->mantle)
		Grapple_Mantle (ent, p);
	if (!ent->v.button0)
		p->hook_spent = false;

	// tool selection: impulses the progs do not use, and any ordinary weapon impulse puts it away
	const int impulse = (int)ent->v.impulse;
	int		  key = -1;
	for (int i = 0; i < NUM_WS_TOOLS; ++i)
		if (impulse == ws_tools[i].impulse)
			key = i;
	if (key >= 0)
	{
		WS_SetTool (ent, p, p->tool == ws_tools[key].tool ? TOOL_NONE : ws_tools[key].tool);
		ent->v.impulse = 0;
	}
	else if (impulse == IMPULSE_NEXT || impulse == IMPULSE_PREV)
		WS_Wheel (ent, p, impulse == IMPULSE_NEXT ? 1 : -1);
	else if (impulse && p->tool)
		WS_SetTool (ent, p, TOOL_NONE); // any of the progs' own impulses: they act on it themselves
	if (p->tool == TOOL_NONE)
		return;

	eval_t *finished = WS_AttackFinished (ent);
	if (finished && !p->holding)
	{
		p->progs_finished = finished->_float;
		p->holding = true;
	}
	if (finished && finished->_float < qcvm->time + 0.1)
		finished->_float = qcvm->time + 0.1;
	const qboolean attack = ent->v.button0 != 0;
	if (p->tool == TOOL_PLATGUN)
	{
		if (attack && p->clip > 0 && !p->reload_until && qcvm->time >= p->next_fire)
			Platgun_Fire (ent, num, p);
	}
	else if (p->tool == TOOL_LAVAGUN)
	{
		if (attack)
			Lavagun_Spray (ent, num, p);
	}
	else if (p->tool == TOOL_GRAPPLE)
	{
		if (!attack)
			p->hook_cd_dry = false;
		if (attack && !p->hook_spent && !p->mantle && !p->hook_state && qcvm->time >= p->hook_rethrow_at)
			Grapple_Throw (ent, num, p);
		else if (attack && !p->hook_spent && !p->mantle && !p->hook_state && p->hook_cd_armed && !p->hook_cd_dry && qcvm->time < p->hook_rethrow_at)
		{
			p->hook_cd_dry = true;
			SV_StartSound (ent, NULL, CHAN_WEAPON, "weapons/tink1.wav", 90, ATTN_NORM);
		}
		else if (!attack && p->hook_state)
			Grapple_LetGo (ent, p);
		if (p->hook_state == 2)
		{
			if ((terrain_escape.value || SV_Giant_Duel ()) && !p->escape_pulled)
			{
				p->escape_pulled = true;
				Con_DPrintf ("escape: grapple first pull at %.2f\n", qcvm->time);
			}
			Grapple_Pull (ent, p);
		}
	}
}

// The tool's place in ws_tools, or -1 (no tool out)
static int WS_ToolSlot (int tool)
{
	for (int i = 0; i < NUM_WS_TOOLS; ++i)
		if (ws_tools[i].tool == tool)
			return i;
	return -1;
}

// Whether the progs' cycle would stop on this weapon: held, with the ammo the cycle asks for
static qboolean WS_StockUsable (const edict_t *ent, int i)
{
	if (!((int)ent->v.items & ws_stock[i].item))
		return false;
	switch (ws_stock[i].item)
	{
	case IT_SHOTGUN:
		return ent->v.ammo_shells >= 1;
	case IT_SUPER_SHOTGUN:
		return ent->v.ammo_shells >= 2;
	case IT_NAILGUN:
		return ent->v.ammo_nails >= 1;
	case IT_SUPER_NAILGUN:
		return ent->v.ammo_nails >= 2;
	case IT_GRENADE_LAUNCHER:
	case IT_ROCKET_LAUNCHER:
		return ent->v.ammo_rockets >= 1;
	case IT_LIGHTNING:
		return ent->v.ammo_cells >= 1;
	default:
		return true;
	}
}

// The impulse for Quake's first (dir 1) or last (dir -1) usable weapon, 0 when there is none
static int WS_StockEnd (const edict_t *ent, int dir)
{
	for (int k = 0; k < NUM_WS_STOCK; ++k)
	{
		const int i = dir > 0 ? k : NUM_WS_STOCK - 1 - k;
		if (WS_StockUsable (ent, i))
			return ws_stock[i].impulse;
	}
	return 0;
}

// Whether the progs' cycle from the current weapon would wrap round its end (dir 1: past the last weapon)
static qboolean WS_StockWraps (const edict_t *ent, int dir)
{
	int at = -1;
	for (int i = 0; i < NUM_WS_STOCK; ++i)
		if ((int)ent->v.weapon == ws_stock[i].item)
			at = i;
	if (at < 0)
		return false; // a weapon this table does not know: leave it to the progs
	for (int i = at + dir; i >= 0 && i < NUM_WS_STOCK; i += dir)
		if (WS_StockUsable (ent, i))
			return false;
	return true;
}

// Next or previous weapon with the tools on the wheel after Quake's own weapons
static void WS_Wheel (edict_t *ent, ws_player_t *p, int dir)
{
	const int at = WS_ToolSlot (p->tool);
	if (at >= 0)
	{
		int next = at + dir;
		while (next >= 0 && next < NUM_WS_TOOLS && !WS_ToolOffered (next))
			next += dir;
		if (next >= 0 && next < NUM_WS_TOOLS)
		{
			WS_SetTool (ent, p, ws_tools[next].tool);
			ent->v.impulse = 0;
		}
		else
		{
			// off the end of the tools: the progs select Quake's first or last weapon themselves
			WS_SetTool (ent, p, TOOL_NONE);
			ent->v.impulse = WS_StockEnd (ent, dir);
		}
		return;
	}
	if (WS_StockWraps (ent, dir))
	{
		int first = dir > 0 ? 0 : NUM_WS_TOOLS - 1;
		while (first >= 0 && first < NUM_WS_TOOLS && !WS_ToolOffered (first))
			first += dir > 0 ? 1 : -1;
		if (first < 0 || first >= NUM_WS_TOOLS)
			return;
		WS_SetTool (ent, p, ws_tools[first].tool);
		ent->v.impulse = 0;
	}
}

// release_hook: the slot's hook is still this map's edict (not on a map change, where it may be reused)
static void WS_ResetSlot (ws_player_t *p, qboolean release_hook)
{
	if (release_hook)
		Grapple_Release (p);
	memset (p, 0, sizeof (*p));
	p->clip = PLATGUN_CLIP;
	p->reserve = PLATGUN_MAX - PLATGUN_CLIP;
	p->lava_tank = 100.0f;
	p->flares = (int)workshop_flares.value;
	p->flares_sent = -1;
}

void SV_Workshop_Frame (void)
{
	if (!WS_Active ())
		return;
	if (ws_sweep)
	{
		// a saved game brings back hooks and blobs nothing here holds any more
		ws_sweep = false;
		for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
		{
			edict_t *ent = EDICT_NUM (e);
			if (!ent->free && (!strcmp (PR_GetString (ent->v.classname), "workshop_hook") || !strcmp (PR_GetString (ent->v.classname), "workshop_blob")))
				ED_Free (ent);
		}
	}
	// a slot whose player left starts fresh for the next one (and its hook goes)
	for (int num = 1; num <= svs.maxclients && num <= MAX_SCOREBOARD; ++num)
	{
		const client_t *client = &svs.clients[num - 1];
		ws_player_t	   *p = &ws_players[num];
		if ((!client->active || !client->spawned) && (p->tool || p->hook || p->flares_sent != -1))
			WS_ResetSlot (p, true);
	}
	Blob_Frame ();
	Platform_GrowFrame ();
	for (int num = 1; num <= svs.maxclients && num <= MAX_SCOREBOARD; ++num)
		if (ws_players[num].hook_state)
			Grapple_HookFrame (num, &ws_players[num]);
}

int SV_Workshop_ViewModel (client_t *client, int *modelindex, float *frame, float *ammo)
{
	const int num = (int)(client - svs.clients) + 1;
	if (!WS_Active () || num < 1 || num > MAX_SCOREBOARD)
		return 0;
	const ws_player_t *p = &ws_players[num];
	if (p->tool == TOOL_PLATGUN)
	{
		*modelindex = SV_ModelIndex (WS_Model (PLATGUN_VIEWMODEL, "progs/v_rock.mdl"));
		*frame = qcvm->time < p->fire_frame_until ? (qcvm->time < p->fire_frame_until - 0.2 ? 1.0f : 2.0f) : 0.0f;
		*ammo = (float)(p->clip + p->reserve);
		return 1;
	}
	if (p->tool == TOOL_LAVAGUN)
	{
		*modelindex = SV_ModelIndex (WS_Model (LAVAGUN_VIEWMODEL, "progs/v_rock.mdl"));
		*frame = qcvm->time < p->lava_until ? (((int)(qcvm->time * 24.0)) & 1 ? 1.0f : 2.0f) : 0.0f; // the gun shudders while it sprays
		*ammo = ceilf (p->lava_tank);
		return 1;
	}
	if (p->tool == TOOL_GRAPPLE)
	{
		*modelindex = SV_ModelIndex (WS_GrappleViewModel ());
		*frame = p->hook_state ? 1.0f : 0.0f;
		*ammo = 0.0f;
		return 1;
	}
	return 0;
}

/*
workshop_tool <platgun|grapple|lavagun|off>  (any name in ws_tools)
Takes a tool out or puts it away; a VR hand reaching for its holster sends this.
*/
static void SV_Workshop_Tool_f (void)
{
	if (cmd_source == src_command)
	{
		Cmd_ForwardToServer ();
		return;
	}
	if (!WS_Active () || !host_client || !host_client->edict)
		return;
	const int	num = NUM_FOR_EDICT (host_client->edict);
	const char *which = Cmd_Argv (1);
	if (num < 1 || num > MAX_SCOREBOARD)
		return;
	int			tool = TOOL_NONE;
	for (int i = 0; i < NUM_WS_TOOLS; ++i)
		if (!strcmp (which, ws_tools[i].name))
			tool = ws_tools[i].tool;
	WS_SetTool (host_client->edict, &ws_players[num], tool);
}

/*
workshop_info
Per player on this server: the tool out (or "none"), the progs' current weapon, the platform gun's
clip and reserve, and the wrist's flares. The tests read it.
*/
static void SV_Workshop_Info_f (void)
{
	if (!sv.active || !WS_Active ())
	{
		Con_Printf ("workshop_info: no workshop map running\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	for (int num = 1; num <= svs.maxclients && num <= MAX_SCOREBOARD; ++num)
	{
		const client_t	  *client = &svs.clients[num - 1];
		const ws_player_t *p = &ws_players[num];
		if (!client->active || !client->spawned)
			continue;
		const int at = WS_ToolSlot (p->tool);
		Con_Printf (
			"workshop_info: player %d tool %s weapon %d clip %d reserve %d flares %d lava %.1f%s shells %d\n", num, at >= 0 ? ws_tools[at].name : "none",
			(int)client->edict->v.weapon, p->clip, p->reserve, p->flares, p->lava_tank, p->lava_dry ? " dry" : "", (int)client->edict->v.ammo_shells);
	}
	PR_SwitchQCVM (NULL);
}

/*
workshop_flare
The flare button: throws one from the view, the way terrain_flare does, from the same flares a VR
wrist carries (they come back over time).
*/
static void SV_Workshop_Flare_f (void)
{
	if (cmd_source == src_command)
	{
		Cmd_ForwardToServer ();
		return;
	}
	if (!WS_Active () || !host_client || !host_client->edict)
		return;
	edict_t	 *player = host_client->edict;
	const int num = NUM_FOR_EDICT (player);
	if (num < 1 || num > MAX_SCOREBOARD || player->v.health <= 0)
		return;
	if (ws_players[num].flares <= 0)
	{
		SV_ClientPrintf ("No flares left\n");
		return;
	}
	vec3_t forward, right, up, origin, velocity;
	AngleVectors (player->v.v_angle, forward, right, up);
	for (int a = 0; a < 3; ++a)
	{
		origin[a] = player->v.origin[a] + player->v.view_ofs[a] + forward[a] * 12.0f;
		velocity[a] = forward[a] * 650.0f + up[a] * 120.0f + player->v.velocity[a] * 0.5f;
	}
	if (SV_Terrain_ThrowFlare (player, origin, velocity))
		--ws_players[num].flares;
}

/*
workshop_throwflare <origin x y z> <velocity x y z>
A VR hand let go of a flare it took off the wrist. The server checks the throw is near the player
and not absurdly fast, and that a flare is left.
*/
static void SV_Workshop_ThrowFlare_f (void)
{
	if (cmd_source == src_command)
	{
		Cmd_ForwardToServer ();
		return;
	}
	if (!WS_Active () || !host_client || !host_client->edict || Cmd_Argc () != 7)
		return;
	edict_t	 *player = host_client->edict;
	const int num = NUM_FOR_EDICT (player);
	if (num < 1 || num > MAX_SCOREBOARD || player->v.health <= 0 || ws_players[num].flares <= 0)
		return;
	vec3_t origin, velocity, eye, gap;
	for (int a = 0; a < 3; ++a)
	{
		origin[a] = (float)atof (Cmd_Argv (1 + a));
		velocity[a] = (float)atof (Cmd_Argv (4 + a));
		if (!isfinite (origin[a]) || !isfinite (velocity[a]))
			return;
	}
	VectorAdd (player->v.origin, player->v.view_ofs, eye);
	VectorSubtract (origin, eye, gap);
	if (DotProduct (gap, gap) > 96.0f * 96.0f)
		VectorCopy (eye, origin); // a hand cannot be that far away
	const float speed = sqrtf (DotProduct (velocity, velocity));
	if (speed > 1200.0f)
		VectorScale (velocity, 1200.0f / speed, velocity);
	if (SV_Terrain_ThrowFlare (player, origin, velocity))
		--ws_players[num].flares;
}

void SV_Workshop_Init (void)
{
	Cvar_RegisterVariable (&workshop_tools);
	Cvar_RegisterVariable (&workshop_platform_radius);
	Cvar_RegisterVariable (&workshop_platform_thickness);
	Cvar_RegisterVariable (&workshop_platgun_speed);
	Cvar_RegisterVariable (&workshop_platgun_damage);
	Cvar_RegisterVariable (&workshop_platgun_regen);
	Cvar_RegisterVariable (&workshop_grapple_speed);
	Cvar_RegisterVariable (&workshop_grapple_pull);
	Cvar_RegisterVariable (&workshop_grapple_range);
	Cvar_RegisterVariable (&workshop_lava);
	Cvar_RegisterVariable (&workshop_grapple_damage);
	Cvar_RegisterVariable (&workshop_grapple_mantle);
	Cvar_RegisterVariable (&workshop_grapple_rethrow);
	Cvar_RegisterVariable (&workshop_grapple_cooldown);
	Cvar_RegisterVariable (&workshop_lava_coop);
	Cvar_RegisterVariable (&workshop_lava_drain);
	Cvar_RegisterVariable (&workshop_lava_refill);
	Cvar_RegisterVariable (&workshop_lava_delay);
	Cvar_RegisterVariable (&workshop_lava_restart);
	Cvar_RegisterVariable (&workshop_flares);
	Cvar_RegisterVariable (&workshop_flare_regen);
	Cmd_AddCommand_ClientCommand ("workshop_tool", SV_Workshop_Tool_f);
	Cmd_AddCommand_ClientCommand ("workshop_throwflare", SV_Workshop_ThrowFlare_f);
	Cmd_AddCommand_ClientCommand ("workshop_flare", SV_Workshop_Flare_f);
	Cmd_AddCommand ("workshop_info", SV_Workshop_Info_f);
}
