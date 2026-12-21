// Standalone BSP duel. The Titan's frags/ltime hold the exchange and deadline,
// armorvalue the bank exposed by this swing, teleport_time the director deadline.
// ideal_yaw counts counterattacks, each followed by a 20 degree step.
// Service beacons store remaining repair time in health. All survive saves.
enum { DUEL_READY, DUEL_SWING, DUEL_OPEN, DUEL_COUNTER, DUEL_STALL, DUEL_DOWN, DUEL_CALL, DUEL_DROP, DUEL_AIR };
#define DUEL_TARGET "progs/titan/shutter.mdl"
#define DUEL_SHARD "progs/titan/shard.mdl"
#define DUEL_CROSS "progs/titan/repair.spr"

static const char *const duel_banks[] = {"knees", "arms", "back"};
static const vec3_t duel_mounts[] = {
	{100,-720,710}, {100,720,710}, {0,-1540,1840}, {0,1540,1840}, {-760,0,2220}
};

static void Duel_Burst (vec3_t p, qboolean debris)
{
	if (sv.datagram.maxsize - sv.datagram.cursize >= 16)
	{
		MSG_WriteByte (&sv.datagram, svc_temp_entity);
		MSG_WriteByte (&sv.datagram, TE_EXPLOSION);
		for (int a = 0; a < 3; a++)
			MSG_WriteCoord (&sv.datagram, p[a], sv.protocolflags);
	}
	vec3_t up = {0,0,12};
	SV_StartParticle (p, up, 232, 200);
	dfunction_t *remove = ED_FindFunction ("SUB_Remove");
	for (int i = 0; debris && remove && i < 14; i++)
	{
		edict_t *e = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_fragment");
		e->v.model = PR_SetEngineString (DUEL_SHARD);
		e->v.modelindex = SV_ModelIndex (DUEL_SHARD);
		const float a = i * 2.4f;
		e->v.angles[2] = i*137;
		e->v.movetype = MOVETYPE_TOSS;
		VectorCopy (p, e->v.origin);
		e->v.velocity[0] = cosf (a) * (330 + i*19);
		e->v.velocity[1] = sinf (a) * (330 + i*19);
		e->v.velocity[2] = 340 + 75*(i%6);
		e->v.avelocity[0] = 115;
		e->v.avelocity[1] = 95 + 21*(i%5);
		e->v.think = remove - qcvm->functions;
		e->v.nextthink = qcvm->time + 3.1f;
		eval_t *gravity = GetEdictFieldValue (e, ED_FindFieldOffset ("gravity"));
		if (gravity)
			gravity->_float = .44f;
		SV_LinkEdict (e, false);
	}
}

#include "titan_barrage.inc"

static void Duel_Impact (float x, float y, float z);
#include "titan_descent.inc"

static void Duel_Init (void)
{
	SV_Precache_Model (DUEL_SANTA);
	if (giant.numframes != 179 || sv.models[SV_ModelIndex (DUEL_SANTA)]->numframes != 88)
		Host_Error ("Rebuild both duel models with tests/play-duel.sh");
	Duel_InitBarrage ();
	SV_Precache_Model (DUEL_CROSS);
	SV_Precache_Model (DUEL_TARGET);
	SV_Precache_Model (DUEL_SHARD);
	SV_Precache_Sound ("ogre/ogsawatk.wav");
	edict_t *s = giant.santa = ED_Alloc ();
	s->v.classname = PR_SetEngineString ("duel_santa");
	s->v.model = PR_SetEngineString (DUEL_SANTA);
	s->v.modelindex = SV_ModelIndex (DUEL_SANTA);
	s->v.origin[0] = 1440;
	s->v.origin[2] = 1056;
	s->v.angles[1] = 180;
	s->v.movetype = MOVETYPE_STEP;
	s->v.flags = FL_FLY;
	s->v.think = giant.ent->v.think;
	for (int k = 0; k < 3; k++)
	{
		s->v.mins[k] = -2200;
		s->v.maxs[k] = 2600;
	}
	SV_LinkEdict (s, false);
	for (int i = 0; i < 2; i++)
	{
		edict_t *e = giant.repair[i] = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_repair");
		e->v.model = PR_SetEngineString (DUEL_CROSS);
		e->v.origin[0] = 1952;
		e->v.origin[1] = i ? 1820 : -1820;
		e->v.origin[2] = 724;
		SV_LinkEdict (e, false);
	}
	for (int i = 0; i < NUM_WEAK; ++i)
	{
		giant.weak[i].vert = Giant_ClosestVertex (giant.titan_frames[0], duel_mounts[i]);
		edict_t *e = giant.weak[i].ent;
		e->v.model = PR_SetEngineString (DUEL_TARGET);
		e->v.modelindex = SV_ModelIndex (DUEL_TARGET);
		e->v.angles[1] = i == 4 ? 180 : (i%2 ? 90 : 270);
		e->v.health = e->v.max_health = WEAK_HEALTH + (i == 4 ? 48 : 24);
	}
	SV_Director_RigRaid (0);
	Duel_Scenery ();
}

