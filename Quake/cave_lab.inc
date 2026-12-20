// Desktop-only inspection tools. Enabled explicitly at startup in a private game directory.
static cvar_t lab_geometry[] = {
	{"lab_tunnels", "0", CVAR_NONE}, {"lab_gallery", "0", CVAR_NONE},
	{"lab_entry", "0", CVAR_NONE}, {"lab_hub", "0", CVAR_NONE}
};
static const struct lab_setting_s
{
	const char *name, *label;
	float lo, hi, step;
} lab_settings[] = {
	{"terrain_seed", "Seed", 1, 80, 1},
	{"lab_tunnels", "Tube %", 0, 3, 1},
	{"lab_gallery", "Hall %", 0, 3, 1},
	{"lab_entry", "Entry %", 0, 3, 1},
	{"lab_hub", "Hub", 0, 2, 1},
	{"terrain_karst_room", "Room", 0, 2, 1},
	{"terrain_relief_warp", "Warp", 0, 150, 25},
	{"terrain_relief_roughness", "Rough", 0, 150, 25},
	{"terrain_relief_fractures", "Cracks", 0, 1, 1},
	{"r_terrain_style", "Style", 1, 3, 1},
	{"r_terrain_ambient", "Ambient", 0, .2, .008},
	{"r_terrain_lamp", "Lamp", 0, 600, 25},
	{"r_terrain_lightsteps", "Steps", 0, 2, 1},
	{"r_terrain_props", "Props", 0, 1, 1},
	{"r_terrain_model_light", "Models", 0, 1, 1},
};
enum { LAB_COUNT = sizeof (lab_settings) / sizeof (lab_settings[0]), LAB_LIVE = 9 };
static int lab_row;
static qboolean lab_enabled, lab_doll, lab_hide, lab_focus, lab_fullbright;
static float lab_cut = 96, lab_distance = 4300;
static unsigned lab_epoch;
static float lab_applied[LAB_LIVE];
static char lab_return[160];
static vec3_t lab_eye, lab_center;
static int lab_points[KARST_CAMPAIGN_ANCHORS][3];

static qboolean Lab_Active (void)
{
	return lab_enabled && sv.active && svs.maxclients == 1 && terrain_client && (lab_features & KARST_GLACIER_ATRIUM) && cls.signon == SIGNONS && !cls.demoplayback;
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

static void Lab_Frame (void)
{
	if (!Lab_Active ())
		return;
	SCR_CenterPrintClear ();
	// The frozen server never advances past svc_setangle's timestamp. Keep
	// the angle it supplied on spawn or setpos, but let mouse input resume.
	cl.fixangle_time = -1;
	if (lab_epoch == terrain_client_epoch)
		return;
	lab_epoch = terrain_client_epoch;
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
	else if (!strcmp (op, "jump") && Lab_Active ())
	{
		int i = atoi (Cmd_Argv (2)) - 1;
		if (i >= 0 && i < KARST_CAMPAIGN_ANCHORS)
		{
			char cmd[96];
			int *p = lab_points[i];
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
	else if (!strcmp (op, "light") && !lab_doll)
		lab_fullbright = !lab_fullbright;
	else if (!strcmp (op, "hud"))
		lab_hide = !lab_hide;
	else if (!strcmp (op, "focus"))
		lab_focus = !lab_focus;
	else if (!strcmp (op, "zoom"))
		lab_distance = CLAMP (200, lab_distance * (atoi (Cmd_Argv (2)) > 0 ? .8f : 1.25f), 11000);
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

static void Lab_Draw (cb_context_t *cbx)
{
	if (lab_hide || key_dest != key_game)
		return;
	GL_SetCanvas (cbx, CANVAS_TOPLEFT);
	Draw_Fill (cbx, 0, 0, 128, 176, 0, .82f);
	Draw_String (cbx, 4, 4, "CAVE / REBUILD");
	char line[48];
	for (int i = 0; i < LAB_COUNT; ++i)
	{
		float v = Cvar_VariableValue (lab_settings[i].name);
		char pending = i < LAB_LIVE && v != lab_applied[i] ? '*' : ' ';
		int y = 17 + i * 10 + (i >= LAB_LIVE ? 12 : 0);
		if (i == LAB_LIVE)
			Draw_String (cbx, 4, y - 12, CL_CaveLabFullbright () ? "LIGHT / FULL" : "LIGHT / LIVE");
		if (i >= 1 && i <= 3)
			v = 100 + v * (i == 2 ? 10 : 25);
		snprintf (line, sizeof (line), "%c%-7s %6.3g", pending, lab_settings[i].label, v);
		static const char *hubs[] = {"Seed", "Fall", "Crown"};
		static const char *rooms[] = {"Solo", "Forge", "Span"};
		static const char *styles[] = {"", "Shop", "Ice", "Ruin"};
		const char **choices = i == 4 ? hubs : i == 5 ? rooms : i == LAB_LIVE ? styles : NULL;
		if (choices && v >= 0 && v <= lab_settings[i].hi)
			snprintf (line, sizeof (line), "%c%-7s %6s", pending, lab_settings[i].label, choices[(int)v]);
		for (int j = 0; line[j]; ++j)
			Draw_Character (cbx, 3 + 8*j, y, line[j] + (i == lab_row ? 128 : 0));
	}
	Draw_Fill (cbx, 0, 178, 320, 22, 0, .82f);
	Draw_String (cbx, 4, 180, "Arrows edit  Enter build  Tab 3D  H HUD");
	snprintf (line, sizeof (line), "128 grid  [] Z%5.0f  Wheel zoom  F aim", lab_cut);
	Draw_String (cbx, 4, 190, lab_doll ? line : "L light  1-8 jump  F5 save  F9 load");
}

static void Lab_Init (void)
{
	lab_enabled = COM_CheckParm ("-cavelab") != 0;
	if (!lab_enabled)
		return;
	for (int i = 0; i < 4; ++i)
		Cvar_RegisterVariable (&lab_geometry[i]);
	Cmd_AddCommand ("lab", Lab_Command);
}
