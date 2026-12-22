// The Titan's ranged attacks: a beam along the aim it locked, a salvo of rockets on the spot it locked, and
// thorn pods that hunt one player each. Pods can be shot down, and like the rockets they break on the arena.
// boss weapon identifies the attack, oldorigin holds the locked target, weaponframe the last 10 Hz tick.
// A shot's ltime is its launch, weapon its kind, enemy its prey, frags the attack that launched it.
static cvar_t duel_damage = {"duel_damage", "1", CVAR_NONE}; // the beam, rockets and pods, times this
#define DUEL_ROCKET "progs/titan/salvo.mdl"
#define DUEL_FOCUS "progs/titan/focus.mdl"
#define DUEL_THORN "progs/titan/thorn.mdl"
#define DUEL_SHOTS ((int)countof (giant.shots) - 1) // the last one is the charge dial
#define DUEL_POD_SPEED 430.f
#define DUEL_ROCKET_SPEED 1250.f
enum { DUEL_LANCE, DUEL_SALVO, DUEL_SWARM };

static void Duel_InitBarrage (void)
{
	SV_Precache_Model (DUEL_ROCKET);
	SV_Precache_Model (DUEL_FOCUS);
	SV_Precache_Model (DUEL_THORN);
	SV_Precache_Sound ("weapons/lstart.wav");
	SV_Precache_Sound ("shalrath/attack.wav");
	SV_Precache_Sound ("weapons/rocket1i.wav");
	// Rest-pose sockets. Follow actual blended vertices, including the kick.
	const vec3_t mounts[] = {{145,-78,2730}, {145,78,2730}, {270,-1090,932}, {270,1090,932}};
	for (int i = 0; i < 4; i++)
		giant.muzzle[i] = Giant_ClosestVertex (0, mounts[i]);
	for (int i = 0; i < countof (giant.shots); i++)
	{
		edict_t *e = giant.shots[i] = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_shot");
		e->v.impulse = i;
	}
}

static void Duel_Arc (edict_t *anchor, const vec3_t start, const vec3_t end, int type)
{
	if (sv.datagram.maxsize - sv.datagram.cursize < 32)
		return;
	MSG_WriteByte (&sv.datagram, svc_temp_entity);
	MSG_WriteByte (&sv.datagram, type);
	MSG_WriteShort (&sv.datagram, NUM_FOR_EDICT (anchor));
	for (int i = 0; i < 3; ++i)
		MSG_WriteCoord (&sv.datagram, start[i], sv.protocolflags);
	for (int i = 0; i < 3; ++i)
		MSG_WriteCoord (&sv.datagram, end[i], sv.protocolflags);
}

typedef struct
{
	int mode;
	float time;
	qboolean still; // fired from the crown, without turning the body
} duel_shot_t;

