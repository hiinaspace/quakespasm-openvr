/*
 * Thrown things (grenades, backpacks, gibs: MOVETYPE_TOSS and MOVETYPE_BOUNCE) on the editable terrain.
 * GPL-2.0-or-later, as the rest of the engine.
 *
 * - SV_Terrain_TossFrame: a safety net run after each toss move. It remembers where each entity was last
 *   free and, when a move ends inside the terrain (the trace starts solid), first pushes the entity out along
 *   the field's gradient, else puts it back where it was last free with its speed taken away, giving up after
 *   a streak (after quakevr's keepInWorld in Quake/vr/vr_rigid.cpp, Copyright (C) 2020-2026 Vittorio Romeo and
 *   Quake VR contributors, GPL-2.0-or-later; the idea, not the code).
 * - SV_Terrain_TossGroundGone: a toss entity resting on the world whose terrain floor was dug away falls again.
 * - terrain_toss_test: the headless check. It throws test grenades (no touch, no think, no explosion) at the
 *   cave's walls from random open spots near them and reports how many end up stuck: not moving while inside
 *   the rock, in mid-air with nothing under them, or held still with speed left.
 */
#include "quakedef.h"
#include "terrain.h"

/* windef.h defines near and far as empty macros; this file uses them as identifiers. */
#ifdef _WIN32
#undef near
#undef far
#endif

// 1: the safety net above and the terrain trace's surface test (terrain.c, terrain_trace_surface_test); 0 both off,
// the old behaviour (for comparisons)
static void Toss_Unstick_cb (cvar_t *var)
{
	terrain_trace_surface_test = var->value != 0.0f;
}
static cvar_t terrain_toss_unstick = {"terrain_toss_unstick", "1", CVAR_NONE};

#define TOSS_MAX_STREAK 8 // put-backs in a row before the net gives up on an entity

static struct
{
	vec3_t	 free_origin;
	qboolean valid;
	int		 streak;
	float	 freetime; // the edict's identity: a reused edict has a later free time and starts over
	qboolean seen;
} toss_state[MAX_EDICTS];

static int toss_test_count; // terrain_toss_test's grenades (below)
static int toss_pushed, toss_put_back, toss_gave_up, toss_ground_released; // since the map started

void SV_Terrain_TossNewMap (void)
{
	memset (toss_state, 0, sizeof (toss_state));
	toss_pushed = toss_put_back = toss_gave_up = toss_ground_released = 0;
	toss_test_count = 0;
}

static qboolean Toss_Free (edict_t *ent, const vec3_t at)
{
	return !Terrain_BoxOverlaps (terrain_active, at, ent->v.mins, ent->v.maxs);
}

