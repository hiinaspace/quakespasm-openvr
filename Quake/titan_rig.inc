// One-shot BSP encounter study. Keep the durable state on the Titan edict
// so a restored map needs only to find the boss and its non-solid palm marker.
// frags = stage, armorvalue = drill integrity, ltime = next pose deadline,
// teleport_time = wave deadline, ideal_yaw = seconds of winching left.
enum { RIG_WAIT, RIG_OPEN, RIG_SEATED, RIG_TOW, RIG_FALL };
static const vec3_t rig_pad = {1376, -704, 520};
static const vec3_t rig_winch = RIG_RECEIVER;

static void Rig_Init (void)
{
	giant.ent->v.armorvalue = 100;
	giant.palm = ED_Alloc ();
	giant.palm->v.classname = PR_SetEngineString ("rig_palm");
	giant.palm->v.model = PR_SetEngineString (TITAN_LOCK);
	giant.palm->v.modelindex = SV_ModelIndex (TITAN_LOCK);
	giant.palm->v.solid = SOLID_NOT;
	// Keep the marker linked when the camera looks up from the gantry.
	for (int i = 0; i < 3; ++i)
	{
		giant.palm->v.mins[i] = -64;
		giant.palm->v.maxs[i] = 64;
	}
	SV_Director_RigRaid (0); // warm up the progs while precaching is legal
	Con_Printf ("rig: ready, fixed arena, 3200 units\n");
}

static void Rig_Cue (const char *msg)
{
	Con_Printf ("rig: %s\n", msg);
	for (int i = 0; i < svs.maxclients; ++i)
		if (Titan_Player (i))
			Titan_Message (i, svc_centerprint, msg);
}

void SV_Giant_RigHook (edict_t *player, const float *anchor, qboolean on_giant)
{
	if (!giant.rig || !SV_Giant_Active () || !giant.palm || player->v.health <= 0)
		return;
	edict_t *boss = giant.ent;
	vec3_t d;
	if (on_giant && boss->v.frags == RIG_OPEN)
	{
		VectorSubtract (anchor, giant.palm->v.origin, d);
		if (VectorLength (d) > 192)
			return;
		VectorAdd (player->v.origin, player->v.view_ofs, d);
		VectorSubtract (d, anchor, d);
		const vec3_t offset = RIG_RIDER_OFFSET;
		VectorSubtract (d, offset, d);
		if (VectorLength (d) > 128)
			return;
		Con_Printf ("rig: rider %d seated\n", NUM_FOR_EDICT (player));
		boss->v.frags = RIG_SEATED;
		boss->v.ltime = qcvm->time + 9;
		SV_StartSound (player, NULL, 0, "weapons/lock4.wav", 255, 1.f);
		Rig_Cue ("Hand caught! Aim at red winch.\nRelease and fire again.");
	}
	else if (!on_giant && boss->v.frags == RIG_SEATED &&
			 anchor[0] >= 927 && anchor[0] <= 1225 && anchor[1] >= -817 && anchor[1] <= -575 &&
			 anchor[2] >= 584 && anchor[2] <= 865)
	{
		Con_Printf ("rig: operator %d attached\n", NUM_FOR_EDICT (player));
		boss->v.frags = RIG_TOW;
		boss->v.ideal_yaw = 16;
		boss->v.ltime = qcvm->time + 1;
		boss->v.teleport_time = qcvm->time + 2;
		SV_StartSound (player, NULL, 0, "misc/r_tele1.wav", 255, 1.f);
		Rig_Cue ("Santa has the line! Guard the drill.\nStand on green to repair.");
	}
}

static qboolean Rig_Objective (obj_snapshot_t *o)
{
	const edict_t *boss = giant.ent;
	const int stage = (int)boss->v.frags;
	o->kind = OBJ_KIND_TITAN;
	o->phase = OBJ_PHASE_TITAN_RELAY;
	if (stage == RIG_FALL)
	{
		o->phase = OBJ_PHASE_TITAN_FALLEN;
		q_strlcpy (o->action, "Titan down! Restart to try again", sizeof (o->action));
		return true;
	}
	obj_target_t *t = &o->targets[o->num_targets++];
	t->type = OBJ_TARGET_RELAY;
	if (stage == RIG_TOW)
	{
		t->type = OBJ_TARGET_DRILL;
		VectorCopy (rig_pad, t->pos);
		o->timer = (int)ceilf (boss->v.ideal_yaw);
		q_snprintf (o->action, sizeof (o->action), "%s %ds  Drill %d%%  Green = repair",
					boss->v.armorvalue > 0 ? "Tow" : "STALLED", o->timer, (int)boss->v.armorvalue);
	}
	else
	{
		if (stage == RIG_SEATED)
		{
			t->type = OBJ_TARGET_LIFT;
			VectorCopy (rig_winch, t->pos);
		}
		else
			VectorCopy (giant.palm->v.origin, t->pos);
		q_snprintf (o->action, sizeof (o->action), "%s | Drill %d%%",
					stage == RIG_SEATED ? "Hook striped winch" : stage == RIG_OPEN ? "9 + hold fire on palm" : "Watch the hand",
					(int)boss->v.armorvalue);
	}
	return true;
}

