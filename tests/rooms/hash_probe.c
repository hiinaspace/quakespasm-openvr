/* Terrain hashes of the existing recipes, for the before/after proof that the room templates change nothing.
 * Usage: hash_probe [seed ...]   (default 1 8 20 42 80)
 * Prints "recipe seed shell hash" for recipes 7 (drgbox 7x7x4 and drgbig 10x10x5), 6, 5, 4, 3 (drgbox). */
#include "terrain.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t Gen (int recipe, uint32_t seed, const int32_t size[3])
{
	int32_t origin[3];
	for (int i = 0; i < 3; ++i)
		origin[i] = -size[i] * TERRAIN_CHUNK_UNITS / 2;
	terrain_t *t = Terrain_Create (origin, size, seed);
	int vault[VAULT_PARAM_COUNT];
	for (int i = 0; i < VAULT_PARAM_COUNT; ++i)
		vault[i] = terrain_vault_defaults[i];
	if (recipe == 7)
		Terrain_GenerateKarstGlacier (t, terrain_relief_defaults, KARST_FULL_ALL);
	else if (recipe == 6)
		Terrain_GenerateKarstVaults (t, terrain_relief_defaults, KARST_FULL_ALL, vault);
	else if (recipe == 5)
		Terrain_GenerateKarstFull (t, terrain_relief_defaults, KARST_FULL_ALL);
	else if (recipe == 4)
		Terrain_GenerateKarstSlices (t, terrain_relief_defaults);
	else
		Terrain_GenerateKarstSlices (t, NULL);
	const uint64_t h = Terrain_Hash (t);
	Terrain_Free (t);
	return h;
}

int main (int argc, char **argv)
{
	uint32_t seeds[64] = {1, 8, 20, 42, 80};
	int		 n = 5;
	if (argc > 1)
		for (n = 0; n < argc - 1 && n < 64; ++n)
			seeds[n] = (uint32_t)atoi (argv[n + 1]);
	const int32_t box[3] = {7, 7, 4}, big[3] = {10, 10, 5};
	for (int i = 0; i < n; ++i)
	{
		printf ("7 %u drgbox %016" PRIx64 "\n", seeds[i], Gen (7, seeds[i], box));
		printf ("7 %u drgbig %016" PRIx64 "\n", seeds[i], Gen (7, seeds[i], big));
		printf ("6 %u drgbox %016" PRIx64 "\n", seeds[i], Gen (6, seeds[i], box));
		printf ("5 %u drgbox %016" PRIx64 "\n", seeds[i], Gen (5, seeds[i], box));
		printf ("4 %u drgbox %016" PRIx64 "\n", seeds[i], Gen (4, seeds[i], box));
		printf ("3 %u drgbox %016" PRIx64 "\n", seeds[i], Gen (3, seeds[i], box));
		fflush (stdout);
	}
	return 0;
}