// Six seconds an attack. The body only turns to aim while no arm or back socket is on offer.
static duel_shot_t Duel_AimFrame (float now, int stage, int turns, int *frame)
{
	edict_t *boss = giant.ent;
	duel_shot_t shot = {-1, 0, false};
	int cycle = turns, tag;
	float t = now - boss->v.ltime, period = 8;
	if (stage == DUEL_STALL || stage == DUEL_CALL)
	{
		// The first beacons are peaceful, unless a test is hurrying Santa along.
		if (stage == DUEL_CALL && duel_wait_beacons.value)
			t -= 8;
		period = stage == DUEL_CALL && duel_wait_beacons.value ? 10 : 6.5f;
		if (t < 0)
			return shot;
		cycle += (int)(t/period);
		tag = -1-cycle;
	}
	else if (stage == DUEL_OPEN)
	{
		t = now - boss->v.dmg_save - 1.65f;
		if (t < 0 || boss->v.ltime - now < 6-fmodf (t, period))
			return shot; // it would still be aiming at the end
		cycle += (int)(t/period);
		tag = 1+turns*16+2*(int)(t/period);
		shot.still = boss->v.armorvalue != 0;
	}
	else if (stage == DUEL_READY && t > .5f)
	{
		// waiting for Santa to be repaired
		t -= .5f;
		cycle += 1+(int)(t/period);
		tag = 2+turns*16+2*(int)(t/period);
		shot.still = true;
	}
	else
		return shot;
	t = fmodf (t, period);
	if (t >= 6)
		return shot;
	if (boss->v.weapon != tag)
	{
		if (t > .3f)
			return shot;
		edict_t *player = NULL;
		for (int i = 0; !player && i < svs.maxclients; i++)
			player = Titan_Player ((i+cycle) % svs.maxclients);
		if (!player)
			return shot;
		VectorCopy (player->v.origin, boss->v.oldorigin);
		boss->v.weapon = tag;
		boss->v.weaponframe = -1;
		SV_StartSound (boss, NULL, 0, "titan/charge.wav", 255, 0);
		Con_Printf ("duel: warning %d stage %d\n", cycle%3, stage);
	}

	shot.mode = cycle%3;
	shot.time = t;
	if (shot.still)
		return shot;
	vec3_t d;
	VectorSubtract (boss->v.oldorigin, boss->v.origin, d);
	const float relative = atan2f (d[1],d[0])*180/M_PI - boss->v.angles[1];
	int sector = (int)roundf (remainderf (relative, 360)/30);
	int reach = (int)(q_min (t+.15f,6-t)/.15f);
	sector = CLAMP (-reach, sector, reach);
	// Ten keys at each 30-degree heading, see duel_barrage.traverse.
	int key = 0;
	if (t >= 1 && t < 4.85f)
	{
		key = 1 + shot.mode*3;
		if (t >= 1.45f && t < 4.45f)
		{
			key++;
			if (t >= 2.6f && t < 3.8f && fmodf (t-2.6f,.4f) < .16f)
				key++;
		}
	}
	*frame = 41 + (sector+6)*10 + key;
	return shot;
}

static void Duel_HideShot (edict_t *e)
{
	e->v.modelindex = 0;
	e->v.model = 0;
	e->v.effects = 0;
	e->v.solid = SOLID_NOT;
	e->v.takedamage = 0;
	SV_LinkEdict (e, false);
}

static void Duel_ClearShots (void)
{
	for (int i = 0; i < countof (giant.shots); i++)
		if (giant.shots[i] && giant.shots[i]->v.modelindex)
			Duel_HideShot (giant.shots[i]);
}

static void Duel_Hurt (edict_t *player, edict_t *by, float damage)
{
	dfunction_t *f = ED_FindFunction ("T_Damage");
	damage *= q_max (0.f, duel_damage.value);
	if (!f || !player->v.takedamage || damage <= 0)
		return;
	const int self = pr_global_struct->self, other = pr_global_struct->other;
	G_INT (OFS_PARM0) = EDICT_TO_PROG (player);
	G_INT (OFS_PARM1) = EDICT_TO_PROG (by);
	G_INT (OFS_PARM2) = EDICT_TO_PROG (giant.ent);
	G_FLOAT (OFS_PARM3) = damage;
	pr_global_struct->time = qcvm->time;
	pr_global_struct->self = EDICT_TO_PROG (player); // T_Damage writes to self when player is invulnerable; world is fatal
	PR_ExecuteProgram (f - qcvm->functions);
	pr_global_struct->self = self;
	pr_global_struct->other = other;
}

// An ordinary rocket's size of blast. Cover between it and a player helps.
static void Duel_Explode (edict_t *e, float damage)
{
	if (sv.datagram.maxsize - sv.datagram.cursize >= 16)
	{
		MSG_WriteByte (&sv.datagram, svc_temp_entity);
		MSG_WriteByte (&sv.datagram, TE_EXPLOSION);
		for (int a = 0; a < 3; a++)
			MSG_WriteCoord (&sv.datagram, e->v.origin[a], sv.protocolflags);
	}
	e->v.solid = SOLID_NOT;
	for (int i = 0; damage > 0 && i < svs.maxclients; i++)
	{
		edict_t *p = Titan_Player (i);
		vec3_t	 d;
		if (!p)
			continue;
		VectorSubtract (p->v.origin, e->v.origin, d);
		const float dist = q_max (0.f, VectorLength (d) - 24);
		if (dist >= 150)
			continue;
		trace_t tr = SV_Move (e->v.origin, vec3_origin, vec3_origin, p->v.origin, MOVE_NOMONSTERS, e);
		if (tr.fraction < 1 && dist > 8)
			continue;
		Con_DPrintf ("duel: shot %.0f hit player %d\n", e->v.impulse, i+1);
		Duel_Hurt (p, e, damage * (1 - .7f*dist/150));
	}
	Duel_HideShot (e);
}

