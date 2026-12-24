// Cinematic staging for giant_duel. Everything is carried by ordinary
// brush, sprite and alias edicts. No moving collision during the collapse.
// The credit cards are progs/titan/roll0.spr, roll1.spr and so on, as many as there are, one per line of
// tools/giant/credits.txt. The whole descent is timed from their number.
static char cards[DUEL_MAX_CARDS][32];
#define DUEL_CARD_FIRST 5.f	// seconds into the fall: the first card
#define DUEL_CARD_EVERY 4.f	// seconds from one card to the next
#define DUEL_CARD_RISE	280 // units a second
#define DUEL_MIST "progs/titan/mist.spr"
#define DUEL_DUSK "progs/titan/dusk.spr" // the same cloud in cave light
#define DUEL_WIND "progs/titan/wind.spr"
#define DUEL_LEAD 6.5f	// from the last beacon to the hatch breaking
#define DUEL_SHAFT 3960		// how far up the shaft Santa starts, his feet just above the hatch
// Seconds into the fall: the cloud deck once the last card but one is by, what is under it, and the last card.
#define DUEL_BREAK (DUEL_CARD_FIRST + DUEL_CARD_EVERY * q_max (0, giant.cards - 2) + 6.5f)
#define DUEL_REVEAL (DUEL_BREAK + 1.5f)
#define DUEL_LAST (DUEL_REVEAL + 2.4f)

/*
The credits fall past rock towards a cloud sea; under it is the inner continent. Each client gets both skies
once while it can afford the load, then the second one inside the white of the cloud.
*/
static void Duel_Sky (float air)
{
	const int want = air >= DUEL_REVEAL ? 2 : 1;
	float haze = 0;
	if (air >= DUEL_BREAK && air < DUEL_REVEAL + 2.6f)
		haze = air < DUEL_REVEAL ? (air - DUEL_BREAK) / 1.1f : 1 - (air - DUEL_REVEAL - .4f) / 2.2f;
	haze = CLAMP (0.f, haze, 1.f);
	const qboolean shift = haze != giant.sky_haze && (haze <= 0 || haze >= 1 || fabsf (haze - giant.sky_haze) > .07f);
	for (int i = 0; i < svs.maxclients; i++)
	{
		client_t *cl = &svs.clients[i];
		if (!cl->active || !cl->spawned)
		{
			giant.sky_sent[i] = 0;
			continue;
		}
		if (giant.sky_sent[i] != want)
		{
			if (!giant.sky_sent[i])
			{
				if (!Titan_Message (i, svc_skybox, "inners"))
					continue;
				if (want == 1 && !Titan_Message (i, svc_skybox, "cavern"))
					continue;
			}
			else if (!Titan_Message (i, svc_skybox, want == 2 ? "inners" : "cavern"))
				continue;
			giant.sky_sent[i] = want;
		}
		if (!shift || cl->message.maxsize - cl->message.cursize < 40)
			continue;
		Titan_Message (i, svc_stufftext, va ("skyfog %.2f\n", haze));
		MSG_WriteByte (&cl->message, svc_fog);
		MSG_WriteByte (&cl->message, (int)(255 * haze * haze));
		MSG_WriteByte (&cl->message, 176);
		MSG_WriteByte (&cl->message, 194);
		MSG_WriteByte (&cl->message, 224);
		MSG_WriteShort (&cl->message, 10);
	}
	if (shift)
	{
		if (!giant.sky_haze)
			Con_Printf ("duel: cloud break\n");
		giant.sky_haze = haze;
	}
}

