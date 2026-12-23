/*
 * The team's objective snapshot (docs/missions.md, "Objective snapshot"). The server derives it every frame from
 * its own authoritative state (sv_mission.c: hub, Karst Survey, mission variants, Titan) and sends it to each
 * pinned-protocol client as a hidden stuffed command, "//mission_obj ...", on its reliable channel: once after
 * signon, again on every change (moving targets at most every OBJ_MOVE_INTERVAL), and every OBJ_HEARTBEAT seconds.
 * A failed send is retried the next frame. The client (cl_terrain.c) keeps the last one it parsed, draws one
 * reminder line from it, and clears it on every new map. Other client code (the world markers) reads it through
 * CL_Objective_Get only. GPL-2.0-or-later.
 */
#ifndef OBJECTIVE_H
#define OBJECTIVE_H

#define OBJ_VERSION		  1
#define OBJ_MAX_TARGETS	  4
#define OBJ_ACTION_SIZE	  80
#define OBJ_MOVE_INTERVAL 0.5 // seconds between updates that only move a target
#define OBJ_MOVE_EPSILON  24.0f
#define OBJ_HEARTBEAT	  5.0  // seconds between resends of an unchanged snapshot
#define OBJ_TARGET_EXPIRE 15.0 // a client stops trusting target positions this long after the last snapshot

typedef enum
{
	OBJ_KIND_NONE,	  // nothing to do (no snapshot, or a map without an objective)
	OBJ_KIND_HUB,	  // the coop hub: pick a portal
	OBJ_KIND_SURVEY,  // Karst Survey: two glowing targets, then extraction
	OBJ_KIND_VAULTS,  // Vault Run
	OBJ_KIND_HOLDOUT, // Drill Holdout
	OBJ_KIND_WORM,	  // Worm Hunt
	OBJ_KIND_TITAN,	  // the Glacier Titan
	OBJ_KIND_CLEAR,	  // Deep Hold: clear galleries, hold big caverns, defend extraction
	OBJ_KIND_COUNT
} obj_kind_t;

typedef enum
{
	OBJ_PHASE_NONE,
	OBJ_PHASE_HUB_PICK,		  // pick a mission portal (count: missions done, total: needed for the Titan)
	OBJ_PHASE_HUB_TITAN,	  // the Titan portal is open (target: the portal)
	OBJ_PHASE_TARGETS,		  // survey: kill the glowing targets (count: dead, total 2)
	OBJ_PHASE_EXTRACT,		  // any cave: get to the extraction beacon / drop point (target: it)
	OBJ_PHASE_DONE,			  // the mission is complete (results, back to the hub)
	OBJ_PHASE_KEY_GUARDIAN,	  // vaults: kill the ogre guardian for the key
	OBJ_PHASE_KEY_GROUND,	  // vaults: take the key from the ground (target: the key)
	OBJ_PHASE_KEY_CARRIED,	  // vaults: escort the carrier to the warded knight (carrier set; targets: carrier, ward)
	OBJ_PHASE_WARD_DOWN,	  // vaults: the ward is down, kill the knight
	OBJ_PHASE_DRILL_FIND,	  // holdout: find the drill and stand by it
	OBJ_PHASE_DRILL_RUNNING,  // holdout: stay by the drill (timer: seconds left; count/total: wave/stages)
	OBJ_PHASE_DRILL_STALLED,  // holdout: nobody is near, the timer is paused
	OBJ_PHASE_WORM_HUNT,	  // worm: kill it or outlast its attacks (count/total: bursts outlasted/needed)
	OBJ_PHASE_WORM_TIMER,	  // worm: no worm came, hold out (timer)
	OBJ_PHASE_TITAN_KNEES,	  // titan: shoot both knee locks (count: broken, total 2)
	OBJ_PHASE_TITAN_LIFT,	  // titan: ride the lifts to the deck under the next relay (targets: the deck, the relay)
	OBJ_PHASE_TITAN_RELAY,	  // titan: the relay is exposed, break it
	OBJ_PHASE_TITAN_FALLEN,	  // titan: defeated
	OBJ_PHASE_CLEAR_EXPLORE,  // clear: follow the lights to uncleared caverns (count/total: holds done/3)
	OBJ_PHASE_CLEAR_HOLD,	  // clear: holding a big cavern (timer, count/total: wave/stages)
	OBJ_PHASE_CLEAR_HOLD_STALLED, // clear: nobody near the active beacon, timer paused
	OBJ_PHASE_CLEAR_FINAL_BTN, // clear: all big caverns cleared, hit the beacon button to call extraction
	OBJ_PHASE_CLEAR_EXTRACT_DEFEND, // clear: defend the extraction lift (timer, count/total: wave/stages)
	OBJ_PHASE_COUNT
} obj_phase_t;

