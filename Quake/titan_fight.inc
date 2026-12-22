// What the players do in giant_duel besides shooting sockets: light the beacons, repair Santa where he is
// damaged, and take pickups off the mechs. Everything lives in edict fields, so a save carries it.
static cvar_t duel_health = {"duel_health", "0.8", CVAR_NONE};			 // the Titan's sockets, times this
static cvar_t duel_player_scale = {"duel_player_scale", "0.65", CVAR_NONE}; // and this much more for each player past the first
static cvar_t duel_enemies = {"duel_enemies", "1", CVAR_NONE};			 // how many monsters the director keeps up, times this
static cvar_t duel_open = {"duel_open", "0", CVAR_NONE};					 // seconds the sockets stay open; 0: 18 alone, 14 for two, 11 for more
static cvar_t duel_grapple_pull = {"duel_grapple_pull", "1.35", CVAR_NONE};
static cvar_t duel_grapple_reach = {"duel_grapple_reach", "1.5", CVAR_NONE};

#define DUEL_STAR_OFF "progs/titan/star_off.spr"
#define DUEL_STAR_ON  "progs/titan/star_on.spr"
#define DUEL_CROSS	  "progs/titan/repair.spr"
#define DUEL_REPAIR_TIME  1.6f
#define DUEL_REPAIR_REACH 230.f

// Santa's rest pose: where he breaks, and which way out of the body the cross floats.
static const struct
{
	const char *name;
	vec3_t		at, out;
} duel_sites[] = {
	{"left shoulder", {18, 710, 1347}, {0, 90, 40}},
	{"chainsaw", {1544, -1307, -391}, {0, 0, 110}},
	{"right shoulder", {18, -700, 1347}, {0, -90, 40}},
	{"boiler", {-662, 240, 1495}, {-100, 0, 30}},
};

enum { ITEM_HEALTH, ITEM_ROCKETS, ITEM_CELLS, ITEM_NAILS, ITEM_ARMOR, ITEM_MEGA, ITEM_QUAD, ITEM_PENT };
static const struct
{
	const char *model, *sound;
	float		again; // seconds until it is back
	float		corner; // brush models have their origin in a corner
} duel_kinds[] = {
	{"maps/b_bh25.bsp", "items/health1.wav", 20, 16}, {"maps/b_rock1.bsp", "weapons/lock4.wav", 12, 16},
	{"maps/b_batt1.bsp", "weapons/lock4.wav", 12, 16}, {"maps/b_nail1.bsp", "weapons/lock4.wav", 12, 16},
	{"progs/armor.mdl", "items/armor1.wav", 45, 0},	   {"maps/b_bh100.bsp", "items/r_item2.wav", 50, 16},
	{"progs/quaddama.mdl", "items/damage.wav", 40, 0}, {"progs/invulner.mdl", "items/protect.wav", 1e9f, 0},
};
// Twenty supply points on the ledges, one mega on the hanging platform, then the ones that ride the mechs.
#define DUEL_SUPPLIES 20
#define DUEL_MEGA	  20
#define DUEL_QUAD	  21
#define DUEL_PENT	  22
static const int duel_stock[DUEL_SUPPLIES] = {
	ITEM_HEALTH, ITEM_ROCKETS, ITEM_NAILS, ITEM_HEALTH, ITEM_CELLS, ITEM_ARMOR, ITEM_ROCKETS, ITEM_HEALTH, ITEM_CELLS, ITEM_ROCKETS,
	ITEM_ROCKETS, ITEM_CELLS, ITEM_NAILS, ITEM_ROCKETS, ITEM_HEALTH, ITEM_ROCKETS, ITEM_NAILS, ITEM_CELLS, ITEM_ROCKETS, ITEM_CELLS};

static edict_t *Duel_Marker (const char *tag)
{
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; i++)
	{
		edict_t *e = EDICT_NUM (i);
		if (!e->free && !strcmp (PR_GetString (e->v.targetname), tag))
			return e;
	}
	Host_Error ("Duel arena has no %s. Run tests/play-duel.sh", tag);
	return NULL;
}

static void Duel_Show (edict_t *e, const char *model)
{
	e->v.model = model ? PR_SetEngineString (model) : 0;
	e->v.modelindex = model ? SV_ModelIndex (model) : 0;
	SV_LinkEdict (e, false);
}