static void Duel_Scenery (void)
{
	for (giant.cards = 0; giant.cards < DUEL_MAX_CARDS; giant.cards++)
	{
		q_snprintf (cards[giant.cards], sizeof (cards[0]), "progs/titan/roll%d.spr", giant.cards);
		if (!COM_FileExists (cards[giant.cards], NULL))
			break;
		SV_Precache_Model (cards[giant.cards]);
	}
	SV_Precache_Model (DUEL_MIST);
	SV_Precache_Model (DUEL_DUSK);
	SV_Precache_Model (DUEL_WIND);
	SV_Precache_Sound ("weapons/r_exp3.wav");
	int pieces = 0;
	for (int i = svs.maxclients+1; i < qcvm->num_edicts; i++)
	{
		edict_t *e = EDICT_NUM (i);
		if (e->free || e->v.solid != SOLID_BSP)
			continue;
		const char *tag = PR_GetString (e->v.targetname);
		if (!strncmp (tag,"lid",3) || !strncmp (tag,"plate",5) || !strncmp (tag,"ring",4))
			pieces++;
	}
	if (pieces < 40)
		Host_Error ("Duel needs the breakaway arena. Run tests/play-duel.sh");
	giant.ent->v.frags = DUEL_CALL;
	giant.santa->v.modelindex = 0;
}

static void Duel_Summon (void)
{
	if (!SV_Giant_Active () || !giant.duel || giant.ent->v.frags != DUEL_CALL)
		return;
	giant.ent->v.frags = DUEL_DROP;
	giant.ent->v.ltime = qcvm->time;
	giant.ent->v.weapon = 0;
	Duel_ClearShots ();
	Rig_Cue ("Santa is on his way.\nGet clear of the hatch!");
	SV_StartSound (giant.ent, NULL, 0, "titan/charge.wav", 255, 0);
}

static void Duel_PoseSanta (int pose, float duration)
{
	edict_t *s = giant.santa;
	if (s->v.frame == pose)
		return;
	s->oldframe = s->v.frame;
	s->oldthinktime = qcvm->time;
	s->v.frame = pose;
	s->v.nextthink = qcvm->time + duration;
}

// The map's func_walls have world-space vertices. Translate without rotation
// until the panels clear the scene. Only the hatch opens before victory.
static void Duel_Panels (float t, qboolean roof)
{
	for (int i = svs.maxclients+1; i < qcvm->num_edicts; i++)
	{
		edict_t *e = EDICT_NUM (i);
		if (e->free || !e->v.modelindex || strcmp (PR_GetString (e->v.classname),"func_wall"))
			continue;
		const char *tag = PR_GetString (e->v.targetname);
		qboolean plate = !strncmp (tag,"plate",5);
		if (roof ? strncmp (tag,"lid",3) : (!plate && strncmp (tag,"ring",4)))
			continue;
		int n = atoi (tag+(roof ? 3 : plate ? 5 : 4));
		float u = q_max (0.f,t-.054f*((n*7)%5));
		if (!roof && !plate && n >= 40)
			u = q_max (0.f, t-.3f); // the last pieces built hang from chains: they go after the walls
		e->v.solid = SOLID_NOT;
		e->v.movetype = MOVETYPE_NONE;
		if (roof)
		{
			e->v.origin[0] = (n%3-1)*880*u;
			e->v.origin[1] = (n<3 ? -1 : 1)*1750*u;
			e->v.origin[2] = -1150*u*u;
		}
		else
		{
			e->v.origin[0] = (plate ? n%4-1.5f : cosf (n))*550*u;
			e->v.origin[1] = (plate ? n/4-1 : sinf (n))*730*u;
			e->v.origin[2] = q_min (3970.f, (plate ? 1350+130*(n%4) : 2400)*u*u);
		}
		if (u > (roof ? 1.15f : 1.8f))
			e->v.modelindex = 0;
		SV_LinkEdict (e, false);
	}
}