static int Duel_Bank (void)
{
	for (int i = 0; i < NUM_WEAK; i++)
		if (giant.weak[i].ent->v.health > WEAK_HEALTH)
			return i/2;
	return 3;
}

static int Duel_Faults (void)
{
	return (giant.repair[0]->v.health > 0) + (giant.repair[1]->v.health > 0);
}

static qboolean Duel_Objective (obj_snapshot_t *o)
{
	edict_t *boss = giant.ent;
	const int stage = boss->v.frags, bank = Duel_Bank (), faults = Duel_Faults ();
	o->kind = OBJ_KIND_TITAN;
	o->phase = OBJ_PHASE_TITAN_RELAY;
	o->count = faults;
	o->total = 2;
	if (stage == DUEL_CALL || stage == DUEL_DROP)
	{
		q_strlcpy (o->action, stage == DUEL_DROP ? "Incoming! Look up!" : "Titan shielded | Santa inbound", sizeof (o->action));
		return true;
	}
	if (bank == 3)
	{
		o->phase = OBJ_PHASE_TITAN_FALLEN;
		q_strlcpy (o->action, "Santa wins! F2 to fight again", sizeof (o->action));
		return true;
	}
	const qboolean shoot = stage == DUEL_OPEN && bank == (int)boss->v.armorvalue;
	for (int i = 0; i < NUM_WEAK; ++i)
	{
		edict_t *e = giant.weak[i].ent;
		if (i/2 == bank && e->v.health > WEAK_HEALTH)
		{
			obj_target_t *t = &o->targets[o->num_targets++];
			t->type = OBJ_TARGET_RELAY;
			VectorCopy (e->v.origin, t->pos);
		}
	}
	for (int i = 0; i < 2; ++i)
		if (giant.repair[i]->v.health > 0)
		{
			obj_target_t *t = &o->targets[o->num_targets++];
			t->type = OBJ_TARGET_DRILL;
			VectorCopy (giant.repair[i]->v.origin, t->pos);
		}
	if (faults == 2)
		q_strlcpy (o->action, "Stalled! Stand under a + for 2s", sizeof (o->action));
	else if (shoot)
		q_snprintf (o->action, sizeof (o->action), "Shoot %s! %ds | Santa %d/2", duel_banks[bank],
					(int)ceil (boss->v.ltime-qcvm->time), 2-faults);
	else
		q_snprintf (o->action, sizeof (o->action), "Next: %s | %s", duel_banks[bank], faults ? "Stand at + to repair" : "9 grapple  3 shotgun");
	return true;
}

static void Duel_Impact (float x, float y, float z)
{
	const float angle = giant.ent->v.angles[1] * M_PI / 180;
	vec3_t impact = {x*cosf (angle)-y*sinf (angle), x*sinf (angle)+y*cosf (angle), z};
	Duel_Burst (impact, false);
}

