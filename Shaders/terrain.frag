#version 460
#extension GL_ARB_separate_shader_objects : enable
#extension GL_ARB_shading_language_420pack : enable
#extension GL_GOOGLE_include_directive : enable

// Textured terrain styles (r_terrain_style 1..3). The atlas holds one row of four 64x64 tiles per
// style: 0 wall ice, 1 snow, 2 old/pillar ice, 3 emissive masks. Every lookup is a texelFetch at an
// integer texel, so sampling is nearest-neighbour by construction, at one texel per Quake unit
// like the world's own textures; the mip level is picked per pixel and capped so it stays chunky.

layout (push_constant) uniform PushConsts
{
	mat4  mvp;
	vec3  fog_color;
	float fog_density;
	float time;
	float style;
}
push_constants;

layout (set = 0, binding = 0) uniform sampler2D atlas;

layout (location = 0) in vec3 in_position;
layout (location = 1) in vec4 in_light;
layout (location = 2) flat in uvec4 in_params;
layout (location = 3) in float in_fog_frag_coord;

layout (location = 4) in float in_glint;
layout (location = 0) out vec4 out_frag_color;

#define TILE 64
#define FLAG_FULLBRIGHT 1u // prop bulbs: the vertex colour is the final colour
#define FLAG_PLAIN		2u // prop cords and trunks: lit vertex colour, no texture
#define MAT_OLDICE		2u
#define MAT_GINGER		4u // platform gun disks
#define MAT_BASALT		5u // indestructible Nordic basalt
#define MAT_CREVASSE	6u // deep translucent cyan ice
#define MAT_AGARTHA		7u // weathered basalt-ice with faint crevice glints
#define MAT_SCARRED		8u // chipped Workshop cut
#define MAT_LABMASON	15u // lab arrival masonry (the renderer remaps the fill slot here; it must not collide with a terrain material)

// Retro light steps for the workshop look, after RetroLightQuant and RLBayer4 in quakevr's
// Quake/vr/vr_retrolight.h:
//   Copyright (C) 2020-2026 Vittorio Romeo and Quake VR contributors
//   GPL-2.0-or-later (either version 2 of the License, or at your option any later version), as this engine.
// The levels are spaced by brightness (a square root: more of them in the shade, where caves live), their
// edges are softened over a share of a level (never less than the level's change across one pixel, so edges
// do not crawl), and a 4x4 ordered dither is fixed to the surface's own texel grid, so both eyes see the same
// pattern and nothing swims as the head moves; it fades out where its cells get smaller than a pixel.
#define RL_STEPS   16.0 // levels a unit of the doubled light (the old hard steps had 12, even in light; quakevr's default 16)
#define RL_SPACING 0.5	// 1: even in light, 0.5: even in brightness
#define RL_SOFT	   0.25 // edge blur, share of a level
#define RL_DITHER  0.5	// dither, in levels (quakevr's default)

float RLBayer2 (vec2 a)
{
	a = floor (a);
	return fract (dot (a, vec2 (0.5, a.y * 0.75)));
}
float RLBayer4 (vec2 a) // 0 .. 15/16 over a 4 x 4 cell
{
	return RLBayer2 (0.5 * a) * 0.25 + RLBayer2 (a);
}

// the light in levels of its brightness (its largest channel; hue kept). aa: a level's change across a pixel.
vec3 RetroLightQuant (vec3 c, float dither, float aa)
{
	const float m = max (c.r, max (c.g, c.b));
	if (m <= 1e-5)
		return c;
	const float x = pow (m, RL_SPACING) * RL_STEPS, y = x + dither, i = floor (y), f = y - i;
	const float w = min (max (RL_SOFT, aa), 1.0);
	const float q = i + smoothstep (0.5 - 0.5 * w, 0.5 + 0.5 * w, f);
	return c * (pow (max (q, 0.0) / RL_STEPS, 1.0 / RL_SPACING) / m);
}

uint Hash (uvec3 v)
{
	uint h = v.x * 0x8da6b343u ^ v.y * 0xd8163841u ^ v.z * 0xcb1ab31fu;
	h ^= h >> 15;
	h *= 0x2c1b3c6du;
	h ^= h >> 12;
	h *= 0x297a2d39u;
	h ^= h >> 15;
	return h;
}