static void Rig_Frame (void)
{
	edict_t *boss = giant.ent;
	const float now = qcvm->time, dt = host_frametime;
	int players = 0, guards = 0;
	for (int i = 0; i < svs.maxclients; ++i)
	{
		edict_t *p = Titan_Player (i);
		if (!p)
			continue;
		++players;
		p->v.items = (int)p->v.items | IT_SUPER_SHOTGUN;
		p->v.ammo_shells = q_max (p->v.ammo_shells, 24);
		vec3_t d;
		VectorSubtract (p->v.origin, rig_pad, d);
		if (((int)p->v.flags & FL_ONGROUND) && fabsf (d[0]) <= 128 && fabsf (d[1]) <= 128 && fabsf (d[2]) < 48)
			++guards;
	}
	if (!players)
		return;
	if (!boss->v.ltime)
	{
		boss->v.ltime = now + 2;
		boss->v.teleport_time = now + (players == 1 ? 19 : 7);
		Rig_Cue ("Santa: Hook its palm when it opens!\n9 grapple   3 shotgun");
	}
	int stage = (int)boss->v.frags;
	if (stage < RIG_FALL)
	{
		if (now >= boss->v.teleport_time)
		{
			SV_Director_RigRaid (players);
			boss->v.teleport_time = now + (players == 1 ? 14 : 10);
		}
		int raiders = 0;
		for (int i = svs.maxclients+1; i < qcvm->num_edicts; ++i)
		{
			edict_t *m = EDICT_NUM (i);
			if (m->free || m->v.health <= 0 || !((int)m->v.flags & FL_MONSTER))
				continue;
			vec3_t d;
			VectorSubtract (m->v.origin, rig_pad, d);
			if (VectorLength (d) < 430)
				++raiders;
		}
		const float hp = boss->v.armorvalue;
		boss->v.armorvalue = CLAMP (0.f, hp + dt * ((guards ? 26 : 0) - 6 * q_min (raiders, 3)), 100.f);
		if (hp < 50 && boss->v.armorvalue >= 50)
			Con_Printf ("rig: drill repaired to half\n");
		if (hp > 0 && !boss->v.armorvalue)
			Rig_Cue ("Drill stalled! Stand on green.");
		if (stage == RIG_TOW && boss->v.armorvalue > 0)
		{
			boss->v.ideal_yaw -= dt;
			if (boss->v.ideal_yaw <= 0)
			{
				stage = RIG_FALL;
				boss->v.health = -1;
				boss->v.ltime = now;
				SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
				Rig_Cue ("Santa: Timber!\nTitan down.");
				// The standalone test ends here. Despawn remaining raiders so
				// they cannot kill the player during the collapse.
				for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
				{
					edict_t *m = EDICT_NUM (i);
					if (!m->free && m->v.health > 0 && !strcmp (PR_GetString (m->v.classname), "monster_knight"))
						ED_Free (m);
				}
			}
		}
		if (stage < RIG_FALL && now >= boss->v.ltime)
		{
			if (stage == RIG_WAIT)
			{
				stage = RIG_OPEN;
				boss->v.ltime = now + 8;
				SV_StartSound (boss, NULL, 0, "titan/charge.wav", 255, 0);
			}
			else
			{
				// A missed catch or a slow return damages the drill. A seated
				// line stays seated, even if the original rider dies.
				if (stage == RIG_OPEN)
					stage = RIG_WAIT;
				boss->v.armorvalue = q_max (0.f, boss->v.armorvalue - (stage == RIG_TOW ? 24 : 23));
				boss->v.ltime = now + (stage == RIG_WAIT ? 3 : 9);
				SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
				Titan_PulseRing (rig_pad, 225, 12);
				if (!boss->v.armorvalue)
					Rig_Cue ("Drill stalled! Stand on green.");
			}
		}
		boss->v.frags = stage;
	}
	int frame = giant.titan_frames[1];
	if (stage == RIG_FALL)
		frame = giant.titan_frames[3] + CLAMP (0, (int)((now-boss->v.ltime)/.45f), 3);
	else if (stage == RIG_WAIT)
		frame = boss->v.ltime-now > 2 ? giant.titan_frames[2] : giant.titan_frames[0];
	else if (stage == RIG_SEATED)
		frame += 1;
	else if (stage == RIG_TOW)
		frame = giant.titan_frames[2] + (boss->v.ltime-now > 7 ? 1 : 2);
	if (frame != giant.frame)
		Giant_StartFrame (frame);
	giant.world_time = -1;
	Giant_UpdateWorld ();
	SV_LinkEdict (boss, false);
	// Face 143 is on the inside of the hand of the bundled IDPO mesh.
	const giant_attach_t hand = {143, 1.f/3, 1.f/3, 0};
	edict_t *palm = giant.palm;
	SV_Giant_AttachPoint (&hand, palm->v.origin);
	palm->v.modelindex = stage == RIG_WAIT || stage == RIG_FALL ? 0 : SV_ModelIndex (TITAN_LOCK);
	palm->v.skin = stage == RIG_TOW;
	palm->v.effects = stage == RIG_OPEN ? EF_BRIGHTLIGHT : 0;
	SV_LinkEdict (palm, false);
	if (now >= giant.warning_ping && stage < RIG_FALL)
	{
		giant.warning_ping = now + .2;
		if (stage == RIG_SEATED || stage == RIG_OPEN)
			Titan_PulseRing (stage == RIG_SEATED ? rig_winch : palm->v.origin, 224, 5);
		if (boss->v.armorvalue < 60)
			Titan_PulseRing (rig_pad, 111, 5);
	}
}
