<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "perDrawDataInc.shader" />
	<texture slot = "6" name = "s_probePool" viewType = "3d" />
	<texture slot = "16" name = "s_probeL1" viewType = "3d" />
	<texture slot = "15" name = "s_probeIndirection" viewType = "3d" />
	<texture slot = "18" name = "s_probeVisibility" viewType = "3duint" />
	<define name = "ProbeGIDensity" val="0,1" />
	<source>
	<!--

#ifndef PROBE_GI_SHADER
#define PROBE_GI_SHADER

// Baked diffuse global illumination from a sparse light probe brick pool.
//
// The bake stores, per probe, the irradiance arriving there divided by pi, expanded in spherical
// harmonics up to band one (L1). A brick is 8x8x8 probes and the pool keeps it as a bordered
// 10x10x10 slab of RGBA16F texels (see ToolKit/Resources/ProbeBrickPool.h): rgb is the DC term and
// a positive alpha marks a probe that carries a value; any other probe is dropped instead of being
// read as black.
//
// Three 3D textures carry the pool: the brick slabs (slot 6), the L1 term (slot 16: RGBA8, three
// slabs per brick, one per colour channel, each the channel's L1 vector over its DC term) and one
// R32F table saying which slab holds a brick (slot 15). Zero means the brick is empty and the pixel
// falls back to the sky; that is the sparseness the pool exists for.
//
// The L1 sampler sits past the sixteen units a GL ES 3.0 fragment shader is guaranteed, which only
// bounds how many samplers it declares, not their unit numbers (the combined range is 32). Slots 2
// and 3 belong to the skinning samplers of the vertex stage (s_blendWeights, s_skinningPose); a
// sampler3D sharing unit 2 with the sampler2D there made WebGL refuse every draw of the program
// ("Two textures of different types use the same sampler location").
//
// The table is two levels deep (PackProbeIndirection in ProbeBrickPool.h), read as a linear array
// laid into the 3D texture. A base brick's entry is (slot + 1) * 4 for a brick read as it is, or
// header * 4 + depth for a refined one: the header is the brick's own slab, and the n^3 entries
// after it (n = 3^depth) name, per cell of the base brick, the finest brick covering it as
// (slot + 1) * 4 + level. Each level divides the spacing by three; a finer brick is an ordinary
// bordered slab in the same pool, read with the same code on its own, finer lattice. Where the
// lattice is fine is the bake's decision; the lookup reads whatever level covers the pixel.
//
// The samplers are NEAREST and the eight taps are weighted by hand, because an uncovered tap has to
// be dropped and the rest renormalised, which a hardware filter could not do.
//
// A fourth texture (slot 18, RGBA32UI, laid out like the pool) holds each probe's neighbour
// visibility: for every step to one of its 26 lattice neighbours, how far along it the first surface
// stands, 4 bits each. A tap is weighted by whether the pixel lies in front of what its probe sees
// (ProbeVisibility below), so a wall thinner than a cell stops the light without the lattice being
// refined down to it. A hidden tap keeps a tiny weight, never zero: a cell whose every probe is
// hidden reads plain trilinear again instead of the sky. It is an unsigned integer texture because
// the bits must come back exact; GL ES 3.0 / WebGL 2 read it through a usampler3D with texelFetch,
// and an unbound slot gets an unsigned dummy (Renderer::GetDefaultTexture), since WebGL refuses a
// float texture behind a usampler.

TK_SAMPLER_BINDING(6) uniform sampler3D s_probePool;
TK_SAMPLER_BINDING(16) uniform sampler3D s_probeL1;
TK_SAMPLER_BINDING(15) uniform sampler3D s_probeIndirection;
TK_SAMPLER_BINDING(18) uniform highp usampler3D s_probeVisibility;

const int PROBE_BRICK_PROBES = 8;
const int PROBE_BRICK_SLAB   = 10;
const int PROBE_BRICK_BORDER = 1;

// How far the lookup moves along the geometric normal before it samples, in cells of the level that
// covers the surface: ProbeNormalOffset in ProbeBrickPool.h, which explains why it is zero. Kept as a
// constant so the shift can be tried again without touching the lookup.
const float PROBE_NORMAL_OFFSET = 0.0;