/*
After SV_Physics_Toss moved `ent`. `startsolid`: the move's trace started inside something.
Returns true when the net moved the entity.
*/
int SV_Terrain_TossFrame (edict_t *ent, int startsolid)
{
	if (!terrain_active || !terrain_toss_unstick.value || ent->free)
		return false;
	const int num = NUM_FOR_EDICT (ent);
	if (num <= 0 || num >= MAX_EDICTS)
		return false;
	if (!toss_state[num].seen || toss_state[num].freetime != ent->freetime)
	{
		memset (&toss_state[num], 0, sizeof (toss_state[num]));
		toss_state[num].seen = true;
		toss_state[num].freetime = ent->freetime;
	}
	if (!startsolid)
	{
		if (Toss_Free (ent, ent->v.origin))
		{
			VectorCopy (ent->v.origin, toss_state[num].free_origin);
			toss_state[num].valid = true;
			toss_state[num].streak = 0;
		}
		return false;
	}
	if (toss_state[num].streak >= TOSS_MAX_STREAK)
		return false;
	// stuck in the terrain: out along the gradient first (the field's distance tells how far)
	const float d = Terrain_SampleWorld (terrain_active, ent->v.origin);
	if (d > -24.0f)
	{
		vec3_t g;
		for (int a = 0; a < 3; ++a)
		{
			vec3_t p, q;
			VectorCopy (ent->v.origin, p);
			VectorCopy (ent->v.origin, q);
			p[a] += 2.0f;
			q[a] -= 2.0f;
			g[a] = Terrain_SampleWorld (terrain_active, p) - Terrain_SampleWorld (terrain_active, q);
		}
		if (VectorNormalize (g) > 0.0f)
			for (float step = -d + 1.0f; step <= -d + 9.0f; step += 4.0f)
			{
				vec3_t at;
				VectorMA (ent->v.origin, step, g, at);
				if (Toss_Free (ent, at) && SV_PointContents (at) != CONTENTS_SOLID)
				{
					VectorCopy (at, ent->v.origin);
					// keep the part of the speed that leaves the surface
					const float into = DotProduct (ent->v.velocity, g);
					if (into < 0.0f)
						VectorMA (ent->v.velocity, -into, g, ent->v.velocity);
					ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
					SV_LinkEdict (ent, false);
					++toss_pushed;
					return true;
				}
			}
	}
	if (toss_state[num].valid && Toss_Free (ent, toss_state[num].free_origin))
	{
		VectorCopy (toss_state[num].free_origin, ent->v.origin);
		VectorCopy (vec3_origin, ent->v.velocity);
		VectorCopy (vec3_origin, ent->v.avelocity);
		ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
		SV_LinkEdict (ent, false);
		++toss_put_back;
		if (++toss_state[num].streak >= TOSS_MAX_STREAK)
			++toss_gave_up;
		return true;
	}
	return false;
}

/*
A toss entity resting on the world: still held up? On a terrain map the floor may have been dug away (the stock
rule keeps world ground forever, so grenades and backpacks hung in the air after a dig). Returns true when the
entity must fall again.
*/
int SV_Terrain_TossGroundGone (edict_t *ent)
{
	if (!terrain_active || !terrain_toss_unstick.value || ent->free || PROG_TO_EDICT (ent->v.groundentity) != qcvm->edicts)
		return false;
	vec3_t below;
	VectorCopy (ent->v.origin, below);
	below[2] -= 2.0f;
	const trace_t tr = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, below, MOVE_NOMONSTERS, ent);
	if (tr.fraction < 1.0f || tr.startsolid)
		return false;
	++toss_ground_released;
	return true;
}

/*
==============================================================================
terrain_toss_test spawn <n> [seed] | mark | report | clear
==============================================================================
*/
#define TOSS_TEST_MAX 512
static int	  toss_test_ents[TOSS_TEST_MAX];
static float  toss_test_spawn[TOSS_TEST_MAX];
static vec3_t toss_test_mark[TOSS_TEST_MAX];
static double toss_test_mark_time;

static uint32_t Toss_Rand (uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}
static float Toss_Frand (uint32_t *s)
{
	return (float)(Toss_Rand (s) & 0xffffff) / (float)0x1000000;
}

