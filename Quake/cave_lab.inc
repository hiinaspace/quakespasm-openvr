// Desktop-only inspection tools. Enabled explicitly at startup in a private game directory.
static cvar_t lab_finish = {"lab_finish", "2", CVAR_NONE};
static cvar_t lab_geometry[] = {
	{"lab_tunnels", "0", CVAR_NONE}, {"lab_gallery", "0", CVAR_NONE},
	{"lab_entry", "0", CVAR_NONE}, {"lab_hub", "0", CVAR_NONE},
	{"lab_extra", "0", CVAR_NONE}, {"lab_arrival", "0", CVAR_NONE}, {"lab_bends", "0", CVAR_NONE},
	{"lab_macro", "0", CVAR_NONE}, {"lab_vertical", "0", CVAR_NONE}
};
static const struct lab_setting_s
{
	const char *name, *label;
	float lo, hi, step;
} lab_settings[] = {
	{"terrain_seed", "Seed", 1, 80, 1},
	{"lab_tunnels", "Tube %", 0, 12, 1},
	{"lab_gallery", "Hall %", 0, 15, 1},
	{"lab_entry", "Entry %", 0, 12, 1},
	{"lab_hub", "Hub", 0, 2, 1},
	{"terrain_karst_room", "Room", 0, 2, 1},
	{"lab_extra", "Halls", 0, 4, 1},
	{"lab_arrival", "Start", 0, 2, 1},
	{"terrain_relief_warp", "Warp", 0, 150, 25},
	{"terrain_relief_roughness", "Rough", 0, 150, 25},
	{"terrain_relief_fractures", "Cracks", 0, 1, 1},
	{"lab_bends", "J Bends", 0, 1, 1},
	{"lab_macro", "T Macro", 0, 6, 1},
	{"lab_vertical", "V Steep", 0, 1, 1},
	{"terrain_kit", "K Kit", 0, 1, 1},
	{"r_terrain_style", "Style", 1, 3, 1},
	{"r_terrain_ambient", "Ambient", 0, .2, .008},
	{"r_terrain_lamp", "Lamp", 0, 600, 25},
	{"r_terrain_lightsteps", "Steps", 0, 2, 1},
	{"r_terrain_props", "Props", 0, 1, 1},
	{"r_terrain_model_light", "Models", 0, 1, 1},
	{"lab_finish", "M Ice", 0, 2, 1},
};
enum { LAB_COUNT = sizeof (lab_settings) / sizeof (lab_settings[0]), LAB_LIVE = 15, LAB_ROW_MACRO = 12, LAB_ROW_VERTICAL = 13 };
static int lab_row, lab_room_cursor = -1;
static qboolean lab_enabled, lab_doll, lab_hide, lab_focus, lab_fullbright;
static float lab_cut = 96, lab_distance = 4900;
static unsigned lab_epoch;
static float lab_applied[LAB_LIVE];
static char lab_return[160];
static vec3_t lab_eye, lab_center;
static int lab_points[KARST_CAMPAIGN_ANCHORS][3];

static qboolean Lab_Active (void)
{
	return lab_enabled && sv.active && svs.maxclients == 1 && terrain_client && (lab_features & KARST_GLACIER_ATRIUM) && cls.signon == SIGNONS && !cls.demoplayback;
}

static int lab_overlay;
static vec3_t *lab_lights;
static int lab_count, lab_capacity;

int CL_CaveLabFinish (void)
{
	if (!Lab_Active () || lab_doll || !isfinite (lab_finish.value))
		return 0;
	return (int)CLAMP (0, lab_finish.value, 2);
}

int CL_CaveLabOverlay (void)
{
	return lab_overlay && Lab_Active () ? lab_overlay : 0;
}