// Compiles the shifted second lookup in. With the offset at zero that lookup lands on the point the
// first one read and returns the same answer, so it stays out: it cost 2.9 ms of a 33.7 ms forward
// pass on unity-horror-mantion (Radeon 660M) for an identical image. Set it to 1 together with a
// non zero PROBE_NORMAL_OFFSET.
#define PROBE_NORMAL_SHIFT 0

// Neighbour visibility, ProbeVisibility* in ProbeBrickPool.h: the normal shift of the test point and
// the ramp width, in cells of the level, the weight a hidden tap keeps, and the hit distance steps.
const float PROBE_VISIBILITY_NORMAL_BIAS = 0.0;
const float PROBE_VISIBILITY_BAND        = 0.1;
const float PROBE_VISIBILITY_MIN_WEIGHT  = 1.0e-4;
const float PROBE_VISIBILITY_STEPS       = 15.0;

// The level a pixel read, for the ProbeGIDensity view: -1 when it read nothing. Only that variant
// writes it, so every other build carries no trace of the view.
#ifndef ProbeGIDensity
#define ProbeGIDensity 0
#endif

#if ProbeGIDensity
int g_probeGILevel = -1;
#endif

// LevelSplit (3) to the power `exponent`, 0..3.
int ProbeLevelScale(int exponent)
{
	return exponent == 0 ? 1 : (exponent == 1 ? 3 : (exponent == 2 ? 9 : 27));
}

// One entry of the indirection table, which is a linear array laid into the 3D texture.
int ProbeIndirectionAt(int index)
{
	ivec3 size = textureSize(s_probeIndirection, 0);
	ivec3 texel = ivec3(index % size.x, (index / size.x) % size.y, index / (size.x * size.y));
	return int(texelFetch(s_probeIndirection, texel, 0).r + 0.5);
}

// The base table entry of a brick of the base lattice.
int ProbeBaseEntry(ivec3 brick, ivec3 grid)
{
	ivec3 bricks = grid / PROBE_BRICK_PROBES;
	return ProbeIndirectionAt((brick.z * bricks.y + brick.y) * bricks.x + brick.x);
}

// Finds the slab that answers for `uvw` (clamped to the box), its level and its brick on that
// level's lattice. The slab is picked by the nearest probe, so a two tap block straddling a brick
// face is read from the slab owning the near side, the far tap being its border. When the nearest
// probe's brick is empty any corner's brick serves: the other corners are one probe away, inside its
// border. Returns false when no brick around the point is held.
bool ProbeLocate(vec3 uvw, vec3 baseRes, out int slot, out int level, out ivec3 brick)
{
	ivec3 grid = ivec3(baseRes);
	vec3 q = clamp(uvw * baseRes - 0.5, vec3(0.0), baseRes - 1.0);
	ivec3 cellIndex = ivec3(floor(q));
	ivec3 nearest = clamp(ivec3(round(q)), ivec3(0), grid - 1);

	brick = nearest / ivec3(PROBE_BRICK_PROBES);
	int code = ProbeBaseEntry(brick, grid);
	bool viaCorner = false;
	for (int i = 0; i < 8 && code <= 0; ++i)
	{
		ivec3 corner = clamp(cellIndex + ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1), ivec3(0), grid - 1);
		ivec3 cornerBrick = corner / ivec3(PROBE_BRICK_PROBES);
		int cornerCode = ProbeBaseEntry(cornerBrick, grid);
		if (cornerCode > 0)
		{
			brick = cornerBrick;
			code = cornerCode;
			viaCorner = true;
		}
	}

	slot = code >> 2;
	level = 0;
	if (code <= 0)
	{
		return false;
	}

	// A refined base brick hands the point to the finest brick covering it; a brick reached through
	// the corner fallback is read at its own level, the point being outside it.
	int depth = code & 3;
	if (depth > 0)
	{
		int table = code >> 2;
		slot = ProbeIndirectionAt(table) >> 2;
		if (!viaCorner)
		{
			int n = ProbeLevelScale(depth);
			vec3 t = (uvw * baseRes / float(PROBE_BRICK_PROBES) - vec3(brick)) * float(n);
			ivec3 c = clamp(ivec3(floor(t)), ivec3(0), ivec3(n - 1));
			int entry = ProbeIndirectionAt(table + 1 + (c.z * n + c.y) * n + c.x);
			slot = entry >> 2;
			level = entry & 3;
			if (level > 0)
			{
				int scale = ProbeLevelScale(level);
				brick = brick * scale + c / (n / scale);
			}
		}
	}

	return slot > 0;
}

