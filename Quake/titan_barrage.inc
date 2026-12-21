// Art preview only. All shots are SOLID_NOT. No damage, traces or targeting AI.
// boss weapon identifies the exchange, oldorigin holds the locked target,
// weaponframe the last 10 Hz FX tick. All three are saved by Quake.
#define DUEL_ROCKET "progs/titan/salvo.mdl"
#define DUEL_FOCUS "progs/titan/focus.mdl"
#define DUEL_THORN "progs/titan/thorn.mdl"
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
		e->v.classname = PR_SetEngineString ("duel_preview");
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
} duel_shot_t;

// There is room for a six-second attack after recoil. No change to timers.
static duel_shot_t Duel_AimFrame (float now, int stage, int turns, int *frame)
{
	edict_t *boss = giant.ent;
	duel_shot_t shot = {-1, 0};
	int cycle = turns;
	float t = now - boss->v.ltime;
	// Keep the arm and back targets still for the entire exposure.
	if (stage == DUEL_OPEN && boss->v.armorvalue == 0)
		t += 7.35f;
	else if (stage == DUEL_STALL || stage == DUEL_CALL)
	{
		cycle += (int)(t/6.5f);
		t = fmodf (t, 6.5f);
	}
	else
		return shot;
	if (t < 0 || t >= 6)
		return shot;
	const int tag = (stage == DUEL_STALL || stage == DUEL_CALL ? -1 : 1)*(cycle+1);
	if (boss->v.weapon != tag)
	{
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

// Nonphysical fan paths. Replace here with live missile launches later.
// Snapshot the muzzle at launch so recoil cannot pull the shot backwards.
static void Duel_PreviewVolley (duel_shot_t shot, vec3_t muzzle)
{
	const qboolean pod = shot.mode == DUEL_SWARM;
	const char *model = pod ? DUEL_THORN : DUEL_ROCKET;
	vec3_t axis, side;
	VectorSubtract (giant.ent->v.oldorigin, giant.ent->v.origin, axis);
	axis[2] = 0;
	VectorNormalize (axis);
	side[0] = -axis[1];
	side[1] = axis[0];
	side[2] = 0;
	for (int i = 0; i < countof (giant.shots)-1; ++i)
	{
		edict_t *e = giant.shots[i];
		if (!e)
			continue;
		const float u = (shot.time - 2.6f - .14f*i)/(pod ? 1.95f : 1.3f);
		if (shot.mode <= DUEL_LANCE || u < 0 || u >= 1)
		{
			if (e->v.modelindex)
			{
				e->v.modelindex = 0;
				e->v.model = 0;
				e->v.effects = 0;
				SV_LinkEdict (e, false);
			}
			continue;
		}
		if (!e->v.modelindex)
		{
			VectorCopy (muzzle, e->v.oldorigin);
			e->v.modelindex = SV_ModelIndex (model);
			e->v.model = PR_SetEngineString (model);
			e->v.effects = EF_BRIGHTLIGHT;
		}
		const float phase = i*2.4f + (pod ? 2.8f*u : 0);
		const float arc = sinf (u*M_PI)*(pod ? 950 : 520);
		vec3_t travel;
		VectorSubtract (giant.ent->v.oldorigin, e->v.oldorigin, travel);
		VectorMA (e->v.oldorigin, u, travel, e->v.origin);
		VectorMA (e->v.origin, cosf (phase)*arc, side, e->v.origin);
		e->v.origin[2] += arc*(.65f + sinf (phase));
		e->v.angles[1] = atan2f (travel[1],travel[0])*180/M_PI;
		e->v.angles[0] = atan2f (travel[2],hypotf (travel[0], travel[1]))*180/M_PI;
		e->v.angles[2] = u*540;
		SV_LinkEdict (e, false);
	}
}

// Last preview entity carries the animated charge dial.
static void Duel_Focus (duel_shot_t shot, vec3_t muzzle)
{
	edict_t *e = giant.shots[countof (giant.shots)-1];
	if (!e)
		return;
	if (shot.time < 1 || shot.time >= 2.6f)
	{
		if (e->v.modelindex)
		{
			e->v.modelindex = 0;
			e->v.model = 0;
			e->v.effects = 0;
			SV_LinkEdict (e, false);
		}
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

static void Duel_FireFX (duel_shot_t shot)
{
	edict_t *boss = giant.ent;
	vec3_t muzzle;
	VectorCopy (giant.world[giant.muzzle[shot.mode > 0 ? shot.mode+1 : 0]], muzzle);
	Duel_Focus (shot, muzzle);
	Duel_PreviewVolley (shot, muzzle);
	int tick = (int)(shot.time*10);
	if (shot.mode < 0 || tick == boss->v.weaponframe)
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
		if (!(tick%3))
			Titan_PulseRing (boss->v.oldorigin, 248, 14);
		return;
	}
	if (first)
	{
		Con_Printf ("duel: visual fire %d\n", shot.mode);
		SV_StartSound (boss, NULL, 0, shot.mode == DUEL_LANCE ? "weapons/lstart.wav" : shot.mode == DUEL_SALVO ? "weapons/rocket1i.wav" : "shalrath/attack.wav", 255, 0);
	}
	if (shot.mode == DUEL_LANCE)
	{
		for (int i = 0; i < 2; i++)
			Duel_Arc (i ? giant.santa : boss, giant.world[giant.muzzle[i]], boss->v.oldorigin, TE_LIGHTNING2);
	}
	else if (first && shot.mode == DUEL_SALVO)
		Duel_Burst (muzzle, false);
}