typedef enum
{
	OBJ_TARGET_NONE,
	OBJ_TARGET_MONSTER, // a glowing objective monster (survey targets, vault guardians once hostile)
	OBJ_TARGET_EXTRACT, // the extraction beacon or the worm hunt's drop point
	OBJ_TARGET_KEY,		// the vault key on the ground
	OBJ_TARGET_CARRIER, // the player carrying the vault key (id: client slot + 1)
	OBJ_TARGET_WARD,	// the warded death knight
	OBJ_TARGET_DRILL,	// the holdout drill
	OBJ_TARGET_RELAY,	// a Titan lock or relay that can be shot now
	OBJ_TARGET_LIFT,	// the Titan deck to reach next
	OBJ_TARGET_PORTAL,	// a hub portal (the Titan's, once open)
	OBJ_TARGET_COUNT
} obj_target_type_t;

typedef struct
{
	int	  type; // obj_target_type_t
	int	  id;	// stable for the map: the server edict number (a player's: client slot + 1)
	float pos[3];
} obj_target_t;

typedef struct obj_snapshot_s
{
	int			 generation; // the server's map load counter: changes on every new map
	int			 seq;		 // the snapshot's sequence number within the generation
	int			 kind;		 // obj_kind_t
	int			 phase;		 // obj_phase_t
	int			 count, total; // progress, meaning depends on the phase (0 0 when none)
	int			 timer;		   // whole seconds left on a countdown, -1 when none
	int			 carrier;	   // client slot + 1 of the vault key's carrier, 0 none
	int			 num_targets;
	obj_target_t targets[OBJ_MAX_TARGETS];
	char		 action[OBJ_ACTION_SIZE]; // the reminder line, plain text
} obj_snapshot_t;

typedef struct
{
	int		 generation;
	unsigned cleared_mask; // bit i: room i in terrain_plan_t.rooms[] is cleared (lit)
	unsigned hold_mask;	   // bit i: room i is a big holdout cavern
	int		 active_room;  // room currently running a defense hold, or -1
	int		 extract_room; // room selected for extraction once called, or -1
	int		 guide_room;   // target room when all holds are done (final button), or -1
} room_sync_t;

// Server (sv_mission.c)
struct client_s;
void	 SV_Objective_SendToClient (struct client_s *client); // each frame after the client's datagram (sv_terrain.c)
qboolean SV_Hub_Objective (obj_snapshot_t *o);			  // sv_hub.c: a map with hub portals
qboolean SV_Giant_Objective (obj_snapshot_t *o);		  // sv_giant.c: the Glacier Titan fight

// Client (cl_terrain.c)
// The last snapshot received for this map, or NULL. targets_fresh is false once OBJ_TARGET_EXPIRE passed without
// any snapshot (positions may be stale then; the action text still stands).
const obj_snapshot_t *CL_Objective_Get (double *received_realtime, qboolean *targets_fresh);
const room_sync_t	 *CL_MissionRooms_Get (void);
void				  CL_Objective_Clear (void);
void				  CL_Objective_DrawLine (struct cb_context_s *cbx);

#endif
