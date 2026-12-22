/*
 * The coop hub: a lobby map with portals. A portal is a stock trigger_changelevel whose "map" key
 * is a reserved name from the table in sv_hub.c instead of a map. GPL-2.0-or-later.
 */
#ifndef SV_HUB_H
#define SV_HUB_H

enum
{
	SV_HUB_NOT_PORTAL, // an ordinary map name
	SV_HUB_LEVEL,	   // a portal: carry on the changelevel with the map written to `map`
	SV_HUB_HANDLED	   // a portal that did its work itself: no level change
};

void SV_Hub_Init (void);
int	 SV_Hub_Portal (const char *name, char *map, size_t size);
void SV_Hub_NewMap (void);
void SV_Hub_PrepareMissionRestart (void);
void SV_Hub_Frame (void);
int	 SV_Hub_RunActive (void);		// this level was entered from a hub portal
void SV_Hub_StartLoadout (qboolean portal); // after SV_SaveSpawnparms: a portal's level, and the hub after a run, start on terrain_hub_loadout
void SV_Hub_NewSession (void); // a new server: the mission count starts over
const char *terrain_hub_name (void); // the terrain_hub cvar: the map a finished cave or flight returns to (empty: none)

#endif