static void Duel_Entrance (float now)
{
	edict_t *boss = giant.ent, *s = giant.santa;
	float t = now-boss->v.ltime;
	// Allow one full ranged tell in the auto-summon preview.
	if (boss->v.frags == DUEL_CALL)
	{
		if (t >= (duel_wait_beacons.value ? 120 : 6.2f) || Duel_Beacons () == DUEL_BEACONS)
			Duel_Summon ();
		return;
	}
	if (t < DUEL_LEAD)
	{
		// He digs down to the hatch: each jolt shakes more off the roof than the last.
		if (now >= giant.next_pad_fx)
		{
			const int beat = (int)(t/.1f+.5f), every = t < 2.4f ? 12 : t < 4.8f ? 8 : 4;
			vec3_t p = {1440,0,3700};
			if (t > DUEL_LEAD-2)
				Titan_PulseRing (p, 239, 24);
			if (beat % every == 0)
			{
				for (int i = 0; i < 8; i++)
				{
					const float a = beat*1.7f+i*.785f, r = 250+(beat*37+i*211)%900;
					vec3_t q = {1440+r*cosf (a), r*sinf (a), 3790};
					if (i < 3+t)
						Duel_Effect (q, FX_DUST);
				}
				SV_StartSound (s, NULL, 0, beat % (2*every) ? "titan/strike.wav" : "weapons/r_exp3.wav", q_min (255, 90+(int)(28*t)), 0);
			}
			if (beat == 40)
				Rig_Cue ("Incoming! Look up!");
			giant.next_pad_fx = now+.1f;
		}
		return;
	}
	t -= DUEL_LEAD;
	if (!s->v.modelindex)
	{
		s->v.modelindex = SV_ModelIndex (DUEL_SANTA);
		for (int i = 0; i < 5; i++)
			Duel_Impact (1440+970*cosf (1.257f*i), 940*sinf (1.257f*i), 3820);
		SV_StartSound (s, NULL, 0, "weapons/r_exp3.wav", 255, 0);
		Con_Printf ("duel: hatch breached\n");
	}
	Duel_Panels (t, true);
	float u = q_min (1.f,t/1.22f);
	s->v.origin[2] = 1056 + DUEL_SHAFT*(1-u*u);
	SV_LinkEdict (s, false);
	int k = CLAMP (0, 3+(int)floorf ((t-1.22f)/.15f), 11);
	if (k >= 3 && s->v.frame < 71)
	{
		for (int i = 0; i < 7; i++)
		{
			const vec3_t foot = {1440+900*cosf (.898f*i), 1000*sinf (.898f*i), 60};
			Duel_Impact (1440+735*cosf (.898f*i), 850*sinf (.898f*i), 110);
			Duel_Effect (foot, FX_SMOKE);
		}
		SV_StartSound (s, NULL, 0, "titan/strike.wav", 255, 0);
		Con_Printf ("duel: touchdown\n");
	}
	Duel_PoseSanta (68+k, .15f);
	if (t >= 2.75f)
	{
		boss->v.frags = DUEL_READY;
		boss->v.ltime = now + 2.6f;
		boss->v.teleport_time = now + 10;
		Rig_Cue ("Santa: I'll crack the armour!\nHit the sockets after I swing.");
	}
}

static void Duel_Wind (float t)
{
	// Sent once, then driven by the same saved clock as the mechs.
	for (int i = 0; i < countof (giant.sky); i++)
	{
		edict_t *e = giant.sky[i];
		const int air = i - DUEL_MAX_CARDS; // clouds, then streaks, after the card slots
		const qboolean title = air < 0, mist = air < 17, last = i == giant.cards - 1;
		if (title && i >= giant.cards)
			continue;
		const char *model = title ? cards[i] : mist ? (t < DUEL_REVEAL ? DUEL_DUSK : DUEL_MIST) : DUEL_WIND;
		if (!e)
		{
			e = giant.sky[i] = ED_Alloc ();
			e->v.classname = PR_SetEngineString ("duel_air");
			e->v.impulse = i;
		}
		// Cards rise in front of the players. Clouds keep to the sides and the
		// far distance so they never cover a card. Streaks pass close by.
		// "To be continued" waits for the view under the clouds.
		const float start = last ? DUEL_LAST : DUEL_CARD_FIRST + DUEL_CARD_EVERY*i;
		const float z = title ? (t < start ? -1e9f : q_min (1180 + (t-start)*DUEL_CARD_RISE, last ? 1560.f : 1e9f)) :
			-3250 + fmodf (i*2171+t*(mist ? 900+i*31 : 3400+i*23),7200);
		if (z < -3250 || z > 3950)
		{
			if (e->v.modelindex)
			{
				e->v.model = 0;
				e->v.modelindex = 0;
				SV_LinkEdict (e, false);
			}
			continue;
		}
		e->v.model = PR_SetEngineString (model);
		e->v.modelindex = SV_ModelIndex (model);
		e->v.origin[2] = z;
		eval_t *scale = GetEdictFieldValue (e, qcvm->extfields.scale);
		if (title)
		{
			e->v.origin[0] = 0;
			e->v.origin[1] = -1700;
		}
		else if (mist)
		{
			const float side = i%2 ? 1 : -1;
			const qboolean far = i%3 == 0;
			e->v.origin[0] = side*(far ? 500+(i*397)%2700 : 1900+(i*271)%1300);
			e->v.origin[1] = far ? 3300 : -2100+(i*613)%3000;
			if (scale)
				scale->_float = far ? 3.5f : 1.5f+.25f*(i%4);
		}
		else
		{
			const float r = 420+(i*173)%1500;
			e->v.origin[0] = r*cosf (i*2.4f);
			e->v.origin[1] = q_max (-3900.f, -2950+r*sinf (i*2.4f));
			if (scale)
				scale->_float = 1+r/900;
		}
		SV_LinkEdict (e, false);
	}
}