float ValueNoise (vec3 p)
{
	const vec3	i = floor (p);
	const vec3	f = smoothstep (0.0, 1.0, p - i);
	const uvec3 c = uvec3 (ivec3 (i) + 4096);
	float		n[8];
	for (int k = 0; k < 8; ++k)
		n[k] = float (Hash (c + uvec3 (k & 1, (k >> 1) & 1, k >> 2)) & 1023u) / 1023.0;
	return mix (mix (mix (n[0], n[1], f.x), mix (n[2], n[3], f.x), f.y), mix (mix (n[4], n[5], f.x), mix (n[6], n[7], f.x), f.y), f.z);
}

vec3 Fetch (int tile, int row, ivec2 texel, int lod)
{
	const ivec2 base = ivec2 (tile * TILE, row * TILE) >> lod;
	return texelFetch (atlas, base + ((texel & (TILE - 1)) >> lod), lod).rgb;
}

// Interpolate only the enlarged fields. Wrap each tap within its tile so
// filtering never picks up an adjacent material in the atlas.
vec3 IceField (int tile, vec2 xy, int lod)
{
	vec2 q = xy / float (1 << lod) - 0.5;
	ivec2 a = ivec2 (floor (q)) * (1 << lod);
	ivec2 b = a + (1 << lod);
	vec2 f = fract (q);
	return mix (mix (Fetch (tile, 3, a, lod), Fetch (tile, 3, ivec2 (b.x, a.y), lod), f.x),
				mix (Fetch (tile, 3, ivec2 (a.x, b.y), lod), Fetch (tile, 3, b, lod), f.x), f.y);
}