static void Lab_PlaceLight (void)
{
	vec3_t f, right, up, end;
	const vec3_t mins = {-2,-2,-2}, maxs = {2,2,2};
	terrain_hit_t hit;
	AngleVectors (cl.viewangles, f, right, up);
	VectorMA (r_refdef.vieworg, 16384, f, end);
	if (!Terrain_TraceBox (terrain_client, r_refdef.vieworg, mins, maxs, end, &hit) || hit.startsolid)
		return;
	if (lab_count == lab_capacity)
	{
		int capacity = lab_capacity ? lab_capacity * 2 : 64;
		vec3_t *lights = realloc (lab_lights, capacity * sizeof (*lights));
		if (!lights)
			return;
		lab_lights = lights;
		lab_capacity = capacity;
	}
	vec3_t contact;
	VectorMA (r_refdef.vieworg, hit.fraction * 16384, f, contact);
	VectorMA (contact, 14, hit.normal, lab_lights[lab_count]);
	++lab_count;
	Con_Printf ("Lab flare %d at %.0f %.0f %.0f\n", lab_count, contact[0], contact[1], contact[2]);
}

// Keep every placement. Only the nearest lights consume the finite client pool.
// Frozen time never expires stale slots, so explicitly release any no longer used.
static void Lab_Lights (void)
{
	enum { BUDGET = MAX_DLIGHTS / 2, KEY = -74000 };
	static int previous;
	int count = 0, nearest[BUDGET];
	float dist[BUDGET];
	if (!lab_doll)
		for (int i = 0; i < lab_count; ++i)
		{
			vec3_t delta;
			VectorSubtract (lab_lights[i], cl.entities[cl.viewentity].origin, delta);
			float d = DotProduct (delta, delta);
			int j = count;
			if (j == BUDGET && d >= dist[j-1])
				continue;
			while (j > 0 && d < dist[j-1])
			{
				if (j < BUDGET)
					dist[j] = dist[j-1], nearest[j] = nearest[j-1];
				--j;
			}
			dist[j] = d;
			nearest[j] = i;
			if (count < BUDGET)
				++count;
		}
	for (int i = count; i < previous; ++i)
		CL_AllocDlight (KEY-i)->die = -1;
	for (int i = 0; i < count; ++i)
		CL_FlareLight (KEY-i, lab_lights[nearest[i]], 1, 0);
	previous = count;
}

qboolean CL_CaveLabFullbright (void)
{
	return lab_fullbright && !lab_doll && Lab_Active ();
}

qboolean CL_CaveLabCut (float *cut)
{
	if (!lab_doll || !Lab_Active ())
		return false;
	*cut = lab_cut;
	return true;
}

void CL_CaveLabView (void)
{
	if (!lab_doll || !Lab_Active ())
		return;
	vec3_t focus, forward, right, up;
	VectorCopy (lab_center, focus);
	if (lab_focus)
		VectorCopy (cl.entities[cl.viewentity].origin, focus);
	r_refdef.viewangles[PITCH] = CLAMP (8, 54 + cl.viewangles[PITCH] * .65f, 89);
	r_refdef.viewangles[YAW] = cl.viewangles[YAW];
	r_refdef.viewangles[ROLL] = 0;
	AngleVectors (r_refdef.viewangles, forward, right, up);
	VectorMA (focus, -lab_distance, forward, r_refdef.vieworg);
}

// Count direct portal-to-portal shots against the finished field, after
// room unions and repairs. Ignore short links and embedded endpoints.
static void Lab_Sightlines (const terrain_t *t)
{
	const terrain_plan_t *plan = t->plan;
	if (!plan)
		return;
	int blocked = 0, tested = 0;
	const float zero[3] = {0};
	for (int i = 0; i < plan->num_chords; ++i)
	{
		const float *a = plan->chords[i][0], *b = plan->chords[i][1];
		if (Terrain_SampleWorld (t, a) <= 0 || Terrain_SampleWorld (t, b) <= 0)
			continue;
		terrain_hit_t hit;
		++tested;
		if (Terrain_TraceBox (t, a, zero, zero, b, &hit))
			++blocked;
	}
	Con_Printf ("Lab sightlines: %d/%d long links blocked at eye height\n", blocked, tested);
}