static edict_t *Duel_Prey (int n)
{
	int alive = 0;
	for (int i = 0; i < svs.maxclients; i++)
		alive += Titan_Player (i) != NULL;
	for (int i = 0; alive && i < svs.maxclients; i++)
	{
		edict_t *p = Titan_Player (i);
		if (p && !(n-- % alive))
			return p;
	}
	return NULL;
}

static void Duel_Launch (int i, const duel_shot_t *shot, const vec3_t muzzle)
{
	edict_t *e = giant.shots[i], *boss = giant.ent;
	const qboolean pod = shot->mode == DUEL_SWARM;
	vec3_t aim, side = {0, 0, 0};
	VectorSubtract (boss->v.oldorigin, muzzle, aim);
	VectorNormalize (aim);
	side[0] = -aim[1];
	side[1] = aim[0];
	VectorNormalize (side);
	const float a = i*2.4f, wide = pod ? .9f : .55f;
	for (int k = 0; k < 3; k++)
		e->v.velocity[k] = aim[k] + side[k]*cosf (a)*wide;
	e->v.velocity[2] += (.75f + sinf (a))*wide;
	VectorNormalize (e->v.velocity);
	VectorScale (e->v.velocity, pod ? DUEL_POD_SPEED*1.6f : DUEL_ROCKET_SPEED, e->v.velocity);
	VectorCopy (muzzle, e->v.origin);
	e->v.model = PR_SetEngineString (pod ? DUEL_THORN : DUEL_ROCKET);
	e->v.modelindex = SV_ModelIndex (pod ? DUEL_THORN : DUEL_ROCKET);
	e->v.effects = pod ? EF_BRIGHTLIGHT : EF_DIMLIGHT;
	eval_t *scale = GetEdictFieldValue (e, qcvm->extfields.scale);
	if (scale)
		scale->_float = pod ? .5f : .6f;
	e->v.weapon = shot->mode;
	e->v.ltime = qcvm->time;
	e->v.frags = boss->v.weapon;
	e->v.enemy = pod && Duel_Prey (i) ? EDICT_TO_PROG (Duel_Prey (i)) : 0;
	// Rockets fall around the marked spot, most of them near it.
	const float r = i ? 90 + 38*i : 0;
	VectorCopy (boss->v.oldorigin, e->v.oldorigin);
	e->v.oldorigin[0] += r*cosf (a);
	e->v.oldorigin[1] += r*sinf (a);
	for (int k = 0; k < 3; k++)
	{
		e->v.mins[k] = pod ? -34 : 0;
		e->v.maxs[k] = pod ? 34 : 0;
	}
	VectorSubtract (e->v.maxs, e->v.mins, e->v.size); // players' shots pass through anything without one
	e->v.solid = pod ? SOLID_BBOX : SOLID_NOT;
	e->v.takedamage = pod ? 2 : 0; // DAMAGE_AIM
	e->v.health = e->v.max_health = WEAK_HEALTH + 20;
	SV_LinkEdict (e, false);
}