// Santa's vertices now, blended as the client blends him.
static void Duel_SantaWorld (void)
{
	giant_mesh_t *m = &giant.santa_mesh;
	const edict_t *s = giant.santa;
	if (!s || !m->numverts || m->world_time == qcvm->time)
		return;
	m->world_time = qcvm->time;
	const int	to = CLAMP (0, (int)s->v.frame, m->numframes - 1), from = CLAMP (0, (int)s->oldframe, m->numframes - 1);
	const float span = s->v.nextthink - s->oldthinktime;
	const float blend = span > .01f ? CLAMP (0.f, (float)(qcvm->time - s->oldthinktime) / span, 1.f) : 1.f;
	const float yaw = s->v.angles[1] * M_PI / 180, c = cosf (yaw), d = sinf (yaw);
	for (int v = 0; v < m->numverts; ++v)
	{
		vec3_t a, b;
		Mesh_PoseVert (m, from, v, a);
		Mesh_PoseVert (m, to, v, b);
		for (int k = 0; k < 3; ++k)
			a[k] += (b[k] - a[k]) * blend;
		m->world[v][0] = s->v.origin[0] + a[0] * c - a[1] * d;
		m->world[v][1] = s->v.origin[1] + a[0] * d + a[1] * c;
		m->world[v][2] = s->v.origin[2] + a[2];
	}
}

static void Duel_InitFight (void)
{
	// The loader fills giant.mesh: borrow it for Santa.
	const giant_mesh_t titan = giant.mesh;
	memset (&giant.mesh, 0, sizeof (giant.mesh));
	if (!Giant_LoadModel (DUEL_SANTA))
		Host_Error ("Duel cannot read Santa. Run tests/play-duel.sh");
	giant.santa_mesh = giant.mesh;
	giant.santa_mesh.world_time = -1;
	giant.mesh = titan;

	SV_Precache_Model (DUEL_CROSS);
	SV_Precache_Model (DUEL_STAR_OFF);
	SV_Precache_Model (DUEL_STAR_ON);
	SV_Precache_Sound ("misc/r_tele1.wav");
	SV_Precache_Sound ("misc/talk.wav");
	SV_Precache_Sound ("weapons/ric1.wav");
	SV_Precache_Sound ("items/itembk2.wav");
	for (int i = 0; i < countof (duel_kinds); i++)
	{
		SV_Precache_Model (duel_kinds[i].model);
		SV_Precache_Sound (duel_kinds[i].sound);
	}
	// the power-ups' own sounds: no map entity here precaches them
	SV_Precache_Sound ("items/protect2.wav");
	SV_Precache_Sound ("items/protect3.wav");
	SV_Precache_Sound ("items/damage2.wav");
	SV_Precache_Sound ("items/damage3.wav");
	for (int i = 0; i < countof (giant.repair); i++)
	{
		giant.repair_vert[i] = Mesh_ClosestVertex (&giant.santa_mesh, 0, duel_sites[i].at);
		edict_t *e = giant.repair[i] = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_repair");
		e->v.impulse = i;
	}
	for (int i = 0; i < DUEL_BEACONS; i++)
	{
		const edict_t *at = Duel_Marker (va ("beacon%d", i));
		edict_t *e = giant.beacon[i] = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_beacon");
		e->v.impulse = i;
		VectorCopy (at->v.origin, e->v.origin);
		eval_t *scale = GetEdictFieldValue (e, qcvm->extfields.scale);
		if (scale)
			scale->_float = .6f;
		Duel_Show (e, DUEL_STAR_OFF);
	}
	for (int i = 0; i < DUEL_ITEMS; i++)
	{
		edict_t *e = giant.item[i] = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_item");
		e->v.impulse = i;
		e->v.weapon = i < DUEL_SUPPLIES ? duel_stock[i] : i == DUEL_MEGA ? ITEM_MEGA : i == DUEL_QUAD ? ITEM_QUAD : ITEM_PENT;
		if (i > DUEL_MEGA)
			continue;
		const edict_t *at = Duel_Marker (i < DUEL_SUPPLIES ? va ("supply%d", i) : "mega");
		VectorCopy (at->v.origin, e->v.origin);
		Duel_Show (e, duel_kinds[(int)e->v.weapon].model);
	}
	const vec3_t perches[] = {{220, -830, 2230}, {220, 830, 2230}};
	giant.item_vert[0] = Giant_ClosestVertex (giant.titan_frames[0], perches[0]);
	giant.item_vert[1] = Giant_ClosestVertex (giant.titan_frames[0], perches[1]);
	const vec3_t head = {85, -54, 2141};
	giant.item_vert[2] = Mesh_ClosestVertex (&giant.santa_mesh, 0, head);
}

