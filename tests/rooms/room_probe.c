#include "terrain_rooms.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
int main (int argc, char **argv)
{
	const int kind = argc > 1 ? atoi (argv[1]) : 1;
	const unsigned variant = argc > 2 ? (unsigned)atoi (argv[2]) : 0;
	const int32_t size[3] = {10, 10, 5};
	int32_t origin[3];
	for (int i = 0; i < 3; ++i)
		origin[i] = -size[i] * TERRAIN_CHUNK_UNITS / 2;
	terrain_t *t = Terrain_Create (origin, size, 1);
	const double at[3] = {0, 0, -200};
	terrain_room_t r;
	clock_t c0 = clock ();
	const int ok = Terrain_GenerateGlacierRoom (t, kind, variant, at, NULL, &r);
	printf ("ok %d  %.0f ms  hash %016" PRIx64 " radius %.0f\n", ok, (clock () - c0) * 1000.0 / CLOCKS_PER_SEC, Terrain_Hash (t), r.radius);
	for (int i = 0; i < ROOM_PT_COUNT; ++i)
		if (r.have_point[i])
			printf ("pt %d %.0f %.0f %.0f\n", i, r.point[i][0], r.point[i][1], r.point[i][2]);
	for (int i = 0; i < r.num_traps; ++i)
		printf ("trap %.0f %.0f %.0f\n", r.trap[i][0], r.trap[i][1], r.trap[i][2]);
	return 0;
}
