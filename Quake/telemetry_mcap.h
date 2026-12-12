/*
 * A minimal MCAP writer (https://mcap.dev/spec): magic, Header, Schema and Channel records, Message
 * records, DataEnd, Footer, magic. No chunks, no compression, no summary section and CRCs of 0, all of
 * which the spec allows. Any MCAP reader opens a closed file; a file from a killed process ends without
 * DataEnd/Footer, and a streaming reader reads it up to the last whole record (docs/telemetry.md).
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#ifndef TELEMETRY_MCAP_H
#define TELEMETRY_MCAP_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

typedef struct mcap_writer_s
{
	FILE	*f;
	uint16_t next_schema, next_channel;
	uint32_t seq[64];
	uint64_t messages, bytes;
} mcap_writer_t;

// Opens (creates) path and writes the magic and the Header. NULL when the file cannot be created.
mcap_writer_t *Mcap_Open (const char *path, const char *profile, const char *library);
// A Schema (encoding "jsonschema", the given JSON schema text) and a Channel (message encoding "json") on it.
// Returns the channel id (from 1), 0 on failure.
uint16_t Mcap_AddChannel (mcap_writer_t *w, const char *topic, const char *schema_name, const char *json_schema);
// A Metadata record: name plus key/value pairs (keys[i], values[i]).
void Mcap_Metadata (mcap_writer_t *w, const char *name, const char *const *keys, const char *const *values, int count);
void Mcap_Message (mcap_writer_t *w, uint16_t channel, uint64_t log_time_ns, const void *data, size_t len);
void Mcap_Flush (mcap_writer_t *w);
// DataEnd, Footer (no summary), magic; closes and frees.
void Mcap_Close (mcap_writer_t *w);

#endif