// What a probe's L1 term does to its DC term for a surface facing the world normal n, per channel.
// The texture holds each channel's L1 vector over its DC term, divided by ProbeL1RatioMax and
// written as 128 + 127 * s; with that scale the evaluation is DC * (1 + 2 * dot(s, n)).
vec3 ProbeL1Factor(ivec3 l1R, ivec3 l1G, ivec3 l1B, ivec3 slabTexel, vec3 n, float strength)
{
	const float scale = 255.0 / 127.0;
	const float bias = 128.0 / 127.0;
	vec3 r = texelFetch(s_probeL1, l1R + slabTexel, 0).xyz * scale - bias;
	vec3 g = texelFetch(s_probeL1, l1G + slabTexel, 0).xyz * scale - bias;
	vec3 b = texelFetch(s_probeL1, l1B + slabTexel, 0).xyz * scale - bias;
	return vec3(1.0) + (2.0 * strength) * vec3(dot(r, n), dot(g, n), dot(b, n));
}

// Inverse hit distance, in steps, of the direction toward `step` (each component -1, 0 or 1): a hit
// is read at the middle of its 1/15 bin, an open direction (code 15) as zero.
float ProbeVisibilityInverse(uvec4 words, ivec3 step)
{
	int index = (step.x + 1) + 3 * (step.y + 1) + 9 * (step.z + 1);
	index -= index > 13 ? 1 : 0;
	uint code = (words[index >> 3] >> uint((index & 7) * 4)) & 15u;
	return code >= 15u ? 0.0 : PROBE_VISIBILITY_STEPS / (float(code) + 0.5);
}

// How much a probe sees of a point `offset` cells away, 0..1 (ProbeVisibilityWeight in
// ProbeBrickPool.cpp). The offset is projected onto the cube of the probe's neighbours; the four
// steps around that point on its face are blended as inverse distances, which is exact for a plane,
// and the point is hidden when it lies past that distance.
float ProbeVisibility(uvec4 words, vec3 offset)
{
	vec3 a = abs(offset);
	float extent = max(a.x, max(a.y, a.z));
	if (extent <= 1.0e-5)
	{
		return 1.0;
	}

	int major = (a.x >= a.y && a.x >= a.z) ? 0 : (a.y >= a.z ? 1 : 2);
	ivec3 s = ivec3(offset.x < 0.0 ? -1 : 1, offset.y < 0.0 ? -1 : 1, offset.z < 0.0 ? -1 : 1);
	ivec3 axis = ivec3(0);
	ivec3 stepI = ivec3(0);
	ivec3 stepJ = ivec3(0);
	float u;
	float v;
	if (major == 0)
	{
		axis.x = s.x; stepI.y = s.y; stepJ.z = s.z; u = a.y; v = a.z;
	}
	else if (major == 1)
	{
		axis.y = s.y; stepI.z = s.z; stepJ.x = s.x; u = a.z; v = a.x;
	}
	else
	{
		axis.z = s.z; stepI.x = s.x; stepJ.y = s.y; u = a.x; v = a.y;
	}
	u /= extent;
	v /= extent;

	float inv = mix(mix(ProbeVisibilityInverse(words, axis), ProbeVisibilityInverse(words, axis + stepI), u),
	                mix(ProbeVisibilityInverse(words, axis + stepJ), ProbeVisibilityInverse(words, axis + stepI + stepJ), u),
	                v);
	float hit = inv > 1.0e-6 ? 1.0 / inv : 1.0e6;
	return clamp((hit - extent) / PROBE_VISIBILITY_BAND + 0.5, 0.0, 1.0);
}

ivec3 ProbeL1SlabOrigin(int slab)
{
	ivec3 l1Bricks = textureSize(s_probeL1, 0) / PROBE_BRICK_SLAB;
	return ivec3(slab % l1Bricks.x, (slab / l1Bricks.x) % l1Bricks.y, slab / (l1Bricks.x * l1Bricks.y)) *
	       PROBE_BRICK_SLAB;
}