static void Duel_Animate (float now)
{
	edict_t *boss = giant.ent, *s = giant.santa;
	int stage = boss->v.frags;
	const float left = boss->v.ltime - now;
	int frame = giant.titan_frames[0] + (int)(now/.65f)%4;
	int pose = (int)(now/.55f)%9;
	// Both rigs are baked with a twelve-key sidestep. Rotate their roots
	// together during recovery, never while the sockets are exposed.
	const int turns = (int)boss->v.ideal_yaw;
	const qboolean recovery = turns && stage == DUEL_READY;
	const qboolean stalled = stage == DUEL_STALL || (recovery && Duel_Faults () == 2);
	float progress = stalled ? 0 : recovery ? CLAMP (0.f, (2.f-left)/1.8f, 1.f) : 1;
	const float yaw = 20.f * (turns-1+progress);
	const float angle = yaw * M_PI / 180;
	boss->v.angles[1] = yaw;
	s->v.angles[1] = yaw + 180;
	boss->v.origin[0] = -1440 * cosf (angle);
	boss->v.origin[1] = -1440 * sinf (angle);
	s->v.origin[0] = -boss->v.origin[0];
	s->v.origin[1] = -boss->v.origin[1];
	SV_LinkEdict (boss, false);
	SV_LinkEdict (s, false);

	const int variant = (turns - (recovery || stalled)) % 3;
	const int swing = variant ? 28 + (variant-1)*14 : 9;
	const int windup = variant ? 17 + (variant-1)*6 : giant.titan_frames[1];
	const int strike = windup+3;
	const qboolean stepping = recovery && !stalled && left <= 2.f && left > .2f;
	if (stepping)
	{
		int key = CLAMP (0, (int)(progress*12), 11);
		frame = 29 + key;
		pose = 56 + key;
	}
	else if (stage == DUEL_SWING)
		pose = swing + CLAMP (0, (int)((2.f-left)/.4f), 4);
	else if (stage == DUEL_OPEN)
	{
		float elapsed = 9.f - left;
		if (elapsed < 3.6f)
			pose = swing + 5 + CLAMP (0, (int)(elapsed/.4f), 8);
		if (elapsed < 1.35f)
			frame = giant.titan_frames[3] + 4 + CLAMP (0, (int)(elapsed/.45f), 2);
	}
	else if (stage == DUEL_COUNTER)
		frame = windup + CLAMP (0, (int)((2.f-left)/.66f), 2);
	else if (stage == DUEL_READY && left > 2.65f && boss->v.weapon >= 0)
		frame = strike + CLAMP (0, (int)((4.f-left)/.45f), 2);
	else if (stage == DUEL_DOWN)
		frame = giant.titan_frames[3] + CLAMP (0, (int)(-left/.45f), 3);
	if (stage == DUEL_STALL)
		pose = 25;
	else if (stage == DUEL_READY && left > 2.65f && boss->v.weapon >= 0)
		pose = left > 3.55f ? 0 : 23 + CLAMP (0, (int)((3.55f-left)/.18f), 4);
	if (stage != DUEL_DROP)
		Duel_PoseSanta (pose, stepping ? .15f : pose >= 23 && pose < 28 ? .18f : .4f);
	// The lunge is baked into the upper body. Time the impact to full
	// extension, after the charge has blended into the first strike.
	if (frame == strike + 1 && giant.frame != frame)
	{
		Duel_Impact (580, -535, variant == 1 ? 1780 : variant == 2 ? 1320 : 1630);
		SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
	}
	duel_shot_t shot = Duel_AimFrame (now, stage, turns, &frame);
	// A repair can interrupt the turn. Unwind in 30 degree increments
	// before stepping, avoiding a half-turn in a single MDL blend.
	if (recovery && boss->v.weapon < 0 && left > 2)
	{
		int sector = (int)boss->v.idealpitch;
		int limit = (int)((left-2)/.15f);
		frame = 41 + (6+CLAMP (-limit, sector, limit))*10;
	}
	if (frame != giant.frame)
		Giant_StartFrame (frame);
	giant.world_time = -1;
	Giant_UpdateWorld ();
	Duel_FireFX (shot);
	for (int i = 0; i < NUM_WEAK; ++i)
	{
		edict_t *e = giant.weak[i].ent;
		const qboolean live = e->v.health > WEAK_HEALTH;
		const qboolean open = live && stage == DUEL_OPEN && i/2 == (int)boss->v.armorvalue;
		if (!live && e->v.modelindex)
		{
			Con_Printf ("duel: socket %d broken\n", i);
			Duel_Burst (e->v.origin, true);
			SV_StartSound (e, NULL, 0, "hknight/pain1.wav", 255, 0);
		}
		// The four shutters slide apart on the same socket edict.
		e->v.modelindex = live ? SV_ModelIndex (DUEL_TARGET) : 0;
		e->v.frame = open;
		e->v.solid = open ? SOLID_BBOX : SOLID_NOT;
		e->v.takedamage = open;
		e->v.effects = open ? EF_BRIGHTLIGHT : 0;
		VectorCopy (giant.world[giant.weak[i].vert], e->v.origin);
		e->v.angles[1] = yaw + (i == 4 ? 180 : i%2 ? 90 : 270);
		float normal = e->v.angles[1] * M_PI / 180;
		e->v.origin[0] += 65*cosf (normal);
		e->v.origin[1] += 65*sinf (normal);
		if (open && now >= giant.next_pad_fx)
			Titan_PulseRing (e->v.origin, 245, 4);
		SV_LinkEdict (e, false);
	}
}