/*
What the players see of the mechs. The Titan's castings are in groups with a second, orange skin for the ones to
shoot next. Santa's four breakable parts each have a wrecked twin. All of them take their pose from the two edicts
that run the fight, in the same frame, so the pieces stay together.
*/
static const char *const duel_pieces[DUEL_PIECES] = {
	"progs/titan/duel_boots.mdl", "progs/titan/duel_knees.mdl", "progs/titan/duel_fists.mdl", "progs/titan/duel_arms.mdl", "progs/titan/duel_core.mdl",
	"progs/titan/santa_body.mdl", "progs/titan/santa_part0.mdl", "progs/titan/santa_part1.mdl", "progs/titan/santa_part2.mdl", "progs/titan/santa_part3.mdl"};
static const char *const duel_wrecks[] = {
	"progs/titan/santa_wreck0.mdl", "progs/titan/santa_wreck1.mdl", "progs/titan/santa_wreck2.mdl", "progs/titan/santa_wreck3.mdl"};

static void Duel_InitPieces (void)
{
	for (int i = 0; i < countof (duel_wrecks); i++)
		SV_Precache_Model (duel_wrecks[i]);
	for (int i = 0; i < DUEL_PIECES; i++)
	{
		SV_Precache_Model (duel_pieces[i]);
		edict_t *e = giant.piece[i] = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("duel_piece");
		e->v.impulse = i;
	}
	giant.ent->v.modelindex = 0; // its pieces are drawn instead
	SV_LinkEdict (giant.ent, false);
}

static void Duel_Pieces (void)
{
	const edict_t *boss = giant.ent;
	const int stage = boss->v.frags, bank = Duel_Bank ();
	for (int i = 0; i < DUEL_PIECES; i++)
	{
		edict_t *e = giant.piece[i];
		const edict_t *from = i < 5 ? boss : giant.santa;
		const char *model = i >= 6 && giant.repair[i-6]->v.health > 0 ? duel_wrecks[i-6] : duel_pieces[i];
		// knees, arms and fists, arms, core
		const qboolean weak = (bank == 0 && i == 1) || (bank == 1 && (i == 2 || i == 3)) || (bank == 2 && i == 3) || (bank == 3 && i == 4);
		e->v.skin = weak && stage < DUEL_DOWN;
		e->v.model = PR_SetEngineString (model);
		e->v.modelindex = i < 5 || from->v.modelindex ? SV_ModelIndex (model) : 0;
		VectorCopy (from->v.origin, e->v.origin);
		VectorCopy (from->v.angles, e->v.angles);
		VectorCopy (from->v.mins, e->v.mins);
		VectorCopy (from->v.maxs, e->v.maxs);
		e->v.movetype = from->v.movetype;
		e->v.flags = from->v.flags;
		e->v.think = from->v.think;
		e->v.frame = from->v.frame;
		e->v.nextthink = from->v.nextthink;
		e->oldframe = from->oldframe;
		e->oldthinktime = from->oldthinktime;
		SV_LinkEdict (e, false);
	}
}

// Smoke, flame and shorting wires from a broken part.
static void Duel_Wreckage (int i, const vec3_t at, float now)
{
	const int beat = (int)(now*4) + i;
	vec3_t up = {0, 0, 9}, p;
	p[0] = at[0] + (COM_Rand () % 120) - 60;
	p[1] = at[1] + (COM_Rand () % 120) - 60;
	p[2] = at[2] - 20;
	Duel_Effect (p, FX_SMOKE);
	SV_StartParticle (p, up, 232, 30);
	if (beat % 3 == 0)
	{
		vec3_t q = {at[0] + (COM_Rand () % 360) - 180, at[1] + (COM_Rand () % 360) - 180, at[2] - 40 - (COM_Rand () % 160)};
		Duel_Arc (giant.repair[i], p, q, TE_LIGHTNING1);
		SV_StartParticle (q, up, 248, 24);
	}
	if (beat % 7 == 0)
		SV_StartSound (giant.repair[i], NULL, 0, "weapons/ric1.wav", 200, .4f);
}

static int Duel_Beacons (void)
{
	int lit = 0;
	for (int i = 0; i < DUEL_BEACONS; i++)
		lit += giant.beacon[i]->v.health > 0;
	return lit;
}

static int Duel_Joined (void)
{
	int n = 0;
	for (int i = 0; i < svs.maxclients; i++)
		n += svs.clients[i].active && svs.clients[i].spawned;
	return q_max (1, n);
}