// Returns E / pi at worldPos for the world normal n. Writes the volume weight the caller uses to
// blend the probe against the sky: zero outside the box and where the pool has nothing to read.
//
// geoNormal is the interpolated surface normal, not the normal mapped one: it decides where the
// lookup moves, and a perturbed normal would move it per texel of the normal map.
vec3 ProbeIrradiance(vec3 worldPos, vec3 n, vec3 geoNormal, out float weight)
{
	weight = 0.0;
	if (perDraw._drawCommand.probeParams.x < 0.5)
	{
		return vec3(0.0);
	}

	vec4 probeMin = perDraw._drawCommand.probeMin;
	vec4 probeMax = perDraw._drawCommand.probeMax;
	vec3 baseRes = max(perDraw._drawCommand.probeRes.xyz, vec3(1.0));

	mat4 invTransform = mat4(perDraw._drawCommand.probeInvT0,
	                         perDraw._drawCommand.probeInvT1,
	                         perDraw._drawCommand.probeInvT2,
	                         perDraw._drawCommand.probeInvT3);

	vec3 size = max(probeMax.xyz - probeMin.xyz, vec3(1e-5));
	vec3 local = (invTransform * vec4(worldPos, 1.0)).xyz;
	vec3 uvw = (local - probeMin.xyz) / size;

	// Fade over half a cell at the boundary so the hand off to the sky does not step, measured in
	// cells of the axis it belongs to.
	vec3 edgeCells = min(uvw, 1.0 - uvw) * baseRes;
	float edge = clamp(2.0 * min(min(edgeCells.x, edgeCells.y), edgeCells.z), 0.0, 1.0);
	if (edge <= 0.0)
	{
		return vec3(0.0);
	}

	// The shift is in cells of the level covering the surface, so the level is found first at the
	// surface, then again where the shift lands; the second answer is the one read.
	int slot;
	int level;
	ivec3 brick;
	if (!ProbeLocate(clamp(uvw, 0.0, 1.0), baseRes, slot, level, brick))
	{
		return vec3(0.0);
	}

#if PROBE_NORMAL_SHIFT
	vec3 nLocal = normalize((invTransform * vec4(geoNormal, 0.0)).xyz);
	vec3 levelCell = size / (baseRes * float(ProbeLevelScale(level)));
	float shift = PROBE_NORMAL_OFFSET * min(levelCell.x, min(levelCell.y, levelCell.z));
	vec3 clamped = clamp((local + nLocal * shift - probeMin.xyz) / size, 0.0, 1.0);
	if (!ProbeLocate(clamped, baseRes, slot, level, brick))
	{
		return vec3(0.0);
	}
#else
	vec3 clamped = clamp(uvw, 0.0, 1.0);
#endif

	vec3 res = baseRes * float(ProbeLevelScale(level));
	ivec3 grid = ivec3(res);
	ivec3 brickOrigin = brick * PROBE_BRICK_PROBES;
	vec3 q = clamp(clamped * res - 0.5, vec3(0.0), res - 1.0);
	ivec3 cellIndex = ivec3(floor(q));
	if (level > 0)
	{
		// A finer brick only holds its own probes and a one probe border.
		cellIndex = clamp(cellIndex, brickOrigin - 1, brickOrigin + PROBE_BRICK_PROBES - 1);
	}

	vec3 frac = clamp(q - vec3(cellIndex), 0.0, 1.0);

	ivec3 poolBricks = textureSize(s_probePool, 0) / PROBE_BRICK_SLAB;
	int slotIndex = slot - 1;
	ivec3 origin = ivec3(slotIndex % poolBricks.x,
	                     (slotIndex / poolBricks.x) % poolBricks.y,
	                     slotIndex / (poolBricks.x * poolBricks.y)) *
	               PROBE_BRICK_SLAB;

	// The point the visibility test measures from: the surface point in lattice cells of the level,
	// moved PROBE_VISIBILITY_NORMAL_BIAS cells along the geometric normal. Unclamped, so a pixel past
	// the last probe layer keeps its true offset from the edge probe the taps clamp to.
	vec3 nCell = (invTransform * vec4(geoNormal, 0.0)).xyz * res / size;
	float nCellLength = length(nCell);
	nCell = nCellLength > 1.0e-6 ? nCell / nCellLength : vec3(0.0);
	vec3 qVisibility = uvw * res - 0.5 + nCell * PROBE_VISIBILITY_NORMAL_BIAS;

	// The directional term uses the shading normal: the coefficients were traced in world space.
	float l1Strength = perDraw._drawCommand.probeParams.w;
	ivec3 l1R = ProbeL1SlabOrigin(slotIndex * 3);
	ivec3 l1G = ProbeL1SlabOrigin(slotIndex * 3 + 1);
	ivec3 l1B = ProbeL1SlabOrigin(slotIndex * 3 + 2);

	// Trilinear over the eight corners, dropping the probes that carry no value and renormalising
	// what is left, so an empty probe acts as an absent one rather than as a black one. Each tap is
	// also weighted by how much its probe sees of the surface.
	//
	// Probe zones (ProbeZone.h): a covered tap's alpha is its zone id plus one, and an object reads the
	// taps of its own zone only. While it changes zone it reads the old and the new one, zoneBlend of
	// the way. Its taps are summed apart; a cell without one falls back to every tap rather than to the
	// sky. A zoneFrom of zero is an object no zone filters.
	float zoneFrom = perDraw._drawCommand.probeRes.w;
	float zoneTo = perDraw._drawCommand.probeMin.w;
	float zoneBlend = perDraw._drawCommand.probeMax.w;
	vec3 zoneSum = vec3(0.0);
	float zoneWeightSum = 0.0;

	vec3 sum = vec3(0.0);
	float weightSum = 0.0;
	for (int i = 0; i < 8; ++i)
	{
		ivec3 bit = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
		ivec3 probe = clamp(cellIndex + bit, ivec3(0), grid - 1);
		ivec3 slabTexel = probe - brickOrigin + PROBE_BRICK_BORDER;
		vec4 tap = texelFetch(s_probePool, origin + slabTexel, 0);
		float trilinear = (bit.x == 1 ? frac.x : 1.0 - frac.x) *
		                  (bit.y == 1 ? frac.y : 1.0 - frac.y) *
		                  (bit.z == 1 ? frac.z : 1.0 - frac.z);
		if (tap.a <= 0.0 || trilinear <= 0.0)
		{
			continue;
		}

		uvec4 visibility = texelFetch(s_probeVisibility, origin + slabTexel, 0);
		float tapWeight = trilinear * max(ProbeVisibility(visibility, qVisibility - vec3(probe)), PROBE_VISIBILITY_MIN_WEIGHT);

		if (l1Strength > 0.0)
		{
			tap.rgb *= ProbeL1Factor(l1R, l1G, l1B, slabTexel, n, l1Strength);
		}

		sum += tap.rgb * tapWeight;
		weightSum += tapWeight;

		if (zoneFrom > 0.0)
		{
			float zoneWeight = tapWeight * ((abs(tap.a - zoneFrom) < 0.5 ? 1.0 - zoneBlend : 0.0) +
			                                (abs(tap.a - zoneTo) < 0.5 ? zoneBlend : 0.0));
			zoneSum += tap.rgb * zoneWeight;
			zoneWeightSum += zoneWeight;
		}
	}

	if (zoneWeightSum > 0.0)
	{
		sum = zoneSum;
		weightSum = zoneWeightSum;
	}

	if (weightSum <= 0.0)
	{
		return vec3(0.0);
	}

#if ProbeGIDensity
	g_probeGILevel = level;
#endif

	weight = edge;

	// The taps carry their L1 factor already, so this is the DC evaluation: 0.282095 is Y00. An L1
	// projection of a fully occluded direction can undershoot zero, and negative light subtracts.
	vec3 irradiance = (sum / weightSum) * 0.282095;
	return max(irradiance, vec3(0.0)) * perDraw._drawCommand.probeParams.y;
}

#if ProbeGIDensity
// The colour a light probe volume's VisualizeProbeDensity view paints a pixel with: which level of the
// lattice the bake left there. Grey is a pixel the volume does not light (outside the box or no
// brick); blue, green, yellow and red are levels 0 to 3, each a third of the spacing before it. The
// editor's legend (EditorViewport::DrawProbeDensityLegend) uses the same colours.
vec3 ProbeGIDensityColor(vec3 n, vec3 e)
{
	vec3 colours[4] = vec3[4](vec3(0.1, 0.25, 1.0), vec3(0.1, 0.85, 0.1), vec3(1.0, 0.9, 0.0), vec3(1.0, 0.1, 0.0));
	vec3 c = g_probeGILevel < 0 ? vec3(0.3) : colours[clamp(g_probeGILevel, 0, 3)];

	// A little shading from the view direction keeps the shapes readable under flat colours.
	return c * (0.35 + 0.65 * max(dot(n, e), 0.0));
}
#endif

#endif
	-->
	</source>
</shader>