static void Duel_FlyShots (float now)
{
	const float dt = (float)host_frametime;
	for (int i = 0; i < DUEL_SHOTS; i++)
	{
		edict_t *e = giant.shots[i];
		if (!e || !e->v.modelindex)
			continue;
		const qboolean pod = e->v.weapon == DUEL_SWARM;
		const float age = now - e->v.ltime;
		if (pod && e->v.health <= WEAK_HEALTH)
		{
			Con_Printf ("duel: pod shot down\n");
			Duel_Explode (e, 0);
			continue;
		}
		vec3_t want, dir, end;
		edict_t *prey = pod && e->v.enemy ? PROG_TO_EDICT (e->v.enemy) : NULL;
		if (prey && (prey->free || prey->v.health <= 0))
		{
			prey = Duel_Prey (i);
			e->v.enemy = prey ? EDICT_TO_PROG (prey) : 0;
		}
		if (age > (pod ? 9 : 4))
		{
			Duel_Explode (e, pod ? 0 : 34);
			continue;
		}
		VectorSubtract (prey ? prey->v.origin : e->v.oldorigin, e->v.origin, want);
		const float left = VectorNormalize (want);
		if (!pod && left < 40)
		{
			Duel_Explode (e, 34);
			continue;
		}
		VectorCopy (e->v.velocity, dir);
		VectorNormalize (dir);
		// Out in a fan, then round onto the target. A pod turns slowly enough to be led into a pillar.
		const float turn = age < .35f ? 0 : (pod ? 1.9f : 1.6f + 3*age)*dt;
		if (!pod || prey)
		{
			const float off = acosf (CLAMP (-1.f, DotProduct (dir, want), 1.f)), u = off > turn ? turn/off : 1;
			for (int k = 0; k < 3; k++)
				dir[k] += (want[k] - dir[k])*u;
			if (VectorNormalize (dir) < .01f)
				dir[2] = 1;
		}
		VectorScale (dir, pod ? DUEL_POD_SPEED*(age < 1 ? 1.6f-.6f*age : 1) : DUEL_ROCKET_SPEED, e->v.velocity);
		VectorMA (e->v.origin, dt, e->v.velocity, end);
		const qboolean solid = pod;
		e->v.solid = SOLID_NOT;
		trace_t tr = SV_Move (e->v.origin, vec3_origin, vec3_origin, end, MOVE_MISSILE, e);
		terrain_hit_t body;
		const vec3_t lo = {-8, -8, -8}, hi = {8, 8, 8};
		const qboolean armour = age > 1 && Solid_Trace (e->v.origin, lo, hi, end, &body, NULL); // clear of the launcher by then
		VectorCopy (tr.endpos, e->v.origin);
		const qboolean friendly = tr.ent && !strcmp (PR_GetString (tr.ent->v.classname), "duel_shot");
		if (((tr.fraction < 1 || tr.startsolid) && !friendly) || armour)
		{
			Con_DPrintf ("duel: %s broke on %s\n", pod ? "pod" : "rocket", armour ? "a mech" : tr.ent ? PR_GetString (tr.ent->v.classname) : "?");
			Duel_Explode (e, pod ? 22 : 34);
			continue;
		}
		if (friendly)
			VectorCopy (end, e->v.origin);
		if (pod && now >= giant.warning_ping)
			SV_StartParticle (e->v.origin, vec3_origin, 248, 6);
		e->v.solid = solid ? SOLID_BBOX : SOLID_NOT;
		e->v.angles[1] = atan2f (dir[1],dir[0])*180/M_PI;
		e->v.angles[0] = atan2f (dir[2],hypotf (dir[0],dir[1]))*180/M_PI;
		e->v.angles[2] = fmodf (age*270, 360);
		SV_LinkEdict (e, false);
	}
}

// Last shot entity carries the animated charge dial.
static void Duel_Focus (duel_shot_t shot, vec3_t muzzle)
{
	edict_t *e = giant.shots[countof (giant.shots)-1];
	if (!e)
		return;
	if (shot.time < 1 || shot.time >= 2.6f)
	{
		if (e->v.modelindex)
			Duel_HideShot (e);
		return;
	}
	vec3_t aim;
	VectorSubtract (giant.ent->v.oldorigin, muzzle, aim);
	VectorNormalize (aim);
	e->v.modelindex = SV_ModelIndex (DUEL_FOCUS);
	e->v.model = PR_SetEngineString (DUEL_FOCUS);
	e->v.effects = EF_BRIGHTLIGHT;
	e->v.frame = (int)((shot.time-1)*5.6f);
	e->v.angles[1] = atan2f (aim[1], aim[0])*180/M_PI;
	e->v.angles[0] = atan2f (aim[2], hypotf (aim[0],aim[1]))*180/M_PI;
	e->v.angles[2] = shot.time*135;
	VectorMA (muzzle, 148, aim, e->v.origin);
	SV_LinkEdict (e, false);
}

