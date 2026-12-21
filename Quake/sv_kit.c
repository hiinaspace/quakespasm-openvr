/*
 * Prebuilt architecture kit: the lab's macro caves (lab_macro) emit deterministic mount points
 * ("sockets", terrain_socket_t) from their finished room and doorway layout. This file stands a
 * brush model of the matching kind (the .bsp files under maps/kit/, built outside the engine) at each of them:
 * pier collars, bridge spans, gantries, doorway frames, headframes and the Agartha brushwork.
 *
 * The pieces are ordinary SOLID_BSP edicts that sit on the cave. They are yawed to the socket's
 * heading, which only the engine's rotated-brush collision (world.c, SV_UseRotatedBSP) honours
 * for this class without a progs.dat that enables checkextension. They are placed after the
 * map's own entities, so every piece is in the map's precache list and in every client's world.
 * A missing .bsp is skipped: the cave is complete without its kit.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"

static cvar_t terrain_kit = {"terrain_kit", "1", CVAR_NONE}; // 0 leaves the sockets empty

static const char *const kit_models[TERRAIN_KIT_KIND_COUNT] = {
	[TERRAIN_KIT_PIER_COLLAR] = "maps/kit/kit_pier_collar.bsp",
	[TERRAIN_KIT_BRIDGE_SPAN] = "maps/kit/kit_bridge_span.bsp",
	[TERRAIN_KIT_GANTRY_DECK] = "maps/kit/kit_gantry_deck.bsp",
	[TERRAIN_KIT_BULKHEAD_ARCH] = "maps/kit/kit_bulkhead_arch.bsp",
	[TERRAIN_KIT_HEADFRAME] = "maps/kit/kit_headframe.bsp",
	[TERRAIN_KIT_AGARTHA_PLINTH] = "maps/kit/kit_agartha_plinth.bsp",
	[TERRAIN_KIT_AGARTHA_GATE] = "maps/kit/kit_agartha_gate.bsp",
	[TERRAIN_KIT_AGARTHA_SHRINE] = "maps/kit/kit_agartha_shrine.bsp",
	[TERRAIN_KIT_SCAFFOLD_TOWER] = "maps/kit/kit_scaffold_tower.bsp",
	[TERRAIN_KIT_STAIR_FLIGHT] = "maps/kit/kit_stair_flight.bsp",
	[TERRAIN_KIT_RIM_WALKWAY] = "maps/kit/kit_rim_walkway.bsp",
	[TERRAIN_KIT_TEMPLE_CLOISTER] = "maps/kit/kit_temple_cloister.bsp",
	[TERRAIN_KIT_TEMPLE_STAIRHALL] = "maps/kit/kit_temple_stairhall.bsp",
	[TERRAIN_KIT_TEMPLE_VAULT] = "maps/kit/kit_temple_vault.bsp",
};

// Positions rather than edicts: a piece's collision for the walking grid is a function of where it stands.
typedef struct
{
	int	   kind;
	float  radius; // of the model's bounds around its origin, plus a hull's reach
	vec3_t origin;
	float  yaw; // degrees
} kit_piece_t;

static kit_piece_t kit_pieces[TERRAIN_MAX_SOCKETS];
static int		   kit_count;
static qboolean	   kit_precached;

void SV_Kit_Init (void)
{
	Cvar_RegisterVariable (&terrain_kit);
}

// The loaded brush model of a kind, if it is in this map's precache list.
static qmodel_t *KitModel (int kind)
{
	if (kind < 0 || kind >= TERRAIN_KIT_KIND_COUNT || !kit_precached)
		return NULL;
	for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], kit_models[kind]))
			return sv.models[i] && sv.models[i]->type == mod_brush ? sv.models[i] : NULL;
	return NULL;
}

// While a drg* map loads: every kit model that is in the game path, so every client has them.
void SV_Kit_Precache (void)
{
	kit_precached = true;
	for (int k = 0; k < TERRAIN_KIT_KIND_COUNT; ++k)
		if (COM_FileExists (kit_models[k], NULL))
			SV_Precache_Model (kit_models[k]);
}

// Frees the pieces of an earlier build (lab build, a saved game's copies) and forgets them.
void SV_Kit_Clear (void)
{
	kit_count = 0;
	if (!qcvm || !qcvm->edicts)
		return;
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free || !ed->v.classname || strcmp (PR_GetString (ed->v.classname), "terrain_kit"))
			continue;
		SV_UnlinkEdict (ed);
		ED_Free (ed);
	}
}

// A building's piece for every socket the cave has; how many stood.
int SV_Kit_Spawn (const terrain_t *t)
{
	SV_Kit_Clear ();
	if (terrain_kit.value <= 0 || !t || !t->sockets || t->num_sockets <= 0 || !qcvm || !qcvm->edicts)
		return 0;
	int spawned = 0, temples = 0;
	for (int i = 0; i < t->num_sockets && kit_count < TERRAIN_MAX_SOCKETS; ++i)
	{
		const terrain_socket_t *s = &t->sockets[i];
		qmodel_t			   *mod = KitModel (s->kind);
		if (!mod)
			continue;
		edict_t *ed = ED_Alloc ();
		ed->v.classname = PR_SetEngineString ("terrain_kit");
		ed->v.model = PR_SetEngineString (kit_models[s->kind]);
		ed->v.modelindex = SV_Precache_Model (kit_models[s->kind]);
		ed->v.solid = SOLID_BSP;
		ed->v.movetype = MOVETYPE_PUSH;
		VectorCopy (mod->mins, ed->v.mins);
		VectorCopy (mod->maxs, ed->v.maxs);
		VectorSubtract (mod->maxs, mod->mins, ed->v.size);
		VectorCopy (s->pos, ed->v.origin);
		ed->v.angles[0] = 0;
		ed->v.angles[1] = s->yaw;
		ed->v.angles[2] = 0;
		SV_LinkEdict (ed, false);
		kit_piece_t *k = &kit_pieces[kit_count++];
		k->kind = s->kind;
		VectorCopy (s->pos, k->origin);
		k->yaw = s->yaw;
		float reach = 0;
		for (int a = 0; a < 3; ++a)
			reach = q_max (reach, q_max (fabsf (mod->mins[a]), fabsf (mod->maxs[a])));
		k->radius = reach * 1.7321f + 40.0f; // a cube's corner, and the player hull's half size
		if (s->kind >= TERRAIN_KIT_TEMPLE_CLOISTER && s->kind <= TERRAIN_KIT_TEMPLE_VAULT && !temples++)
			Con_Printf ("Terrain kit: temple %d at %.0f %.0f %.0f yaw %.0f\n", s->kind, s->pos[0], s->pos[1], s->pos[2], s->yaw);
		++spawned;
	}
	Con_Printf ("Terrain kit: spawned %d BSP modules\n", spawned);
	return spawned;
}

// A point (a player's origin) inside one of the pieces' solids: the hull-1 clip tree, in the piece's own yawed frame.
int SV_Kit_PointSolid (const float p[3])
{
	for (int i = 0; i < kit_count; ++i)
	{
		const kit_piece_t *k = &kit_pieces[i];
		const float		   dx = p[0] - k->origin[0], dy = p[1] - k->origin[1], dz = p[2] - k->origin[2];
		if (dx * dx + dy * dy + dz * dz > k->radius * k->radius)
			continue;
		qmodel_t *mod = KitModel (k->kind);
		if (!mod)
			continue;
		const float rad = k->yaw * (float)(M_PI / 180.0), c = cosf (rad), s = sinf (rad);
		vec3_t		local = {c * dx + s * dy, -s * dx + c * dy, dz}; // the inverse of a turn about z by yaw
		if (SV_HullPointContents (&mod->hulls[1], mod->hulls[1].firstclipnode, local) == CONTENTS_SOLID)
			return 1;
	}
	return 0;
}