static void Lab_Frame (void)
{
	if (!Lab_Active ())
		return;
	SCR_CenterPrintClear ();
	// The frozen server never advances past svc_setangle's timestamp. Keep
	// the angle it supplied on spawn or setpos, but let mouse input resume.
	cl.fixangle_time = -1;
	if (lab_epoch != terrain_client_epoch)
	{
		free (lab_lights);
		lab_lights = NULL;
		lab_capacity = lab_count = 0;
	}
	Lab_Lights ();
	if (lab_epoch == terrain_client_epoch)
		return;
	lab_epoch = terrain_client_epoch;
	lab_room_cursor = -1;
	Lab_Sightlines (terrain_client);
	if (terrain_client->plan && terrain_client->plan->macro_mode > 0)
	{
		const terrain_plan_t *plan = terrain_client->plan;
		Con_Printf ("Lab macro: mode %d rooms T:%d C:%d W:%d X:%d S:%d connectors helix:%d drop:%d throat:%d merged:%d weave:%d nook:%d temple:%d\n", plan->macro_mode,
			plan->macro_rooms[1], plan->macro_rooms[2], plan->macro_rooms[3], plan->macro_rooms[4], plan->macro_rooms[5],
			plan->macro_tunnels[0], plan->macro_tunnels[1], plan->macro_tunnels[2], plan->macro_merged, plan->macro_weaves, plan->macro_nooks, plan->macro_temples);
	}
	static int last_width = 10;
	lab_distance = CLAMP (200, lab_distance * terrain_client->size[0] / last_width, 17500);
	last_width = terrain_client->size[0];
	terrain_karst_layout_t layout;
	Terrain_KarstGlacierLayout (terrain_client, lab_features, &layout);
	memset (lab_center, 0, sizeof (lab_center));
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		Terrain_KarstSlicesPoint (terrain_client, layout.point[i], lab_points[i]);
		for (int a = 0; a < 3; ++a)
		{
			lab_points[i][a] += terrain_client->origin[a];
			lab_center[a] += (float)lab_points[i][a] / KARST_CAMPAIGN_ANCHORS;
		}
	}
	const vec3_t mins = {-4, -4, -4}, maxs = {4, 4, 4};
	if (lab_return[0] && Terrain_BoxOverlaps (terrain_client, lab_eye, mins, maxs))
	{
		Con_Printf ("Saved viewpoint is inside rock. Returning to the entrance.\n");
		lab_return[0] = 0;
	}
	for (int i = 0; i < LAB_LIVE; ++i)
		lab_applied[i] = Cvar_VariableValue (lab_settings[i].name);
	Cbuf_AddText ("god;notarget;noclip\n");
	Cbuf_AddText (lab_return);
	lab_return[0] = 0;
	Con_Printf ("Cave lab ready: seed %.0f\n", lab_applied[0]);
}

