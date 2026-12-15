/* A 64-unit occupancy grid for spans.py. Coordinates are cell centres. */
#include "terrain.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main (int argc, char **argv)
{
	if (argc != 3)
		return 2;
	const int32_t size[] = {10, 10, 5}, origin[] = {-2560, -2560, -1280};
	terrain_t *t = Terrain_Create (origin, size, (uint32_t)atoi (argv[1]));
	const unsigned features = KARST_FULL_ALL | KARST_GLACIER_VIADUCT | (!strcmp (argv[2], "wide") ? KARST_GLACIER_ATRIUM : 0);
	Terrain_GenerateKarstGlacier (t, terrain_relief_defaults, features);
	for (int x = 2; x < 320; x += 4)
		for (int y = 2; y < 320; y += 4)
			for (int z = 2; z < 160; z += 4)
				putchar (Terrain_Sample (t, x, y, z, NULL) > 0);
	Terrain_Free (t);
	return ferror (stdout) ? 1 : 0;
}