// Players come and go: what is left in the sockets follows the head count. armortype holds the scale in force.
static void Duel_Scale (void)
{
	const float want = q_max (.05f, duel_health.value) * (1 + q_max (0.f, duel_player_scale.value) * (Duel_Joined () - 1));
	edict_t *boss = giant.ent;
	if (boss->v.armortype == want)
		return;
	const float ratio = boss->v.armortype > 0 ? want / boss->v.armortype : want;
	for (int i = 0; i < NUM_WEAK; i++)
	{
		edict_t *e = giant.weak[i].ent;
		const float left = e->v.health - WEAK_HEALTH;
		if (left > 0)
			e->v.health = WEAK_HEALTH + q_max (1.f, left * ratio);
		e->v.max_health = WEAK_HEALTH + (e->v.max_health - WEAK_HEALTH) * ratio;
	}
	boss->v.armortype = want;
	Con_Printf ("duel: %d players, sockets x%.2f\n", Duel_Joined (), want);
}

static void Duel_SetField (edict_t *p, const char *field, float value)
{
	eval_t *val = GetEdictFieldValue (p, ED_FindFieldOffset (field));
	if (val)
		val->_float = value;
}

// The whole arsenal at every spawn. After that ammunition comes from the crates.
static void Duel_Arm (edict_t *p)
{
	const int all = IT_SHOTGUN | IT_SUPER_SHOTGUN | IT_NAILGUN | IT_SUPER_NAILGUN | IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER | IT_LIGHTNING;
	const qboolean fresh = ((int)p->v.items & all) != all;
	if (fresh)
	{
		p->v.items = (int)p->v.items | all;
		p->v.ammo_shells = q_max (60, p->v.ammo_shells);
		p->v.ammo_nails = q_max (160, p->v.ammo_nails);
		p->v.ammo_rockets = q_max (25, p->v.ammo_rockets);
		p->v.ammo_cells = q_max (60, p->v.ammo_cells);
	}
	const int w = p->v.weapon;
	if (w == IT_SHOTGUN || w == IT_SUPER_SHOTGUN)
		p->v.currentammo = p->v.ammo_shells;
	else if (w == IT_NAILGUN || w == IT_SUPER_NAILGUN)
		p->v.currentammo = p->v.ammo_nails;
	else if (w == IT_GRENADE_LAUNCHER || w == IT_ROCKET_LAUNCHER)
		p->v.currentammo = p->v.ammo_rockets;
	else if (w == IT_LIGHTNING)
		p->v.currentammo = p->v.ammo_cells;
}

static float Duel_Window (void)
{
	const int n = Duel_Joined ();
	return duel_open.value > 0 ? duel_open.value : n == 1 ? 18 : n == 2 ? 14 : 11;
}

static qboolean Duel_Take (edict_t *p, int kind)
{
	const float now = qcvm->time;
	switch (kind)
	{
	case ITEM_HEALTH:
		if (p->v.health >= 100)
			return false;
		p->v.health = q_min (100.f, p->v.health + 35);
		break;
	case ITEM_ROCKETS:
		if (p->v.ammo_rockets >= 60)
			return false;
		p->v.ammo_rockets = q_min (100.f, p->v.ammo_rockets + 15);
		break;
	case ITEM_CELLS:
		if (p->v.ammo_cells >= 100)
			return false;
		p->v.ammo_cells = q_min (100.f, p->v.ammo_cells + 40);
		break;
	case ITEM_NAILS:
		if (p->v.ammo_nails >= 200)
			return false;
		p->v.ammo_nails = q_min (200.f, p->v.ammo_nails + 100);
		p->v.ammo_shells = q_min (100.f, p->v.ammo_shells + 30);
		break;
	case ITEM_ARMOR:
		if (p->v.armortype * p->v.armorvalue >= .8f * 200)
			return false;
		p->v.armortype = .8f;
		p->v.armorvalue = 200;
		p->v.items = ((int)p->v.items & ~(IT_ARMOR1 | IT_ARMOR2)) | IT_ARMOR3;
		break;
	case ITEM_MEGA:
		if (p->v.health >= 200)
			return false;
		p->v.health = q_min (200.f, p->v.health + 100);
		break;
	case ITEM_QUAD:
		p->v.items = (int)p->v.items | IT_QUAD;
		Duel_SetField (p, "super_time", 1);
		Duel_SetField (p, "super_damage_finished", now + 30);
		break;
	case ITEM_PENT:
		p->v.items = (int)p->v.items | IT_INVULNERABILITY;
		Duel_SetField (p, "invincible_time", 1);
		Duel_SetField (p, "invincible_finished", now + 20);
		break;
	}
	return true;
}