static void Lab_Command (void)
{
	const char *op = Cmd_Argv (1);
	if (!Lab_Active () && (sv.active || cls.state == ca_connected))
		return;
	if (!strcmp (op, "bends"))
	{
		Cvar_SetValue ("lab_bends", !Cvar_VariableValue ("lab_bends"));
		op = "build";
	}
	if (!strcmp (op, "macro"))
	{
		Cvar_SetValue ("lab_macro", ((int)Cvar_VariableValue ("lab_macro") + 1) % 7);
		op = "build";
	}
	if (!strcmp (op, "vertical"))
	{
		Cvar_SetValue ("lab_vertical", !Cvar_VariableValue ("lab_vertical"));
		op = "build";
	}
	if (!strcmp (op, "kit"))
	{
		Cvar_SetValue ("terrain_kit", !Cvar_VariableValue ("terrain_kit"));
		op = "build";
	}
	if (!strcmp (op, "build"))
	{
		if (Lab_Active () && lab_applied[0] == Cvar_VariableValue ("terrain_seed"))
		{
			const float *p = cl.entities[cl.viewentity].origin;
			VectorCopy (p, lab_eye);
			lab_eye[2] += 22;
			snprintf (lab_return, sizeof (lab_return), "setpos %.2f %.2f %.2f %.2f %.2f 0\n",
				p[0], p[1], p[2], cl.viewangles[PITCH], cl.viewangles[YAW]);
		}
		else
			lab_return[0] = 0;
		Cbuf_AddText ("mission_next vaults;map drgbig\n");
	}
	else if ((!strcmp (op, "next") || !strcmp (op, "prev")) && Lab_Active () && terrain_client->plan && terrain_client->plan->num_rooms > 0)
	{
		const terrain_plan_t *plan = terrain_client->plan;
		const int step = !strcmp (op, "next") ? 1 : -1;
		int idx = lab_room_cursor;
		// Cycle across galleries first (or all rooms if none), landing at each room's hero viewpoint.
		int gcount = 0;
		for (int i = 0; i < plan->num_rooms; ++i)
			gcount += plan->rooms[i].role == 2;
		for (int tries = 0; tries < plan->num_rooms; ++tries)
		{
			idx = idx < 0 ? (step > 0 ? 0 : plan->num_rooms - 1) : (idx + plan->num_rooms + step) % plan->num_rooms;
			if (!gcount || plan->rooms[idx].role == 2)
				break;
		}
		lab_room_cursor = idx;
		const terrain_plan_room_t *r = &plan->rooms[idx];
		char cmd[128];
		snprintf (cmd, sizeof (cmd), "setpos %.1f %.1f %.1f %.1f %.1f 0\n", r->view[0], r->view[1], r->view[2], r->pitch, r->yaw);
		Cbuf_AddText (cmd);
		lab_focus = true;
		Con_Printf ("Lab room %d/%d: %s\n", idx + 1, plan->num_rooms, r->name);
	}
	else if (!strcmp (op, "jump") && Lab_Active ())
	{
		int i = atoi (Cmd_Argv (2)) - 1;
		if (i >= 0 && i < KARST_CAMPAIGN_ANCHORS)
		{
			char cmd[96];
			int *p = lab_points[i];
			if (i == KARST_START && terrain_client->plan && lab_applied[7])
			{
				// Back up along the exit axis for a view of the whole structure.
				float yaw = terrain_client->plan->entry_yaw;
				vec3_t angles = {0, yaw, 0}, forward, right, up;
				AngleVectors (angles, forward, right, up);
				float back = (720 + 40 * lab_applied[3]) * .55f;
				snprintf (cmd, sizeof (cmd), "setpos %.1f %.1f %d -6 %.2f 0\n",
					p[0] - back * forward[0], p[1] - back * forward[1], p[2] + 92, yaw);
			}
			else
				snprintf (cmd, sizeof (cmd), "setpos %d %d %d\n", p[0], p[1], p[2] + 32);
			Cbuf_AddText (cmd);
			lab_focus = true;
		}
	}
	else if (!strcmp (op, "save"))
	{
		char path[MAX_OSPATH];
		q_snprintf (path, sizeof (path), "%s/cave-preset.cfg", com_gamedir);
		FILE *file = fopen (path, "w");
		if (!file)
		{
			Con_Printf ("Could not write %s\n", path);
			return;
		}
		for (int i = 0; i < LAB_COUNT; ++i)
			fprintf (file, "%s %.6g\n", lab_settings[i].name, Cvar_VariableValue (lab_settings[i].name));
		Con_Printf (fclose (file) ? "Write failed: %s\n" : "Saved %s\n", path);
	}
	else if (!strcmp (op, "doll"))
	{
		lab_doll = !lab_doll;
		Cvar_SetValue ("r_drawworld", !lab_doll);
		Cvar_SetValue ("r_drawentities", !lab_doll);
	}
	else if (!strcmp (op, "finish"))
		Cvar_SetValueQuick (&lab_finish, ((int)CLAMP (0, lab_finish.value, 2) + 1) % 3);
	else if (!strcmp (op, "overlay"))
		lab_overlay = (lab_overlay + 1) % 3;
	else if (!strcmp (op, "flare") && Lab_Active () && !lab_doll)
		Lab_PlaceLight ();
	else if (!strcmp (op, "clear"))
		lab_count = 0;
	else if (!strcmp (op, "undo") && lab_count)
		--lab_count;
	else if (!strcmp (op, "light") && !lab_doll)
		lab_fullbright = !lab_fullbright;
	else if (!strcmp (op, "hud"))
		lab_hide = !lab_hide;
	else if (!strcmp (op, "focus"))
		lab_focus = !lab_focus;
	else if (!strcmp (op, "zoom"))
		lab_distance = CLAMP (200, lab_distance * (atoi (Cmd_Argv (2)) > 0 ? .8f : 1.25f), 17500);
	else if (!strcmp (op, "cut"))
		lab_cut = CLAMP (-1200, lab_cut + 64 * atoi (Cmd_Argv (2)), 1400);
	else if (!strcmp (op, "row"))
		lab_row = (lab_row + LAB_COUNT + (atoi (Cmd_Argv (2)) > 0 ? 1 : -1)) % LAB_COUNT;
	else if (!strcmp (op, "edit"))
	{
		const struct lab_setting_s *s = &lab_settings[lab_row];
		float v = Cvar_VariableValue (s->name) + s->step * (atoi (Cmd_Argv (2)) > 0 ? 1 : -1);
		Cvar_SetValue (s->name, CLAMP (s->lo, v, s->hi));
	}
}