static void Toss_Spawn (int n, uint32_t seed)
{
	const terrain_t *t = terrain_active;
	uint32_t		 s = seed * 2654435761u + 1u;
	int				 made = 0, tries = 0;
	while (made < n && toss_test_count < TOSS_TEST_MAX && tries < n * 4000)
	{
		++tries;
		vec3_t p;
		for (int a = 0; a < 3; ++a)
			p[a] = (float)t->origin[a] + Toss_Frand (&s) * (float)(t->size[a] * TERRAIN_CHUNK_UNITS);
		const float d = Terrain_SampleWorld (t, p);
		if (d < 24.0f || d > 96.0f || SV_PointContents (p) != CONTENTS_EMPTY)
			continue;
		// toward the nearest wall (down the gradient) with a spread, at a grenade's speed
		vec3_t g;
		for (int a = 0; a < 3; ++a)
		{
			vec3_t u, v;
			VectorCopy (p, u);
			VectorCopy (p, v);
			u[a] += 4.0f;
			v[a] -= 4.0f;
			g[a] = Terrain_SampleWorld (t, v) - Terrain_SampleWorld (t, u);
		}
		if (VectorNormalize (g) <= 0.0f)
			continue;
		vec3_t dir;
		for (int a = 0; a < 3; ++a)
			dir[a] = g[a] + (Toss_Frand (&s) - 0.5f) * 1.2f;
		VectorNormalize (dir);
		const float speed = 300.0f + 400.0f * Toss_Frand (&s);
		edict_t	   *e = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("terrain_toss_test");
		e->v.movetype = MOVETYPE_BOUNCE;
		e->v.solid = SOLID_BBOX;
		VectorScale (dir, speed, e->v.velocity);
		e->v.velocity[2] += 200.0f * Toss_Frand (&s);
		e->v.avelocity[0] = e->v.avelocity[1] = e->v.avelocity[2] = 300.0f;
		VectorCopy (vec3_origin, e->v.mins);
		VectorCopy (vec3_origin, e->v.maxs);
		VectorCopy (p, e->v.origin);
		e->v.nextthink = 0;
		SV_LinkEdict (e, false);
		toss_test_ents[toss_test_count] = NUM_FOR_EDICT (e);
		toss_test_spawn[toss_test_count++] = e->freetime;
		++made;
	}
	Con_Printf ("terrain_toss_test: threw %d test grenades (seed %u, %d tries)\n", made, seed, tries);
}

static edict_t *Toss_TestEnt (int i)
{
	edict_t *e = EDICT_NUM (toss_test_ents[i]);
	if (e->free || e->freetime != toss_test_spawn[i] || strcmp (PR_GetString (e->v.classname), "terrain_toss_test"))
		return NULL;
	return e;
}

static void Toss_Report (void)
{
	int moving = 0, resting = 0, inside = 0, midair = 0, held = 0, gone = 0, deep = 0;
	// classified the same way whatever terrain_toss_unstick is: the surface test on (the mesh decides shallow
	// readings), so both settings are measured against the same idea of inside
	const int surface_test = terrain_trace_surface_test;
	terrain_trace_surface_test = 1;
	for (int i = 0; i < toss_test_count; ++i)
	{
		edict_t *e = Toss_TestEnt (i);
		if (!e)
		{
			++gone;
			continue;
		}
		vec3_t moved;
		VectorSubtract (e->v.origin, toss_test_mark[i], moved);
		if (DotProduct (moved, moved) > 0.5f * 0.5f)
		{
			++moving;
			continue;
		}
		vec3_t below;
		VectorCopy (e->v.origin, below);
		below[2] -= 4.0f;
		const trace_t tr = SV_Move (e->v.origin, e->v.mins, e->v.maxs, below, MOVE_NOMONSTERS, e);
		const qboolean in_rock = tr.allsolid || tr.startsolid;
		deep += in_rock && Terrain_SampleWorld (terrain_active, e->v.origin) <= -8.0f;
		const qboolean speed = VectorLength (e->v.velocity) > 20.0f;
		if (in_rock)
			++inside;
		else if (tr.fraction >= 1.0f)
			++midair;
		else if (speed)
			++held;
		else
			++resting;
		if ((in_rock || tr.fraction >= 1.0f || speed) && inside + midair + held <= 6)
			Con_Printf ("terrain_toss_test: stuck #%d at %.1f %.1f %.1f sdf %.2f speed %.0f%s%s\n", i, e->v.origin[0], e->v.origin[1], e->v.origin[2],
				Terrain_SampleWorld (terrain_active, e->v.origin), VectorLength (e->v.velocity), in_rock ? " inside" : "", tr.fraction >= 1.0f ? " midair" : "");
	}
	terrain_trace_surface_test = surface_test;
	Con_Printf (
		"terrain_toss_test: %d thrown, %d moving, %d resting, stuck %d (inside %d, of them %d deep; midair %d, held %d), gone %d; net pushed %d put back %d "
		"gave up %d, ground released %d; unstick %d\n",
		toss_test_count, moving, resting, inside + midair + held, inside, deep, midair, held, gone, toss_pushed, toss_put_back, toss_gave_up,
		toss_ground_released, (int)terrain_toss_unstick.value);
}