// Seconds until the last credit card stands still; the hub waits for it. 0 when there is nothing to wait for.
float SV_Giant_CreditsLeft (void)
{
	if (!SV_Giant_Active () || !giant.duel || giant.ent->v.health > 0)
		return 0;
	return q_max (0.f, giant.ent->v.ltime + 3 + DUEL_LAST + 1.5f - (float)sv.qcvm.time);
}

// Won: nobody dies any more, and whoever is down gets up to see the fall. Left dead, a player would watch it from
// the floor without the cards, and alone would restart the fight with the next button.
static void Duel_Raise (void)
{
	const int self = pr_global_struct->self;
	for (int i = 0; i < svs.maxclients; i++)
		if (svs.clients[i].active && svs.clients[i].spawned)
			svs.clients[i].edict->v.takedamage = 0;
	for (int i = 0; i < svs.maxclients; i++)
	{
		edict_t *p = svs.clients[i].edict;
		if (!svs.clients[i].active || !svs.clients[i].spawned || (p->v.health > 0 && !p->v.deadflag))
			continue;
		pr_global_struct->time = qcvm->time;
		pr_global_struct->self = EDICT_TO_PROG (p);
		PR_ExecuteProgram (pr_global_struct->SetNewParms);
		pr_global_struct->self = EDICT_TO_PROG (p);
		PR_ExecuteProgram (pr_global_struct->PutClientInServer);
		p->v.waterlevel = 0; // the body's, see Flight_Respawn
		p->v.watertype = CONTENTS_EMPTY;
		p->v.takedamage = 0;
		Con_Printf ("duel: player %d gets up for the fall\n", i + 1);
	}
	pr_global_struct->self = self;
}