static const terrain_plan_room_t *Lab_CurrentRoom (const terrain_plan_t *plan, const vec3_t pos)
{
	if (!plan || !plan->num_rooms)
		return NULL;
	const terrain_plan_room_t *best = NULL;
	float best_d = 1e9f;
	for (int i = 0; i < plan->num_rooms; ++i)
	{
		const terrain_plan_room_t *r = &plan->rooms[i];
		const float dx = pos[0] - r->center[0], dy = pos[1] - r->center[1];
		const float c = cosf (r->theta), s = sinf (r->theta);
		const float u = dx * c + dy * s, v = -dx * s + dy * c;
		const float nu = u / q_max (1.0f, r->rx), nv = v / q_max (1.0f, r->ry);
		const float d2 = nu * nu + nv * nv;
		if (d2 <= 1.25f && pos[2] >= r->center[2] - 220.0f && pos[2] <= r->center[2] + r->h + 160.0f && d2 < best_d)
		{
			best_d = d2;
			best = r;
		}
	}
	return best;
}

static void Lab_Draw (cb_context_t *cbx)
{
	if (key_dest != key_game)
		return;
	if (!lab_doll && !lab_hide)
	{
		GL_SetCanvas (cbx, CANVAS_MENU);
		Draw_Character (cbx, 156, 96, '+' + 128);
	}
	if (lab_hide)
		return;
	if (terrain_client && terrain_client->plan)
	{
		const terrain_plan_t *plan = terrain_client->plan;
		static const char *const mode_names[] = {"CLASSIC", "MIX", "TERRACE", "CATHEDRAL", "WELL", "CHASM", "SHAFT"};
		const int m = CLAMP (0, plan->macro_mode, 6);
		char top1[32], top2[32], top3[32];
		snprintf (top1, sizeof (top1), "MACRO: %s%s", mode_names[m], m > 0 && lab_applied[LAB_ROW_VERTICAL] ? " 1:1" : "");
		if (lab_doll)
		{
			snprintf (top2, sizeof (top2), "T:%d C:%d W:%d X:%d S:%d",
				plan->macro_rooms[1], plan->macro_rooms[2], plan->macro_rooms[3], plan->macro_rooms[4], plan->macro_rooms[5]);
			snprintf (top3, sizeof (top3), "TL:T PR:C AM:W BL:X WH:S");
		}
		else
		{
			const terrain_plan_room_t *cur = Lab_CurrentRoom (plan, r_refdef.vieworg);
			snprintf (top2, sizeof (top2), "IN: %.19s", cur ? cur->name : "TUNNEL");
			snprintf (top3, sizeof (top3), "N/P ROOM  T MODE  1 IN");
		}
		GL_SetCanvas (cbx, CANVAS_TOPLEFT);
		Draw_Fill (cbx, 130, 0, 190, 30, 0, .82f);
		for (int j = 0; top1[j] && j < 23; ++j)
			Draw_Character (cbx, 134 + 8 * j, 2, top1[j] + 128);
		Draw_String (cbx, 134, 11, top2);
		Draw_String (cbx, 134, 20, top3);
	}
	GL_SetCanvas (cbx, CANVAS_TOPLEFT);
	// the geometry rows on the left, the light rows in a second panel under the macro banner
	Draw_Fill (cbx, 0, 0, 128, 11 + LAB_LIVE * 8 + 3, 0, .82f);
	Draw_Fill (cbx, 130, 32, 128, 12 + (LAB_COUNT - LAB_LIVE) * 8 + 3, 0, .82f);
	Draw_String (cbx, 4, 2, lab_overlay == 1 ? "BOXES + ROUTES" : lab_overlay ? "ROUTES" : "CAVE / REBUILD");
	char line[48];
	for (int i = 0; i < LAB_COUNT; ++i)
	{
		float v = Cvar_VariableValue (lab_settings[i].name);
		char pending = i < LAB_LIVE && v != lab_applied[i] ? '*' : ' ';
		const int x0 = i >= LAB_LIVE ? 133 : 3, y = i >= LAB_LIVE ? 43 + (i - LAB_LIVE) * 8 : 11 + i * 8;
		if (i == LAB_LIVE)
			Draw_String (cbx, x0 + 1, y - 9, CL_CaveLabFullbright () ? "LIGHT / FULL" : "LIGHT / LIVE");
		if (i >= 1 && i <= 3)
			v = 100 + v * (i == 2 ? 10 : 25);
		snprintf (line, sizeof (line), "%c%-7s %6.3g", pending, lab_settings[i].label, v);
		if (i == 3 && Cvar_VariableValue ("lab_arrival") > 0)
			snprintf (line, sizeof (line), "%cEntry R %6.0f", pending, 720 + (v-100) * 1.6f);
		if (i == 6)
			snprintf (line, sizeof (line), "%c%-7s %6.0f", pending, lab_settings[i].label, v + 4);
		static const char *arrivals[] = {"Shaft", "Cist.", "Split"};
		static const char *hubs[] = {"Seed", "Fall", "Crown"};
		static const char *rooms[] = {"Solo", "Forge", "Span"};
		static const char *finish[] = {"Old", "Tile", "Ice"};
		static const char *styles[] = {"", "Shop", "Ice", "Ruin"};
		static const char *macros[] = {"Off", "Mix", "Terr", "Cath", "Well", "Chsm", "Shft"};
		static const char *steep[] = {"Flat", "1:1"};
		static const char *kit[] = {"Off", "On"};
		const char **choices = i == 4 ? hubs : i == 5 ? rooms : i == 7 ? arrivals : i == LAB_ROW_MACRO ? macros : i == LAB_ROW_VERTICAL ? steep : i == LAB_ROW_VERTICAL + 1 ? kit : i == LAB_LIVE ? styles : i == LAB_COUNT-1 ? finish : NULL;
		if (choices && v >= 0 && v <= lab_settings[i].hi)
			snprintf (line, sizeof (line), "%c%-7s %6s", pending, lab_settings[i].label, choices[(int)v]);
		for (int j = 0; line[j]; ++j)
			Draw_Character (cbx, x0 + 8*j, y, line[j] + (i == lab_row ? 128 : 0));
	}
	Draw_Fill (cbx, 0, 179, 320, 21, 0, .82f);
	Draw_String (cbx, 4, 181, "Arrows edit  Enter build  Tab 3D  B map");
	snprintf (line, sizeof (line), "[] Z%5.0f  Wheel zoom  F aim  T macro", lab_cut);
	Draw_String (cbx, 4, 190, lab_doll ? line : "N/P room  T macro  L lit  Click flare");
}

static void Lab_Init (void)
{
	lab_enabled = COM_CheckParm ("-cavelab") != 0;
	if (!lab_enabled)
		return;
	for (int i = 0; i < (int)(sizeof (lab_geometry) / sizeof (lab_geometry[0])); ++i)
		Cvar_RegisterVariable (&lab_geometry[i]);
	Cvar_RegisterVariable (&lab_finish);
	Cmd_AddCommand ("lab", Lab_Command);
}