static void Toss_Test_f (void)
{
	if (!sv.active || !terrain_active)
	{
		Con_Printf ("terrain_toss_test: needs a running terrain map\n");
		return;
	}
	const char *what = Cmd_Argv (1);
	PR_SwitchQCVM (&sv.qcvm);
	if (!strcmp (what, "spawn"))
		Toss_Spawn (Cmd_Argc () > 2 ? atoi (Cmd_Argv (2)) : 100, Cmd_Argc () > 3 ? (uint32_t)atoi (Cmd_Argv (3)) : 1u);
	else if (!strcmp (what, "mark"))
	{
		for (int i = 0; i < toss_test_count; ++i)
		{
			edict_t *e = Toss_TestEnt (i);
			if (e)
				VectorCopy (e->v.origin, toss_test_mark[i]);
		}
		toss_test_mark_time = qcvm->time;
		Con_Printf ("terrain_toss_test: marked %d\n", toss_test_count);
	}
	else if (!strcmp (what, "report"))
		Toss_Report ();
	else if (!strcmp (what, "clear"))
	{
		for (int i = 0; i < toss_test_count; ++i)
		{
			edict_t *e = Toss_TestEnt (i);
			if (e)
				ED_Free (e);
		}
		toss_test_count = 0;
	}
	else
		Con_Printf ("terrain_toss_test spawn <n> [seed] | mark | report | clear\n");
	PR_SwitchQCVM (NULL);
}

/*
==============================================================================
Look-test aids for the stills (tests/terrain_look.gdb):
terrain_look_find [n] [seed]: (n defaults to terrain_look_spot) puts the first player at the n-th spot (from 0) where a floor runs ahead to a wall
	380 to 600 units away, looking along it level, and prints the spot.
terrain_flare_ahead [dist]: drops a flare `dist` units (300) ahead of the first player's eye, onto the floor there.
==============================================================================
*/
static cvar_t terrain_look_spot = {"terrain_look_spot", "0", CVAR_NONE}; // terrain_look_find's spot without an argument

static qboolean Look_Ray (const float from[3], const float to[3], float *frac)
{
	terrain_hit_t hit;
	const float	  zero[3] = {0, 0, 0};
	*frac = 1.0f;
	if (Terrain_TraceBox (terrain_active, from, zero, zero, to, &hit))
		*frac = hit.fraction;
	trace_t tr = SV_Move ((float *)from, vec3_origin, vec3_origin, (float *)to, MOVE_NOMONSTERS, NULL);
	if (tr.fraction < *frac)
		*frac = tr.fraction;
	return *frac < 1.0f;
}