static void Duel_Freefall (float now)
{
	edict_t *boss = giant.ent, *s = giant.santa;
	float t = now-boss->v.ltime;
	Duel_Raise ();
	if (t < 3)
	{
		if (now >= giant.next_pad_fx)
		{
			// Chain blasts climb the Titan, closer together until the floor goes.
			const int blasts = 1+(int)t;
			for (int i = 0; i < blasts; i++)
				Duel_Impact (-1400+700*cosf (t*14+i*2.1f), 800*sinf (t*8+i*2.1f), 300+fmodf (t*900+i*1100,2900));
			giant.next_pad_fx = now + .26f-.05f*t;
		}
		return;
	}
	if (boss->v.frags != DUEL_AIR)
	{
		boss->v.frags = DUEL_AIR;
		SV_StartSound (boss, NULL, 0, "weapons/r_exp3.wav", 255, 0);
		// One column through the Titan and two rings where the floor parts.
		for (int i = 0; i < 6; i++)
			Duel_Impact (-1440, 0, 200+i*560);
		for (int i = 0; i < 16; i++)
		{
			const float r = i%2 ? 2300 : 1150;
			Duel_Impact (r*cosf (i*.393f), r*sinf (i*.393f), i%2 ? 700 : 250);
		}
		for (int i = 0; i < 3; i++)
		{
			vec3_t p = {boss->v.origin[0], boss->v.origin[1], 700+i*900};
			Duel_Burst (p, true);
		}
		for (int i = svs.maxclients+1; i < qcvm->num_edicts; i++)
		{
			edict_t *e = EDICT_NUM (i);
			if (!e->free && !strncmp (PR_GetString (e->v.classname),"item_",5))
				ED_Free (e);
		}
		for (int i = 0; i < DUEL_BEACONS; i++)
			Duel_Show (giant.beacon[i], NULL);
		for (int i = 0; i < DUEL_ITEMS; i++)
			Duel_Show (giant.item[i], NULL);
		Con_Printf ("duel: floor rupture\n");
	}
	t -= 3;
	if (t < 2.5f)
		Duel_Panels (t, false);
	for (int i = 0; i < svs.maxclients; i++)
	{
		edict_t *p = Titan_Player (i);
		if (!p)
			continue;
		if (p->v.movetype != MOVETYPE_FLY)
		{
			p->v.movetype = MOVETYPE_FLY;
			p->v.takedamage = 0;
			p->v.weaponmodel = 0;
			p->v.items = (int)p->v.items & ~(IT_QUAD | IT_INVULNERABILITY); // no tint over the credits
			Duel_SetField (p, "super_damage_finished", 0);
			Duel_SetField (p, "invincible_finished", 0);
			p->v.flags = ((int)p->v.flags & ~FL_ONGROUND) | FL_FLY;
			VectorCopy (vec3_origin, p->v.velocity);
			p->v.origin[0] = (i%2 ? -1 : 1)*((i+1)/2)*95;
			p->v.origin[1] = -2950;
			p->v.origin[2] = 1650;
			p->v.angles[0] = 12;
			p->v.angles[1] = 90;
			p->v.angles[2] = 0;
			VectorCopy (p->v.angles,p->v.v_angle);
			p->v.fixangle = 1;
			SV_LinkEdict (p, false);
		}
	}
	const int key = (int)(t*4)%8;
	if (giant.frame != 171+key)
		Giant_StartFrame (171+key);
	Duel_PoseSanta (80+key, .25f);
	// Both bodies turn about their middles, not the model origins: the Titan's
	// is at its feet. Santa skydives and the beaten Titan tumbles.
	const float blend = CLAMP (0.f,t/2,1.f);
	const float yaw = boss->v.ideal_yaw*20*(1-blend);
	for (int i = 0; i < 2; i++)
	{
		edict_t *e = i ? s : boss;
		const float sign = i ? 1 : -1, middle = i ? 450 : 1577;
		const float base = i ? 1056 : giant.floor_z-giant.foot;
		const vec3_t from = {sign*1440*cosf (yaw*M_PI/180), sign*1440*sinf (yaw*M_PI/180), base+middle};
		const vec3_t to = {sign*(1750+150*sinf (.65f*t+i)), 900+260*cosf (.42f*t+2*i), 950+330*sinf (.86f*t+i*3)};
		e->v.angles[0] = blend*(i ? -21+9*cosf (.57f*t) : -13*t);
		e->v.angles[1] = yaw + (i ? 180 : 0) + blend*(i ? 36+19*sinf (t*.71f) : -50-20*sinf (.3f*t));
		e->v.angles[2] = blend*(i ? 17+10*cosf (t) : 24*sinf (.78f*t));
		const float p = e->v.angles[0]*M_PI/180, y = e->v.angles[1]*M_PI/180, r = e->v.angles[2]*M_PI/180;
		// The model's up axis, with alias pitch
		const vec3_t up = {-cosf (y)*sinf (p)*cosf (r)+sinf (y)*sinf (r), -sinf (y)*sinf (p)*cosf (r)-cosf (y)*sinf (r), cosf (p)*cosf (r)};
		for (int k = 0; k < 3; k++)
			e->v.origin[k] = from[k]+(to[k]-from[k])*blend-middle*up[k];
		SV_LinkEdict (e, false);
	}
	Duel_Wind (t);
}