static void Duel_Frame (void)
{
	edict_t *boss = giant.ent;
	const float now = qcvm->time;
	int players = 0;
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t *p = Titan_Player (i);
		if (!p)
			continue;
		++players;
		p->v.items = (int)p->v.items | IT_SUPER_SHOTGUN;
		p->v.ammo_shells = q_max (24, p->v.ammo_shells);
		for (int j = 0; j < 2; j++)
		{
			edict_t *e = giant.repair[j];
			vec3_t d;
			VectorSubtract (p->v.origin, e->v.origin, d);
			if (e->v.health <= 0 || !((int)p->v.flags & FL_ONGROUND) ||
				fabsf (d[0]) > 160 || fabsf (d[1]) > 160 || fabsf (d[2]+116) > 16)
				continue;
			e->v.health -= host_frametime;
			if (e->v.health <= 0)
			{
				Con_Printf ("duel: repaired %d\n", j);
				SV_StartSound (e, NULL, 0, "misc/r_tele1.wav", 255, 0);
			}
		}
	}
	if (!players)
		return;
	if (boss->v.frags == DUEL_AIR)
	{
		Duel_Freefall (now);
		return;
	}
	if (!boss->v.ltime)
		boss->v.ltime = now;
	if (boss->v.frags == DUEL_CALL || boss->v.frags == DUEL_DROP)
		Duel_Entrance (now);
	if (Duel_Bank () == 3 && boss->v.frags != DUEL_DOWN)
	{
		boss->v.health = -1;
		boss->v.frags = DUEL_DOWN;
		boss->v.ltime = now;
		Rig_Cue ("Santa wins!");
		for (int i = svs.maxclients+1; i < qcvm->num_edicts; ++i)
		{
			edict_t *m = EDICT_NUM (i);
			if (!m->free && m->v.health > 0 && !strcmp (PR_GetString (m->v.classname), "monster_knight"))
				ED_Free (m);
		}
	}
	if (boss->v.frags < DUEL_DOWN && now >= boss->v.teleport_time)
	{
		SV_Director_RigRaid (players);
		boss->v.teleport_time = now + (players > 1 ? 10 : 14);
	}
	if (now >= boss->v.ltime)
	{
		switch ((int)boss->v.frags)
		{
		case DUEL_READY:
			boss->v.frags = DUEL_SWING;
			boss->v.ltime = now + 2;
			SV_StartSound (giant.santa, NULL, 0, "ogre/ogsawatk.wav", 255, 0);
			break;
		case DUEL_SWING:
			boss->v.frags = DUEL_OPEN;
			boss->v.armorvalue = Duel_Bank ();
			boss->v.ltime = now + 9;
			Duel_Impact (-1240, -390, (int)boss->v.ideal_yaw % 3 == 1 ? 2300 : (int)boss->v.ideal_yaw % 3 == 2 ? 740 : 1350);
			Con_Printf ("duel: orbit %.0f variant %d\n", boss->v.angles[1], (int)boss->v.ideal_yaw % 3);
			Con_Printf ("duel: exposed %s\n", duel_banks[(int)boss->v.armorvalue]);
			SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
			break;
		case DUEL_OPEN:
			boss->v.frags = DUEL_COUNTER;
			boss->v.ltime = now + 2;
			SV_StartSound (boss, NULL, 0, "titan/charge.wav", 255, 0);
			break;
		case DUEL_COUNTER:
			boss->v.ideal_yaw += 1;
			boss->v.weapon = 0;
			giant.repair[giant.repair[0]->v.health > 0 ? 1 : 0]->v.health = 2;
			boss->v.frags = DUEL_READY;
			boss->v.ltime = now + 4;
			break;
		}
	}
	if (boss->v.frags == DUEL_READY && Duel_Faults () == 2 && boss->v.ltime-now < 2.65f)
	{
		boss->v.frags = DUEL_STALL;
		boss->v.ltime = now;
		Rig_Cue ("Santa stalled!\nStand on a lit + to repair.");
	}
	if (boss->v.frags == DUEL_STALL && Duel_Faults () < 2)
	{
		boss->v.frags = DUEL_READY;
		boss->v.idealpitch = giant.frame < 41 ? 0 : (giant.frame-41)/10-6;
		boss->v.ltime = now + 2 + .15f*fabsf (boss->v.idealpitch);
	}
	for (int j = 0; j < 2; ++j)
	{
		edict_t *e = giant.repair[j];
		e->v.modelindex = e->v.health > 0 && boss->v.frags != DUEL_DOWN ? SV_ModelIndex (DUEL_CROSS) : 0;
		e->v.effects = e->v.modelindex ? EF_BRIGHTLIGHT : 0;
		if (e->v.modelindex && now >= giant.warning_ping)
			Titan_PulseRing (e->v.origin, 111, 5);
	}
	if (now >= giant.warning_ping)
		giant.warning_ping = now + .25;
	Duel_Animate (now);
	if (boss->v.frags == DUEL_DOWN)
		Duel_Freefall (now);
	if (now >= giant.next_pad_fx)
		giant.next_pad_fx = now + .2;
}
