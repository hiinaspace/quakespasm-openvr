/*
 * A minimal MCAP writer, see telemetry_mcap.h. Little-endian integers, strings as uint32 length plus
 * bytes, every record as opcode (uint8) plus content length (uint64) plus content.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "telemetry_mcap.h"
#include <stdlib.h>
#include <string.h>

enum
{
	OP_HEADER = 0x01,
	OP_FOOTER = 0x02,
	OP_SCHEMA = 0x03,
	OP_CHANNEL = 0x04,
	OP_MESSAGE = 0x05,
	OP_METADATA = 0x0C,
	OP_DATA_END = 0x0F
};

static const uint8_t magic[8] = {0x89, 'M', 'C', 'A', 'P', 0x30, '\r', '\n'};

static void Put (mcap_writer_t *w, const void *p, size_t n)
{
	if (n && fwrite (p, 1, n, w->f) == n)
		w->bytes += n;
}

static void Put8 (mcap_writer_t *w, uint8_t v)
{
	Put (w, &v, 1);
}

static void Put16 (mcap_writer_t *w, uint16_t v)
{
	uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
	Put (w, b, 2);
}

static void Put32 (mcap_writer_t *w, uint32_t v)
{
	uint8_t b[4];
	for (int i = 0; i < 4; ++i)
		b[i] = (uint8_t)(v >> (8 * i));
	Put (w, b, 4);
}

static void Put64 (mcap_writer_t *w, uint64_t v)
{
	uint8_t b[8];
	for (int i = 0; i < 8; ++i)
		b[i] = (uint8_t)(v >> (8 * i));
	Put (w, b, 8);
}

static void PutStr (mcap_writer_t *w, const char *s)
{
	const size_t n = s ? strlen (s) : 0;
	Put32 (w, (uint32_t)n);
	Put (w, s, n);
}

static uint64_t StrSize (const char *s)
{
	return 4 + (s ? strlen (s) : 0);
}

static void Record (mcap_writer_t *w, uint8_t op, uint64_t len)
{
	Put8 (w, op);
	Put64 (w, len);
}

mcap_writer_t *Mcap_Open (const char *path, const char *profile, const char *library)
{
	FILE *f = fopen (path, "wb");
	if (!f)
		return NULL;
	mcap_writer_t *w = (mcap_writer_t *)calloc (1, sizeof (*w));
	if (!w)
	{
		fclose (f);
		return NULL;
	}
	w->f = f;
	setvbuf (f, NULL, _IOFBF, 1 << 18);
	w->next_schema = 1;
	w->next_channel = 1;
	Put (w, magic, sizeof (magic));
	Record (w, OP_HEADER, StrSize (profile) + StrSize (library));
	PutStr (w, profile);
	PutStr (w, library);
	return w;
}

uint16_t Mcap_AddChannel (mcap_writer_t *w, const char *topic, const char *schema_name, const char *json_schema)
{
	if (!w || w->next_channel >= 64)
		return 0;
	const uint16_t schema = w->next_schema++;
	const uint64_t data_len = json_schema ? strlen (json_schema) : 0;
	Record (w, OP_SCHEMA, 2 + StrSize (schema_name) + StrSize ("jsonschema") + 4 + data_len);
	Put16 (w, schema);
	PutStr (w, schema_name);
	PutStr (w, "jsonschema");
	Put32 (w, (uint32_t)data_len);
	Put (w, json_schema, data_len);
	const uint16_t channel = w->next_channel++;
	Record (w, OP_CHANNEL, 2 + 2 + StrSize (topic) + StrSize ("json") + 4);
	Put16 (w, channel);
	Put16 (w, schema);
	PutStr (w, topic);
	PutStr (w, "json");
	Put32 (w, 0); // empty metadata map
	return channel;
}

void Mcap_Metadata (mcap_writer_t *w, const char *name, const char *const *keys, const char *const *values, int count)
{
	if (!w)
		return;
	uint64_t map = 0;
	for (int i = 0; i < count; ++i)
		map += StrSize (keys[i]) + StrSize (values[i]);
	Record (w, OP_METADATA, StrSize (name) + 4 + map);
	PutStr (w, name);
	Put32 (w, (uint32_t)map);
	for (int i = 0; i < count; ++i)
	{
		PutStr (w, keys[i]);
		PutStr (w, values[i]);
	}
}

void Mcap_Message (mcap_writer_t *w, uint16_t channel, uint64_t log_time_ns, const void *data, size_t len)
{
	if (!w || !channel || channel >= 64)
		return;
	Record (w, OP_MESSAGE, 2 + 4 + 8 + 8 + (uint64_t)len);
	Put16 (w, channel);
	Put32 (w, w->seq[channel]++);
	Put64 (w, log_time_ns);
	Put64 (w, log_time_ns);
	Put (w, data, len);
	++w->messages;
}

void Mcap_Flush (mcap_writer_t *w)
{
	if (w && w->f)
		fflush (w->f);
}

void Mcap_Close (mcap_writer_t *w)
{
	if (!w)
		return;
	Record (w, OP_DATA_END, 4);
	Put32 (w, 0);
	Record (w, OP_FOOTER, 8 + 8 + 4);
	Put64 (w, 0); // no summary section
	Put64 (w, 0);
	Put32 (w, 0);
	Put (w, magic, sizeof (magic));
	fclose (w->f);
	free (w);
}