static void Look_Find_f (void)
{
	if (!sv.active || !terrain_active || svs.maxclients < 1 || !svs.clients[0].active)
	{
		Con_Printf ("terrain_look_find: needs a terrain map with a player\n");
		return;
	}
	const int want = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : (int)terrain_look_spot.value;
	uint32_t  s = (Cmd_Argc () > 2 ? (uint32_t)atoi (Cmd_Argv (2)) : 5u) * 2246822519u + 7u;
	const terrain_t *t = terrain_active;
	PR_SwitchQCVM (&sv.qcvm);
	int found = 0;
	for (int tries = 0; tries < 200000; ++tries)
	{
		float p[3];
		for (int a = 0; a < 3; ++a)
			p[a] = (float)t->origin[a] + Toss_Frand (&s) * (float)(t->size[a] * TERRAIN_CHUNK_UNITS);
		if (Terrain_SampleWorld (t, p) < 48.0f || SV_PointContents (p) != CONTENTS_EMPTY)
			continue;
		float down[3] = {p[0], p[1], p[2] - 200.0f}, f;
		if (!Look_Ray (p, down, &f))
			continue;
		const float floor_z = p[2] - 200.0f * f;
		const float eye[3] = {p[0], p[1], floor_z + 46.0f}; // origin 24 above the feet, the eye 22 above that
		if (Terrain_SampleWorld (t, eye) < 32.0f)
			continue;
		for (int k = 0; k < 16; ++k)
		{
			const float yaw = (float)k * 22.5f, rad = yaw * (float)M_PI / 180.0f;
			const float dir[3] = {cosf (rad), sinf (rad), 0.0f};
			const float far[3] = {eye[0] + dir[0] * 700.0f, eye[1] + dir[1] * 700.0f, eye[2]};
			if (!Look_Ray (eye, far, &f) || f * 700.0f < 380.0f || f * 700.0f > 600.0f)
				continue;
			// a floor all the way along, within a step or two of the start's
			qboolean floor_ok = true;
			for (float d = 60.0f; d <= 330.0f && floor_ok; d += 30.0f)
			{
				const float at[3] = {eye[0] + dir[0] * d, eye[1] + dir[1] * d, eye[2]}, under[3] = {at[0], at[1], at[2] - 120.0f};
				float		g;
				floor_ok = Look_Ray (at, under, &g) && g * 120.0f > 20.0f;
			}
			if (!floor_ok)
				continue;
			if (found++ < want)
				break;
			edict_t *pl = svs.clients[0].edict;
			pl->v.origin[0] = eye[0];
			pl->v.origin[1] = eye[1];
			pl->v.origin[2] = floor_z + 24.0f;
			VectorCopy (vec3_origin, pl->v.velocity);
			pl->v.angles[0] = pl->v.v_angle[0] = 0.0f;
			pl->v.angles[1] = pl->v.v_angle[1] = yaw;
			pl->v.angles[2] = pl->v.v_angle[2] = 0.0f;
			pl->v.fixangle = 1;
			SV_LinkEdict (pl, false);
			Con_Printf ("terrain_look_find: spot %d at %.0f %.0f %.0f yaw %.1f, wall %.0f units ahead\n", want, pl->v.origin[0], pl->v.origin[1],
				pl->v.origin[2], yaw, f * 700.0f);
			PR_SwitchQCVM (NULL);
			return;
		}
	}
	Con_Printf ("terrain_look_find: no spot %d\n", want);
	PR_SwitchQCVM (NULL);
}

static void Look_Flare_f (void)
{
	if (!sv.active || !terrain_active || svs.maxclients < 1 || !svs.clients[0].active)
		return;
	const float dist = Cmd_Argc () > 1 ? (float)atof (Cmd_Argv (1)) : 300.0f;
	PR_SwitchQCVM (&sv.qcvm);
	edict_t *pl = svs.clients[0].edict;
	vec3_t	 forward, right, up;
	AngleVectors (pl->v.v_angle, forward, right, up);
	float at[3];
	for (int a = 0; a < 3; ++a)
		at[a] = pl->v.origin[a] + pl->v.view_ofs[a] + forward[a] * dist;
	const float zero[3] = {0, 0, 0};
	if (SV_Terrain_ThrowFlare (pl, at, zero))
		Con_Printf ("terrain_flare_ahead: flare at %.0f %.0f %.0f\n", at[0], at[1], at[2]);
	PR_SwitchQCVM (NULL);
}

void SV_Terrain_TossInit (void)
{
	Cvar_RegisterVariable (&terrain_toss_unstick);
	Cvar_SetCallback (&terrain_toss_unstick, Toss_Unstick_cb);
	Cmd_AddCommand ("terrain_toss_test", Toss_Test_f);
	Cmd_AddCommand ("terrain_look_find", Look_Find_f);
	Cvar_RegisterVariable (&terrain_look_spot);
	Cmd_AddCommand ("terrain_flare_ahead", Look_Flare_f);
}