vec3 IceSurface (vec3 p, vec2 uv, uint material, float cover, int lod,
				 out float gloss, out float scatter, out vec3 emit)
{
	emit = vec3 (0.0);
	// Keep the grain pixelated. Larger strata run continuously through the
	// volume, including across changes of dominant texture axis.
	vec3 chip = Fetch (2, 3, ivec2 (floor (uv)), lod);
	vec3 fine = Fetch (1, 3, ivec2 (floor (uv / 1.7)), max (0, lod - 1));
	float mass = ValueNoise (p / 387.0);
	float fold = ValueNoise (p / 141.0 + vec3 (3.7, 8.1, 0.3));
	float height = p.z - 0.21 * p.x + 0.13 * p.y + 102.0 * mass + 44.0 * fold;
	vec3 bed = vec3 (p.xy / 261.0, height / 52.0);
	float layer = ValueNoise (bed);
	float cloud = smoothstep (0.53, 0.84, layer) * smoothstep (0.22, 0.72, fold);

	// Break up recurring plate silhouettes with local shear and vary how
	// much of the fracture network is visible through the cloudy ice.
	vec2 warp = vec2 (mass, fold) * vec2 (136.0, 43.0);
	vec3 drift = IceField (1, (uv + warp) / 5.3, max (0, lod - 2));
	vec2 warped = uv + warp + (drift.rb - 0.5) * 12.0;
	vec3 plates = IceField (0, mat2 (0.93, 0.37, -0.37, 0.93) * warped / 7.6, max (0, lod - 3));
	float exposure = smoothstep (0.31, 0.72, 0.6 * fold + 0.4 * drift.g);
	float seam = (1.0 - smoothstep (0.09, 0.40, plates.g)) * exposure;
	float lip = smoothstep (0.12, 0.37, plates.g) * (1.0 - smoothstep (0.37, 0.64, plates.g)) * exposure;
	// Oblique micro-fractures: crisp integer taps along a turned axis, so walls break into small stepped
	// facets instead of soft gradients, still on the retro texel grid.
	vec2 obl = vec2 (0.8 * uv.x + 0.6 * uv.y, -0.6 * uv.x + 0.8 * uv.y);
	vec3 chips2 = Fetch (2, 3, ivec2 (floor (obl)) + ivec2 (17, 5), lod);
	vec3 plates2 = Fetch (0, 3, ivec2 (floor (obl / 2.0)) + ivec2 (9, 23), lod);
	float mseam = (1.0 - smoothstep (0.07, 0.30, plates2.g)) * smoothstep (0.35, 0.60, chips2.r) * (0.5 + 0.5 * exposure);
	float mlip = smoothstep (0.10, 0.30, plates2.g) * (1.0 - smoothstep (0.30, 0.52, plates2.g)) * (0.4 + 0.6 * exposure);
	seam = max (seam, mseam);
	lip = max (lip, 0.8 * mlip);
	float level = 0.10 * plates.r + 0.16 * drift.r + 0.10 * fine.g + 0.07 * chip.r;
	level += 0.26 * mass + 0.20 * layer + 0.13 * fold + 0.17 * cloud;
	level += 0.14 * lip - 0.26 * seam + 0.045 * (chip.b - 0.5);
	level = floor (clamp (level, 0.0, 1.0) * 31.0 + 0.5) / 31.0;
	float driftMask = mass * 0.32 + fold * 0.22 + drift.r * 0.28 + fine.r * 0.18 + chip.r * 0.06;
	float snow = smoothstep (0.56, 0.64, driftMask + 0.53 * (cover - 0.92));
	vec3 frost = vec3 (0.75,0.82,0.90) * (0.76 + floor ((fine.g + chip.r) * 4.0) * 0.043);
	vec3 base;
	if (material == MAT_BASALT)
	{
		// dark Nordic volcanic stone: chiseled cleavage, oblique strata, readable facets in flare light
		vec3 rock = Fetch (3, 3, ivec2 (floor (uv)), lod);
		float strata = ValueNoise (vec3 (p.xy / 90.0, (p.z + 0.35 * p.x - 0.2 * p.y) / 23.0));
		float bl = clamp (0.34 * rock.r + 0.22 * chip.r + 0.26 * strata + 0.20 * lip - 0.28 * seam + 0.16, 0.0, 1.0);
		bl = floor (bl * 15.0 + 0.5) / 15.0;
		base = mix (vec3 (0.085, 0.10, 0.12), vec3 (0.25, 0.28, 0.32), bl);
		base = mix (base, vec3 (0.43, 0.47, 0.52), smoothstep (0.45, 0.92, bl) * (0.35 + 0.65 * lip));
		base *= 1.0 - 0.38 * seam;
		gloss = (1.0 - snow) * (0.24 + 0.30 * lip) + snow * 0.04;
		scatter = 0.04;
	}
	else if (material == MAT_CREVASSE)
	{
		// deep saturated glacial cyan driven by 3D volume depth and subtle fracture glints (no Voronoi grid lines)
		float depth_l = clamp (0.55 * level + 0.25 * mass + 0.20 * layer - 0.15 * seam, 0.0, 1.0);
		base = mix (vec3 (0.015, 0.11, 0.24), vec3 (0.10, 0.50, 0.72), smoothstep (0.08, 0.86, depth_l));
		base = mix (base, vec3 (0.64, 0.92, 1.0), clamp (0.26 * lip + 0.52 * smoothstep (0.78, 1.0, depth_l), 0.0, 1.0));
		base *= 1.0 - 0.26 * seam;
		gloss = (1.0 - snow) * (0.58 + chip.r * 0.34 + 0.32 * lip) + snow * 0.04;
		scatter = (1.0 - snow) * (0.70 + 0.50 * depth_l);
	}
	else if (material == MAT_AGARTHA)
	{
		// ancient weathered slate-indigo basalt-ice with horizontal stone strata and sparse mineral crevice glints
		vec3 rock = Fetch (3, 3, ivec2 (floor (uv)), lod);
		float course = ValueNoise (vec3 (p.xy / 145.0, (p.z + 0.08 * p.x) / 24.0));
		float al = clamp (0.35 * level + 0.30 * rock.r + 0.25 * course + 0.15 * lip - 0.24 * seam + 0.08, 0.0, 1.0);
		al = floor (al * 19.0 + 0.5) / 19.0;
		base = mix (vec3 (0.065, 0.075, 0.15), vec3 (0.24, 0.27, 0.42), al);
		base = mix (base, vec3 (0.44, 0.49, 0.64), clamp (0.32 * lip + 0.30 * smoothstep (0.72, 1.0, al), 0.0, 1.0));
		float pocket = (plates.g < 0.15 && chip.r > 0.68 && smoothstep (0.44, 0.74, mass) > 0.2) ? 1.0 : 0.0;
		vec3 vein = mix (vec3 (0.18, 0.84, 0.78), vec3 (0.94, 0.72, 0.24), step (0.48, chip.b));
		base = mix (base, vein * 0.65, pocket * 0.85);
		emit = pocket * vein * 0.14 * (1.0 - snow);
		gloss = (1.0 - snow) * (0.30 + 0.28 * lip) + snow * 0.04;
		scatter = (1.0 - snow) * 0.20;
	}
	else if (material == MAT_SCARRED)
	{
		// excavated Workshop glacier: cold deep cuts against pale chalky frost-scarred ridges
		base = mix (vec3 (0.035, 0.10, 0.19), vec3 (0.76, 0.88, 0.94), smoothstep (0.30, 0.80, level));
		gloss = (1.0 - snow) * (0.42 + chip.r * 0.36 + 0.34 * lip) + snow * 0.04;
		scatter = (1.0 - snow) * (0.35 + 0.46 * level + cloud * 0.4);
	}
	else
	{
		base = mix (vec3 (0.045,0.105,0.19), vec3 (0.22,0.52,0.64), level);
		base = mix (base, vec3 (0.76,0.90,0.96), smoothstep (0.57, 1.0, level));
		if (material == MAT_OLDICE)
			base *= vec3 (0.66, 0.89, 1.04);
		gloss = (1.0 - snow) * (0.42 + chip.r * 0.36 + 0.34 * lip) + snow * 0.04;
		scatter = (1.0 - snow) * (0.45 + 0.46 * level + cloud * 0.5);
	}
	return mix (base, frost, snow);
}

