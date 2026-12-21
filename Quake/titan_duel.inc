// Standalone BSP duel. The Titan's frags/ltime hold the exchange and deadline,
// armorvalue the bank exposed by this swing, teleport_time the director deadline.
// Service beacons store remaining repair time in health. All survive saves.
enum { DUEL_READY, DUEL_SWING, DUEL_OPEN, DUEL_COUNTER, DUEL_STALL, DUEL_DOWN };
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
	for (int i = 0; debris && remove && i < 4; i++)
	{
		edict_t *e = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_fragment");
		e->v.model = PR_SetEngineString (DUEL_SHARD);
		e->v.modelindex = SV_ModelIndex (DUEL_SHARD);
		e->v.angles[2] = 90 * i;
		e->v.movetype = MOVETYPE_TOSS;
		VectorCopy (p, e->v.origin);
		e->v.velocity[0] = i & 1 ? 310 : -310;
		e->v.velocity[1] = i & 2 ? 410 : -410;
		e->v.velocity[2] = 270 + 90*i;
		e->v.avelocity[0] = 275;
		e->v.avelocity[1] = 135 + 70*i;
		e->v.think = remove - qcvm->functions;
		e->v.nextthink = qcvm->time + 1.4f;
		SV_LinkEdict (e, false);
	}
}

static void Duel_Init (void)
{
	SV_Precache_Model (DUEL_SANTA);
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

static void Duel_Animate (float now)
{
	edict_t *boss = giant.ent, *s = giant.santa;
	int stage = boss->v.frags;
	const float left = boss->v.ltime - now;
	int frame = giant.titan_frames[0] + (int)(now/.65f)%4;
	int pose = (int)(now/.55f)%9;
	// Foundry double cut. The two passes share the original swing timing.
	if (stage == DUEL_SWING)
		pose = 9 + CLAMP (0, (int)((2.f-left)/.4f), 4);
	else if (stage == DUEL_OPEN)
	{
		float elapsed = 9.f - left;
		if (elapsed < 3.6f)
			pose = 14 + CLAMP (0, (int)(elapsed/.4f), 8);
		if (elapsed < 1.35f)
			frame = giant.titan_frames[3] + 4 + CLAMP (0, (int)(elapsed/.45f), 2);
	}
	else if (stage == DUEL_COUNTER)
		frame = giant.titan_frames[1] + CLAMP (0, (int)((2.f-left)/.66f), 2);
	else if (stage == DUEL_READY && left > 2.65f)
		frame = giant.titan_frames[2] + CLAMP (0, (int)((4.f-left)/.45f), 2);
	else if (stage == DUEL_DOWN)
		frame = giant.titan_frames[3] + CLAMP (0, (int)(-left/.45f), 3);
	if (stage == DUEL_STALL)
		pose = 25;
	else if (stage == DUEL_READY && left > 2.65f)
		pose = left > 3.55f ? 0 : 23 + CLAMP (0, (int)((3.55f-left)/.18f), 4);
	if (s->v.frame != pose)
	{
		s->oldframe = s->v.frame;
		s->oldthinktime = now;
		s->v.frame = pose;
		s->v.nextthink = now + (pose >= 23 ? .18f : .4f);
	}
	// The lunge is baked into the upper body. Time the impact to full
	// extension, after the charge has blended into the first strike.
	if (frame == giant.titan_frames[2] + 1 && giant.frame != frame)
	{
		vec3_t impact = {780, -470, 1960};
		Duel_Burst (impact, false);
		SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
	}
	if (frame != giant.frame)
		Giant_StartFrame (frame);
	giant.world_time = -1;
	Giant_UpdateWorld ();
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
		e->v.origin[i == 4 ? 0 : 1] += i%2 ? 65 : -65;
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
	if (!boss->v.ltime)
	{
		boss->v.ltime = now + 2.6f;
		boss->v.teleport_time = now + 10;
		Rig_Cue ("Santa: I'll crack the armour!\nShoot the rings after I swing.");
	}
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
	if (boss->v.frags != DUEL_DOWN && now >= boss->v.teleport_time)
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
			{
				vec3_t impact = {-970, -420, 1890};
				Duel_Burst (impact, false);
			}
			Con_Printf ("duel: exposed %s\n", duel_banks[(int)boss->v.armorvalue]);
			SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
			break;
		case DUEL_OPEN:
			boss->v.frags = DUEL_COUNTER;
			boss->v.ltime = now + 2;
			SV_StartSound (boss, NULL, 0, "titan/charge.wav", 255, 0);
			break;
		case DUEL_COUNTER:
			giant.repair[giant.repair[0]->v.health > 0 ? 1 : 0]->v.health = 2;
			boss->v.frags = DUEL_READY;
			boss->v.ltime = now + 4;
			break;
		}
	}
	if (boss->v.frags == DUEL_READY && Duel_Faults () == 2 && boss->v.ltime-now < 2.65f)
	{
		boss->v.frags = DUEL_STALL;
		Rig_Cue ("Santa stalled!\nStand on a lit + to repair.");
	}
	if (boss->v.frags == DUEL_STALL && Duel_Faults () < 2)
	{
		boss->v.frags = DUEL_READY;
		boss->v.ltime = now + 2;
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
	if (now >= giant.next_pad_fx)
		giant.next_pad_fx = now + .2;
}