// The beam stops at the first wall, so a pillar is as good as distance.
static void Duel_Beam (const vec3_t muzzle, qboolean first)
{
	edict_t *boss = giant.ent;
	vec3_t dir, far;
	VectorSubtract (boss->v.oldorigin, muzzle, dir);
	VectorNormalize (dir);
	VectorMA (muzzle, 9000, dir, far);
	trace_t tr = SV_Move ((float *)muzzle, vec3_origin, vec3_origin, far, MOVE_NOMONSTERS, boss);
	for (int i = 0; i < 2; i++)
		Duel_Arc (i ? giant.santa : boss, giant.world[giant.muzzle[i]], tr.endpos, TE_LIGHTNING2);
	SV_StartParticle (tr.endpos, tr.plane.normal, 224, 40);
	if (first)
		Duel_Burst (tr.endpos, false);
	const float reach = tr.fraction*9000;
	for (int i = 0; i < svs.maxclients; i++)
	{
		edict_t *p = Titan_Player (i);
		vec3_t to, near;
		if (!p)
			continue;
		VectorSubtract (p->v.origin, muzzle, to);
		VectorMA (muzzle, CLAMP (0.f, DotProduct (to, dir), reach), dir, near);
		VectorSubtract (p->v.origin, near, to);
		if (VectorLength (to) < 85)
			Duel_Hurt (p, boss, 5);
	}
}

static void Duel_FireFX (duel_shot_t shot)
{
	edict_t *boss = giant.ent;
	vec3_t muzzle;
	VectorCopy (giant.world[giant.muzzle[shot.mode > 0 && !shot.still ? shot.mode+1 : 0]], muzzle);
	Duel_Focus (shot, muzzle);
	if (shot.mode < 0)
		return;
	const int volley = shot.mode == DUEL_SALVO ? DUEL_SHOTS : shot.mode == DUEL_SWARM ? q_min (DUEL_SHOTS, 2 + Duel_Joined ()) : 0;
	for (int i = 0; i < volley; i++)
	{
		const float at = 2.6f + (shot.mode == DUEL_SWARM ? .35f : .14f)*i;
		if (shot.time >= at && shot.time < at + .5f && !giant.shots[i]->v.modelindex && giant.shots[i]->v.frags != boss->v.weapon)
			Duel_Launch (i, &shot, muzzle);
	}
	int tick = (int)(shot.time*10);
	if (tick == boss->v.weaponframe)
		return;
	const qboolean first = boss->v.weaponframe < 26;
	boss->v.weaponframe = tick;
	if (tick < 10 || tick >= 38)
		return;
	if (tick < 26)
	{
		// A contracting corona and two rotating arcs signal the locked aim.
		for (int j = 0; j < 8; ++j)
		{
			float a = tick*.55f + j*M_PI/4, r = 125+(26-tick)*24;
			vec3_t p = {muzzle[0]+r*cosf (a), muzzle[1]+r*sinf (a), muzzle[2]+r*sinf (2*a)};
			SV_StartParticle (p, vec3_origin, shot.mode == DUEL_SALVO ? 224 : 248, 45);
			if (!(j%4))
				Duel_Arc (j ? giant.santa : boss, muzzle, p, TE_LIGHTNING1);
		}
		if (shot.mode != DUEL_SWARM && !(tick%3))
			Titan_PulseRing (boss->v.oldorigin, 248, 14);
		return;
	}
	if (first)
	{
		Con_Printf ("duel: fire %d\n", shot.mode);
		SV_StartSound (boss, NULL, 0, shot.mode == DUEL_LANCE ? "weapons/lstart.wav" : shot.mode == DUEL_SALVO ? "weapons/rocket1i.wav" : "shalrath/attack.wav", 255, 0);
	}
	if (shot.mode == DUEL_LANCE)
		Duel_Beam (muzzle, first);
	else if (first && shot.mode == DUEL_SALVO)
		Duel_Burst (muzzle, false);
}
