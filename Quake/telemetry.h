/*
 * Playtest telemetry (telemetry.c, docs/telemetry.md): every server map and every client session is
 * written to an MCAP file under <gamedir>/sessions/<stamp>/ with JSON messages on a few topics.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#ifndef TELEMETRY_H
#define TELEMETRY_H

struct edict_s;
struct client_s;

/* A growable JSON object being written: TJ_Begin opens it with "type" and "t", the TJ_* calls add
   fields, and the event functions below close and write it. */
typedef struct tel_json_s
{
	char *b;
	int	  len, cap;
} tel_json_t;

void TJ_Add (tel_json_t *j, const char *fmt, ...) FUNC_PRINTF (2, 3);
void TJ_Str (tel_json_t *j, const char *key, const char *value);
void TJ_Int (tel_json_t *j, const char *key, long value);
void TJ_Num (tel_json_t *j, const char *key, double value, int digits);
void TJ_Vec (tel_json_t *j, const char *key, const float v[3], int digits);

void Tel_Init (void);
void Tel_Shutdown (void); // closes every open file (quit)

/* Server side */
int			Tel_SvActive (void);
void		Tel_SvMapStart (void);				  // end of SV_SpawnServer
void		Tel_SvMapEnd (const char *why);		  // a new map is about to spawn, or the server shuts down
void		Tel_SvFrame (const double split_ms[5]); // end of Host_ServerFrame: total, clients, physics, finish, send
tel_json_t *Tel_SvEventBegin (const char *type);  // NULL when nothing records
void		Tel_SvEventEnd (tel_json_t *j);		  // closes the object and writes it to /server/events
void		Tel_SvDirectorRecord (const char *json); // a director jsonl record (without its closing brace)
void		Tel_SvPlayerDamage (struct edict_s *ent); // SV_WriteDamageToMessage, before dmg_take is cleared
void		Tel_SvTouchBegin (struct edict_s *touch, struct edict_s *ent); // around a trigger touch (pickups)
void		Tel_SvTouchEnd (struct edict_s *touch, struct edict_s *ent);
void		Tel_SvQueueOverflow (struct client_s *client, const char *what, int count, unsigned msec, unsigned duration);
void		Tel_SvQueueDiscard (struct client_s *client, int commands); // quietly dropped while the survey is complete
double		Tel_SvFrameMs (void); // the last server frame's length including telemetry (sv_framestats)

/* Client side */
void Tel_ClFrame (void);	  // once a host frame on a client
void Tel_ClSignon (void);	  // signon complete: a map is loaded
void Tel_ClConnecting (void); // a connection is being made (CL_EstablishConnection)
void Tel_ClReconnect (void);  // the server changes level (Host_Reconnect_f): next map's demo
void Tel_ClDisconnect (void);

#endif