static void Duel_Items (float now)
{
	edict_t *boss = giant.ent;
	const int stage = boss->v.frags;
	const qboolean fighting = stage < DUEL_DOWN;
	for (int i = 0; i <= DUEL_PENT; i++)
	{
		edict_t *e = giant.item[i];
		const int kind = e->v.weapon;
		if (!e->v.modelindex)
		{
			// Quad from the first counterattack on; the pentagram once per stall.
			qboolean due = now >= e->v.teleport_time;
			if (i == DUEL_QUAD)
				due = due && fighting && boss->v.ideal_yaw >= 1;
			else if (i == DUEL_PENT)
				due = stage == DUEL_STALL && !e->v.health;
			if (!due)
			{
				if (i == DUEL_PENT && stage != DUEL_STALL)
					e->v.health = 0;
				continue;
			}
			if (i == DUEL_QUAD)
			{
				e->v.health = !e->v.health; // the other shoulder this time
				Rig_Cue ("Quad Damage on the Titan's shoulder!");
				Con_Printf ("duel: quad up\n");
			}
			else if (i == DUEL_PENT)
				e->v.health = 1;
			SV_StartSound (e, NULL, 0, "items/itembk2.wav", 255, i >= DUEL_QUAD ? .1f : 1);
			Duel_Show (e, duel_kinds[kind].model);
			e->v.effects = i >= DUEL_QUAD ? EF_BRIGHTLIGHT : 0;
			if (kind == ITEM_ARMOR)
				e->v.skin = 2;
		}
		vec3_t centre;
		if (i == DUEL_QUAD || i == DUEL_PENT)
		{
			if (i == DUEL_PENT)
				Duel_SantaWorld ();
			VectorCopy (i == DUEL_PENT ? giant.santa_mesh.world[giant.item_vert[2]] : giant.world[giant.item_vert[e->v.health > 0]], centre);
			centre[2] += 90;
			VectorCopy (centre, e->v.origin);
			SV_LinkEdict (e, false);
		}
		else
		{
			// Markers sit 40 above the ledge; the model stands on it.
			eval_t *set = GetEdictFieldValue (e, ED_FindFieldOffset ("fixangle"));
			if (set && !set->_float)
			{
				set->_float = 1;
				e->v.origin[0] -= duel_kinds[kind].corner;
				e->v.origin[1] -= duel_kinds[kind].corner;
				e->v.origin[2] -= duel_kinds[kind].corner ? 40 : 16;
				if (kind == ITEM_ARMOR)
					e->v.skin = 2;
				SV_LinkEdict (e, false);
			}
			VectorCopy (e->v.origin, centre);
			centre[0] += duel_kinds[kind].corner;
			centre[1] += duel_kinds[kind].corner;
			centre[2] += 30;
		}
		const float reach = i >= DUEL_QUAD ? 170 : 72;
		for (int c = 0; c < svs.maxclients; c++)
		{
			edict_t *p = Titan_Player (c);
			vec3_t d;
			if (!p)
				continue;
			VectorSubtract (p->v.origin, centre, d);
			if (VectorLength (d) > reach || !Duel_Take (p, kind))
				continue;
			Con_Printf ("duel: player %d took item %d\n", c + 1, i);
			SV_StartSound (p, NULL, 3, duel_kinds[kind].sound, 255, 1);
			Titan_Message (c, svc_stufftext, "bf\n");
			e->v.teleport_time = now + duel_kinds[kind].again;
			e->v.effects = 0;
			Duel_Show (e, NULL);
			break;
		}
	}
}

static void Duel_LightBeacons (void)
{
	for (int i = 0; i < DUEL_BEACONS; i++)
	{
		edict_t *e = giant.beacon[i];
		if (e->v.health > 0)
			continue;
		for (int c = 0; c < svs.maxclients; c++)
		{
			const edict_t *p = Titan_Player (c);
			if (!p || hypotf (p->v.origin[0] - e->v.origin[0], p->v.origin[1] - e->v.origin[1]) > 130 || fabsf (p->v.origin[2] - e->v.origin[2]) > 260)
				continue;
			e->v.health = 1;
			Duel_Show (e, DUEL_STAR_ON);
			e->v.effects = EF_BRIGHTLIGHT;
			SV_StartSound (e, NULL, 0, "misc/r_tele1.wav", 255, .2f);
			vec3_t up = {0, 0, 20};
			SV_StartParticle (e->v.origin, up, 111, 200);
			const int lit = Duel_Beacons ();
			Con_Printf ("duel: beacon %d lit, %d of %d\n", i, lit, DUEL_BEACONS);
			if (lit < DUEL_BEACONS)
				Rig_Cue (va ("Beacon %d of %d lit!", lit, DUEL_BEACONS));
			break;
		}
	}
}