void main ()
{
	const uint axis = in_params.x;
	const uint material = in_params.y;
	const uint flags = in_params.z;
	const vec3 p = in_position;
	if (push_constants.style < 0.0)
	{
		// World-space plan grid, independent of the current material or eye lamp.
		vec3 n = normalize (cross (dFdx (p), dFdy (p)));
		vec2 grid = abs (fract (p.xy / 128.0 + 0.5) - 0.5) * 128.0 / max (fwidth (p.xy), vec2 (1.0));
		float depth = push_constants.time - p.z;
		if (depth < 0.0 || flags != 0u)
			discard;
		vec3 base = mix (vec3 (0.08, 0.17, 0.26), vec3 (0.48, 0.85, 0.83), smoothstep (-850.0, 300.0, p.z));
		float shade = 0.52 + 0.48 * dot (n, normalize (vec3 (0.4, -0.5, 0.8)));
		base *= shade;
		base += 0.14 * abs (n.z) * (1.0 - smoothstep (0.1, 0.85, min (grid.x, grid.y)));
		out_frag_color = vec4 (depth < 10.0 ? vec3 (1.0, 0.61, 0.24) : base, 1.0);
		return;
	}
	vec2	   uv = axis == 0u ? vec2 (p.y, -p.z) : (axis == 1u ? vec2 (p.x, -p.z) : vec2 (p.x, p.y));
	// derivatives first, while every lane of the quad is still running
	const vec2 du = dFdx (uv), dv = dFdy (uv);
	const int  lod = clamp (int (floor (log2 (max (max (length (du), length (dv)), 1e-4)) + 0.25)), 0, 3);
	// push_constants.style is the style plus 16 times the light-step mode (r_terrain_lightsteps):
	// 0 smooth, 1 the old 12 hard steps, 2 retro steps (style 1 only)
	const int  packed = int (push_constants.style + 0.5);
	const int  style = clamp (packed & 15, 1, 3);
	const int  steps = (packed >> 4) & 3;
	const bool fullbright = (packed & 64) != 0;
	// the retro steps' derivatives, also while every lane is running
	const float level_aa = fwidth (pow (max (max (in_light.r, max (in_light.g, in_light.b)) * 2.0, 1e-5), RL_SPACING) * RL_STEPS);
	const int  row = style - 1;
	const ivec2 texel = ivec2 (floor (uv));

	vec3 color;
	if ((flags & FLAG_FULLBRIGHT) != 0u)
		color = in_light.rgb * 2.0;
	else
	{
		vec3 light = in_light.rgb * 2.0;
		vec3 albedo;
		int finish = packed >> 7;
		float gloss = 0.0, scatter = 0.0;
		vec3  emit = vec3 (0.0);
		if ((flags & FLAG_PLAIN) != 0u)
			albedo = vec3 (0.5);
		else if (material == MAT_LABMASON)
		{
			// Lab arrival structures. Staggered basalt courses, inset brass
			// joints and small amber survey lamps on vertical faces.
			vec2 st = uv + vec2 (48.0 * mod (floor (uv.y / 40.0), 2.0), 0.0);
			vec2 cell = mod (st, vec2 (96.0, 40.0));
			float edge = min (min (cell.x, 96.0 - cell.x), min (cell.y, 40.0 - cell.y));
			float grain = Fetch (2, row, texel, lod).g;
			float tone = float (Hash (uvec3 (ivec2 (floor (st / vec2 (96.0, 40.0))), 21)) & 63u) / 255.0;
			albedo = vec3 (0.27, 0.36, 0.43) * (0.43 + grain + tone) * mix (0.40, 1.0, smoothstep (1.0, 3.0, edge));
			if (finish > 0)
			{
				vec3 rock = Fetch (3, 3, texel, lod);
				albedo *= (0.31 + 0.60 * rock.r + 0.30 * rock.b);
				float strap = abs (mod (uv.x + 16.0, 96.0) - 48.0);
				if (axis != 2u && (strap < 5.0 || cell.y < 4.0))
				{
					albedo = vec3 (0.52, 0.31, 0.14) * (0.45 + rock.g * 0.75);
					if (strap < 2.0 && abs (cell.y - 9.0) < 2.0)
						albedo *= 1.8;
				}
				gloss = 0.12;
			}
			else if (cell.y < 3.0 && axis != 2u)
				albedo = vec3 (0.69, 0.43, 0.17);
		}
		else if (material == MAT_GINGER)
		{
			// gingerbread: baked brown with darker crumb, the odd sugar sprinkle, in every style
			const uvec2 tb = uvec2 ((texel >> lod) + 65536);
			const uint	h = Hash (uvec3 (tb, 41u + axis));
			const float g = float (h & 1023u) / 1023.0;
			albedo = g > 0.72 ? vec3 (0.40, 0.20, 0.07) : vec3 (0.58, 0.31, 0.12);
			if (g > 0.997)
				albedo = vec3 (0.96, 0.94, 0.88); // icing
			else if (g > 0.994)
				albedo = ((h >> 12) & 1u) != 0u ? vec3 (0.80, 0.12, 0.10) : vec3 (0.18, 0.55, 0.22);
		}
		else if (finish > 0)
			albedo = IceSurface (p, uv, material, in_light.a, lod, gloss, scatter, emit);
		else
		{
			int tile = material == MAT_OLDICE ? 2 : 0;
			// snow settles in world-locked clumps of 4x4 texels with ragged single-texel edges,
			// so the boundary stays chunky instead of blurring or screen-dooring
			const uvec2 tb = uvec2 ((texel >> lod) + 65536);
			const float clump = float (Hash (uvec3 (tb >> 2u, 17u + axis)) & 255u) / 255.0;
			const float grain = float (Hash (uvec3 (tb, 29u + axis)) & 255u) / 255.0;
			if (in_light.a > 0.04 + 0.66 * clump + 0.3 * grain)
				tile = 1;
			albedo = Fetch (tile, row, texel, lod);
			// the new bedrock and sub-biome materials keep their own palettes, snow or not
			if (tile != 1 && material == MAT_BASALT)
				albedo = vec3 (0.075, 0.085, 0.105) * (0.55 + 1.5 * albedo.g);
			else if (tile != 1 && material == MAT_CREVASSE)
				albedo = albedo * vec3 (0.42, 1.12, 1.30) + vec3 (0.0, 0.03, 0.06);
			else if (tile != 1 && material == MAT_AGARTHA)
				albedo = vec3 (0.12, 0.16, 0.25) * (0.5 + 1.1 * albedo.g);
			else if (tile != 1 && material == MAT_SCARRED)
				albedo = mix (albedo * vec3 (0.55, 0.85, 1.05), vec3 (0.78, 0.88, 0.94), smoothstep (0.45, 0.75, albedo.g));
			if (style == 1 && tile != 1 && material < MAT_BASALT)
			{
				// Mineral seams run across tile boundaries. Cold lower ice, oxidised upper cliffs.
				const float fold = p.z + 58.0 * sin (p.x * 0.004) + 37.0 * sin (p.y * 0.009);
				const float depth = smoothstep (-310.0, 260.0, fold);
				const float bed = abs (fract (fold / 196.0) - 0.5);
				const float seam = 1.0 - smoothstep (0.018, 0.065, bed + (clump - 0.5) * 0.026);
				albedo *= mix (vec3 (0.45, 0.90, 1.12), vec3 (1.22, 0.87, 0.70), depth);
				albedo *= 1.0 - seam * 0.58;
			}
		}
		if (style == 1 && steps == 1)
		{
			// the old look: software-Quake style light steps, on brightness only so the hue does not band
			const float level = max (max (light.r, light.g), max (light.b, 1e-4));
			light *= (floor (level * 12.0 + 0.5) / 12.0) / level;
		}
		else if (style == 1 && steps == 2)
		{
			// the dither cell is one texel of the mip in use, faded out where it gets smaller than a pixel
			const float cells = max (length (du), length (dv)) / float (1 << lod);
			const float dither = (RLBayer4 (vec2 (texel >> lod)) + (1.0 / 32.0 - 0.5)) * RL_DITHER * (1.0 - smoothstep (0.35, 0.7, cells));
			light = RetroLightQuant (light, dither, level_aa);
		}
		color = fullbright ? albedo : albedo * light;
		if (finish == 2 && !fullbright && flags == 0u)
		{
			// Cheap diffusion proxy driven by incident energy. No ray tracing.
			float energy = max (light.r, max (light.g, light.b));
			vec3 tint = (light + vec3 (0.06)) / (energy + 0.06);
			color += scatter * vec3 (0.06,0.28,0.38) * sqrt (max (energy - 0.018, 0.0));
			color += gloss * (0.35 + 0.65 * tint) * floor (in_glint * 16.0 + 0.5) / 16.0;
			color += emit;
		}
		if (material == MAT_LABMASON && axis != 2u)
		{
			vec2 stud = abs (mod (uv, vec2 (192.0, 40.0)) - vec2 (96.0, 20.0));
			color += vec3 (1.0, 0.50, 0.11) * (1.0 - smoothstep (4.0, 7.0, max (stud.x * 0.4, stud.y)));
			color += albedo * 0.14;
			if (finish > 0 && stud.x < 15.0 && stud.y < 7.0)
			{
				float bars = mod (floor (uv.x), 7.0) < 1.0 ? 0.23 : 1.0;
				color *= bars;
			}
		}

		if ((flags & FLAG_PLAIN) == 0u)
		{
			const ivec2 t0 = texel & (TILE - 1);
			if (style == 2)
			{
				// glacier: ice glows faintly from within, and patches of it carry pulsing veins
				color += albedo * vec3 (0.03, 0.08, 0.14);
				const float region = ValueNoise (p / 176.0);
				const float strength = smoothstep (0.6, 0.78, region);
				if (strength > 0.0)
				{
					const float vein = Fetch (3, row, texel, 0).r;
					const float pulse = 0.7 + 0.3 * sin (push_constants.time * 1.4 + region * 23.0);
					color += vein * strength * pulse * vec3 (0.25, 0.85, 1.0);
				}
			}
			else if (style == 3 && axis != 2u)
			{
				// Agartha: glyphs carved into some wall cells, and glowing bands at fixed depths
				const ivec2 gcell = ivec2 (floor (uv / 48.0));
				const uint	h = Hash (uvec3 (uvec2 (gcell + 8192), axis * 7u + 3u));
				const ivec2 local = texel - gcell * 48 - 8;
				float		glow = 0.0;
				vec3		tint = vec3 (1.0, 0.72, 0.25);
				if (h % 7u == 0u && all (greaterThanEqual (local, ivec2 (0))) && all (lessThan (local, ivec2 (32))))
				{
					const uint g = (h >> 8) % 3u;
					const ivec2 q = ivec2 (int (g & 1u) * 32, int (g >> 1) * 32);
					glow = texelFetch (atlas, ivec2 (3 * TILE, row * TILE) + q + local, 0).r;
					tint = ((h >> 12) & 1u) != 0u ? vec3 (0.35, 1.0, 0.8) : vec3 (1.0, 0.7, 0.25);
					glow *= 0.75 + 0.25 * sin (push_constants.time * 2.0 + float (h & 255u));
				}
				const float band_z = mod (p.z + 4096.0, 224.0);
				if (band_z < 8.0)
				{
					const ivec2 b = ivec2 ((texel.x & 31) + 32, 32 + 12 + int (band_z));
					glow = max (glow, texelFetch (atlas, ivec2 (3 * TILE, row * TILE) + b, 0).r * 0.8);
					tint = glow > 0.0 && band_z < 8.0 ? mix (tint, vec3 (0.55, 0.35, 1.0), 0.6) : tint;
				}
				color += glow * tint * 1.4;
			}
		}
	}

	const float fog = clamp (exp (-push_constants.fog_density * push_constants.fog_density * in_fog_frag_coord * in_fog_frag_coord), 0.0, 1.0);
	out_frag_color = vec4 (mix (push_constants.fog_color, color, fog), 1.0);
}
