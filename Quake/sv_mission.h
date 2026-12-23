/*
 * Mission variants for the coop hub (sv_mission.c, docs/missions.md): each hub portal row in sv_hub.c
 * names one, and this file runs its objective on top of the Karst Survey's targets and beacon (vaults,
 * holdout) or on a plain sphere-carved cave (worm hunt). Engine code only, stock progs.dat.
 * GPL-2.0-or-later.
 */
#ifndef SV_MISSION_H
#define SV_MISSION_H

typedef enum
{
	MISSION_NONE,	 // no variant: a cave started any other way behaves as before
	MISSION_SURVEY,	 // the Karst Survey as it was (two targets, then extraction)
	MISSION_VAULTS,	 // key loop: O1's guardian drops a key, O2's guardian is warded until the key comes
	MISSION_HOLDOUT, // start a drill in a gallery of a larger cave and hold the area until it is through
	MISSION_WORM,	 // a plain sphere-carved cave: kill the worm or outlast its attacks, then return
	MISSION_CLEAR,	 // Deep Hold: 3 big holdout caverns + quick-clear galleries + furthest-room extraction defense
	MISSION_COUNT
} mission_type_t;

void		SV_Mission_Init (void);
void		SV_Mission_Prepare (int type); // a hub portal: the next level is this variant (sets its cvars)
void		SV_Mission_NewMap (void);	   // SV_Terrain_NewMap, before the cave is made: the pending variant goes live
int			SV_Mission_Type (void);		   // the live variant, MISSION_NONE outside one
const char *SV_Mission_Name (void);		   // its name for telemetry ("none" outside one)
qboolean	SV_Mission_KarstMap (const char *map); // a shell map other than drgbox that gets a Karst recipe (drgbig, drgtall)
// The Karst mission's targets and beacon exist (while the map loads). A variant may set its own targets:
// the director's objective field and its goto/kill commands follow whatever is written back.
#define UTW_LIFT_MODEL "progs/utw/lift.mdl"
void SV_Mission_ExpeditionSites (const float pump[3], const float cache[3]);
void		SV_Mission_KarstActivated (int targets[2], int beacon);
void		SV_Mission_PlainActivated (const float start[3]); // a plain drg* cave's entities are placed
unsigned	SV_Mission_Gate (unsigned dead);					 // the defeated-target mask the variant lets the mission see
const char *SV_Mission_Message (unsigned dead, qboolean is_near);	 // a variant's own objective text, or NULL
qboolean	SV_Mission_WantsImpacts (void);			 // the explosion sniffer should report bullet and nail hits too
void		SV_Mission_Impact (const float pos[3]); // a broadcast explosion, bullet or nail hit at pos
void		SV_Mission_MeleeCheck (edict_t *player, const float eye[3], const float forward[3]); // axe/LG button check
void		SV_Mission_Frame (void);							 // once a server frame, before entities think

#endif