static int Duel_Faults (void)
{
	int n = 0;
	for (int i = 0; i < countof (giant.repair); i++)
		n += giant.repair[i]->v.health > 0;
	return n;
}

// The Titan's counterattack breaks the next part of Santa that still works.
static void Duel_BreakSanta (void)
{
	const int first = (int)giant.ent->v.ideal_yaw;
	for (int k = 0; k < countof (giant.repair); k++)
	{
		const int i = (first + k) % countof (giant.repair);
		if (giant.repair[i]->v.health > 0)
			continue;
		giant.repair[i]->v.health = DUEL_REPAIR_TIME;
		if (giant.santa_mesh.numverts)
			Duel_Burst (giant.santa_mesh.world[giant.repair_vert[i]], true);
		Con_Printf ("duel: broke Santa's %s\n", duel_sites[i].name);
		Rig_Cue (va ("Santa's %s is hit!\nGrapple to the + and hold on.", duel_sites[i].name));
		return;
	}
}

// Hanging on the line beside a cross repairs it. More hands are quicker.
static void Duel_Repairs (float now)
{
	const edict_t *s = giant.santa;
	const float yaw = s->v.angles[1] * M_PI / 180, c = cosf (yaw), d = sinf (yaw);
	Duel_SantaWorld ();
	for (int i = 0; i < countof (giant.repair); i++)
	{
		edict_t *e = giant.repair[i];
		if (e->v.health > 0)
		{
			const float *v = giant.santa_mesh.world[giant.repair_vert[i]], *out = duel_sites[i].out;
			e->v.origin[0] = v[0] + out[0] * c - out[1] * d;
			e->v.origin[1] = v[1] + out[0] * d + out[1] * c;
			e->v.origin[2] = v[2] + out[2];
			int hands = 0;
			for (int p = 0; p < svs.maxclients; p++)
			{
				const edict_t *player = Titan_Player (p);
				vec3_t to;
				if (!player)
					continue;
				VectorSubtract (player->v.origin, e->v.origin, to);
				hands += VectorLength (to) < DUEL_REPAIR_REACH;
			}
			e->v.health -= hands * host_frametime;
			if (now >= giant.warning_ping)
				Duel_Wreckage (i, v, now);
			if (hands && now >= giant.warning_ping)
			{
				vec3_t up = {0, 0, 14};
				SV_StartParticle (e->v.origin, up, 232, 30);
			}
			if (e->v.health <= 0)
			{
				e->v.health = 0;
				Con_Printf ("duel: repaired %d\n", i);
				// Whoever fixed him gets the time to swing round to the sockets.
				if (giant.ent->v.frags == DUEL_OPEN)
					giant.ent->v.ltime = q_max (giant.ent->v.ltime, now + .7f*Duel_Window ());
				Duel_Burst (e->v.origin, false);
				SV_StartSound (e, NULL, 0, "misc/r_tele1.wav", 255, .1f);
			}
		}
		const qboolean show = e->v.health > 0 && giant.ent->v.frags != DUEL_DOWN;
		e->v.effects = show ? EF_BRIGHTLIGHT : 0;
		Duel_Show (e, show ? DUEL_CROSS : NULL);
		if (show && now >= giant.warning_ping)
			Titan_PulseRing (e->v.origin, 111, 5);
	}
}

// How hard the director should push: quieter while the sockets are open, worst when Santa stalls.
static void Duel_Director (float now, int players)
{
	static const float push[] = {1, .85f, .7f, .85f, 1.3f, 0, .5f, .4f, 0};
	edict_t *boss = giant.ent;
	const int stage = boss->v.frags;
	if (stage == DUEL_DOWN || stage == DUEL_AIR || now < boss->v.teleport_time)
		return;
	boss->v.teleport_time = now + 1;
	SV_Director_DuelTick (players, stage >= DUEL_CALL ? 0 : Duel_Bank (), push[stage] * q_max (0.f, duel_enemies.value));
}
