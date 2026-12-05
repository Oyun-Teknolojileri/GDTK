<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "perDrawDataInc.shader" />
	<texture slot = "6" name = "s_probePool" viewType = "3d" />
	<texture slot = "16" name = "s_probeL1" viewType = "3d" />
	<texture slot = "15" name = "s_probeIndirection" viewType = "3d" />
	<define name = "ProbeGIDebug" val="0,1" />
	<source>
	<!--

#ifndef PROBE_GI_SHADER
#define PROBE_GI_SHADER

// Baked diffuse global illumination from a sparse light probe brick pool.
//
// The bake stores, per probe, the irradiance arriving there divided by pi, expanded in spherical
// harmonics up to band one (L1). A brick is 8x8x8 probes and the pool keeps it as a bordered
// 10x10x10 slab of RGBA16F texels (see ToolKit/Resources/ProbeBrickPool.h). rgb is the DC term and
// alpha is a bit pattern: its sign is the coverage and the rest the probe's walls (PackProbeAlpha);
// an uncovered probe is dropped instead of being read as black.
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
// bordered slab in the same pool, read with the same code on its own, finer lattice.
//
// The samplers are NEAREST on purpose. The eight taps below are fetched with texelFetch and weighted
// by hand, because the weight carries a coverage test, a normal side test and the walls, which a
// hardware filter could not see, and the alpha is only exact through an unfiltered fetch.

TK_SAMPLER_BINDING(6) uniform sampler3D s_probePool;
TK_SAMPLER_BINDING(16) uniform sampler3D s_probeL1;
TK_SAMPLER_BINDING(15) uniform sampler3D s_probeIndirection;

const int PROBE_BRICK_PROBES = 8;
const int PROBE_BRICK_SLAB   = 10;
const int PROBE_BRICK_BORDER = 1;
const int PROBE_LEVEL_SPLIT  = 3; // ProbeBrickPool::LevelSplit

// LevelSplit to the power `exponent`, 0..3.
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

// Which path ProbeIrradiance took for the pixel, for a volume's VisualiseGIPath view. Only the
// ProbeGIDebug variant tracks it; in every other build the marks expand to nothing, so the view
// costs nothing while it is off.
#ifndef ProbeGIDebug
#define ProbeGIDebug 0
#endif

#define PROBE_GI_NO_VOLUME    0 // the draw has no volume, or the volume is off: sky
#define PROBE_GI_OUTSIDE      1 // outside the box: sky
#define PROBE_GI_NO_BRICK     2 // no brick around the cell: sky
#define PROBE_GI_DIRECT       3 // the eight taps, no snap
#define PROBE_GI_SNAPPED      4 // the eight taps, snapped to one side of a wall
#define PROBE_GI_CELL         5 // every tap dropped, read the covered taps of the cell
#define PROBE_GI_RING         6 // nothing covered in the cell, read the 4x4x4 ring
#define PROBE_GI_RING_EMPTY   7 // nothing covered in the ring either: sky

#if ProbeGIDebug
int g_probeGIPath        = PROBE_GI_NO_VOLUME;
bool g_probeGICorner     = false;
#define PROBE_GI_MARK(path) g_probeGIPath = path
#define PROBE_GI_MARK_CORNER() g_probeGICorner = true
#else
#define PROBE_GI_MARK(path)
#define PROBE_GI_MARK_CORNER()
#endif

// The alpha of a tap is a bit pattern, not a quantity (ProbeBrickPool.h, PackProbeAlpha): its sign
// is the coverage, and the rest numbers where the first surface stands on the way to each of the
// probe's +axis neighbours. It is always a normal half, so packHalf2x16 gives back the exact bits.
const float PROBE_WALL_STEPS = 30.0;
const float PROBE_WALL_BIAS  = 0.05;
const float PROBE_FACE_AXIS_MIN = 0.5; // ProbeFaceAxisMin

// What a probe's L1 term does to its DC term for a surface facing the world normal n, per channel.
// The texture holds each channel's L1 vector over its DC term, divided by ProbeL1RatioMax and
// written as 128 + 127 * s; with that scale the evaluation is DC * (1 + 2 * dot(s, n)).
// l1Origins are the slot's three slabs, slabTexel the probe inside them, border included.
vec3 ProbeL1Factor(ivec3 l1R, ivec3 l1G, ivec3 l1B, ivec3 slabTexel, vec3 n, float strength)
{
	const float scale = 255.0 / 127.0;
	const float bias = 128.0 / 127.0;
	vec3 r = texelFetch(s_probeL1, l1R + slabTexel, 0).xyz * scale - bias;
	vec3 g = texelFetch(s_probeL1, l1G + slabTexel, 0).xyz * scale - bias;
	vec3 b = texelFetch(s_probeL1, l1B + slabTexel, 0).xyz * scale - bias;
	return vec3(1.0) + (2.0 * strength) * vec3(dot(r, n), dot(g, n), dot(b, n));
}

ivec3 ProbeL1SlabOrigin(int slab)
{
	ivec3 l1Bricks = textureSize(s_probeL1, 0) / PROBE_BRICK_SLAB;
	return ivec3(slab % l1Bricks.x, (slab / l1Bricks.x) % l1Bricks.y, slab / (l1Bricks.x * l1Bricks.y)) *
	       PROBE_BRICK_SLAB;
}

bool ProbeTapCovered(vec4 tap)
{
	return tap.a > 0.0;
}

// The wall field of one axis: 0 open, else 1..30 for the slice of the cell the surface is in.
uint ProbeTapWall(vec4 tap, int axis)
{
	uint bits = packHalf2x16(vec2(abs(tap.a), 0.0)) & 0x7fffu;
	if (bits == 0u)
	{
		return 0u;
	}

	uint number = ((bits >> 10) - 1u) * 1024u + (bits & 1023u);
	return axis == 0 ? number % 31u : (axis == 1 ? (number / 31u) % 31u : number / 961u);
}

// Whether a probe at `offset` from the cell's lower corner lies on the side each axis snapped to:
// at or below the lower probe for 0, at or above the upper one for 1, anything for -1.
bool ProbeOnSnappedSide(ivec3 snapSide, ivec3 offset)
{
	for (int axis = 0; axis < 3; ++axis)
	{
		if ((snapSide[axis] == 0 && offset[axis] > 0) || (snapSide[axis] == 1 && offset[axis] < 1))
		{
			return false;
		}
	}

	return true;
}

// Returns E / pi at worldPos for the world normal n. Writes the volume weight the caller uses
// to blend the probe against the sky and the environment volumes; zero outside the box and zero
// where the pool has no brick for the pixel.
//
// geoNormal is the interpolated surface normal, not the normal mapped one. The side test below
// compares a probe against the surface it lights, and a perturbed normal would move the plane the
// test is defined on.
vec3 ProbeIrradiance(vec3 worldPos, vec3 n, vec3 geoNormal, out float weight)
{
	weight = 0.0;

	PROBE_GI_MARK(PROBE_GI_NO_VOLUME);
	if (perDraw._drawCommand.probeParams.x < 0.5)
	{
		return vec3(0.0);
	}

	PROBE_GI_MARK(PROBE_GI_OUTSIDE);

	vec4 probeMin = perDraw._drawCommand.probeMin;
	vec4 probeMax = perDraw._drawCommand.probeMax;
	vec3 res = max(perDraw._drawCommand.probeRes.xyz, vec3(1.0));

	mat4 invTransform = mat4(perDraw._drawCommand.probeInvT0,
	                         perDraw._drawCommand.probeInvT1,
	                         perDraw._drawCommand.probeInvT2,
	                         perDraw._drawCommand.probeInvT3);

	vec3 size = max(probeMax.xyz - probeMin.xyz, vec3(1e-5));
	vec3 local = (invTransform * vec4(worldPos, 1.0)).xyz;
	vec3 uvw = (local - probeMin.xyz) / size;

	// Fade over half a cell at the boundary so the hand off to the sky does not step. The band is
	// measured in cells of the axis it belongs to: one cell taken from the smallest axis and applied
	// to all of them made a volume with few slices in y fade across a third of its height.
	vec3 edgeCells = min(uvw, 1.0 - uvw) * res;
	weight = clamp(2.0 * min(min(edgeCells.x, edgeCells.y), edgeCells.z), 0.0, 1.0);
	if (weight <= 0.0)
	{
		return vec3(0.0);
	}

	vec3 nLocal = normalize((invTransform * vec4(geoNormal, 0.0)).xyz);
	vec3 baseRes = res;
	vec3 cellSize = size / res;
	float cell = min(cellSize.x, min(cellSize.y, cellSize.z));

	// The lookup is not shifted along the normal. That shift (the old NormalOffset knob) was the
	// pre-leak-fix way of keeping the filter off the far side of a wall; the per tap side test and
	// the mask snap below decide it instead, and the two do not compose - one moves the whole cell,
	// the others drop probes that sit behind the surface.
	vec3 clamped = clamp(uvw, 0.0, 1.0);
	vec3 q = clamp(clamped * res - 0.5, vec3(0.0), res - 1.0);

	ivec3 grid = ivec3(res);
	ivec3 cellIndex = ivec3(floor(q));
	vec3 frac = q - vec3(cellIndex);

	// The slab is picked by the nearest probe. A two tap block that straddles a brick face is then
	// read entirely from the slab that owns the near side: the tap across the face is the slab's
	// border texel, which holds that neighbour's real edge probe.
	ivec3 nearest = clamp(ivec3(round(q)), ivec3(0), grid - 1);
	ivec3 brick = nearest / ivec3(PROBE_BRICK_PROBES);
	int code = ProbeBaseEntry(brick, grid);
	bool viaCorner = false;

	// The nearest probe's brick can be empty while the cell straddles a face into one the pool
	// holds. Any corner's brick serves: the other corners are one probe away from it, inside that
	// slab's border, so the eight taps read the same values whichever slab they come from.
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
			PROBE_GI_MARK_CORNER();
		}
	}

	PROBE_GI_MARK(PROBE_GI_NO_BRICK);
	if (code <= 0)
	{
		// No brick here: the pool is sparse, so the pixel falls back to the sky. The weight has to
		// go to zero with it, or the caller keeps the volume's occlusion while it reads the sky.
		weight = 0.0;
		return vec3(0.0);
	}

	// A refined base brick hands the pixel to the finest brick covering it; a brick reached through
	// the corner fallback is read at its own level, the pixel being outside it. The rest of the
	// lookup is the same on every level, on that level's lattice: the slab's border holds the
	// probes one cell past the brick, so the eight taps stay inside it.
	int slot = code >> 2;
	int depth = code & 3;
	int level = 0;
	if (depth > 0)
	{
		int table = code >> 2;
		slot = ProbeIndirectionAt(table) >> 2;
		if (!viaCorner)
		{
			int n = ProbeLevelScale(depth);
			vec3 t = (clamped * baseRes / float(PROBE_BRICK_PROBES) - vec3(brick)) * float(n);
			ivec3 c = clamp(ivec3(floor(t)), ivec3(0), ivec3(n - 1));
			int entry = ProbeIndirectionAt(table + 1 + (c.z * n + c.y) * n + c.x);
			slot = entry >> 2;
			level = entry & 3;
			if (level > 0)
			{
				int scale = ProbeLevelScale(level);
				brick = brick * scale + c / (n / scale);
				res = baseRes * float(scale);
				grid = ivec3(res);
				cell /= float(scale);

				ivec3 first = brick * PROBE_BRICK_PROBES;
				q = clamp(clamped * res - 0.5, vec3(0.0), res - 1.0);
				cellIndex = clamp(ivec3(floor(q)), first - 1, first + PROBE_BRICK_PROBES - 1);
				frac = clamp(q - vec3(cellIndex), 0.0, 1.0);
			}
		}
	}

	PROBE_GI_MARK(PROBE_GI_DIRECT);
	ivec3 poolBricks = textureSize(s_probePool, 0) / PROBE_BRICK_SLAB;
	int slotIndex = slot - 1;
	ivec3 poolBrick = ivec3(slotIndex % poolBricks.x,
	                        (slotIndex / poolBricks.x) % poolBricks.y,
	                        slotIndex / (poolBricks.x * poolBricks.y));
	ivec3 origin = poolBrick * PROBE_BRICK_SLAB;
	ivec3 brickOrigin = brick * PROBE_BRICK_PROBES;

	// The directional term is folded into each tap's colour as it is read, so the blend and both
	// fallbacks below weight already evaluated values. The world normal n, the normal mapped one:
	// the coefficients were traced in world space.
	float l1Strength = perDraw._drawCommand.probeParams.w;
	ivec3 l1R = ProbeL1SlabOrigin(slotIndex * 3);
	ivec3 l1G = ProbeL1SlabOrigin(slotIndex * 3 + 1);
	ivec3 l1B = ProbeL1SlabOrigin(slotIndex * 3 + 2);

	vec4 taps[8];
	for (int i = 0; i < 8; ++i)
	{
		ivec3 bit = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
		ivec3 probe = clamp(cellIndex + bit, ivec3(0), grid - 1);
		ivec3 slabTexel = (probe - brickOrigin) + PROBE_BRICK_BORDER;
		taps[i] = texelFetch(s_probePool, origin + slabTexel, 0);
		if (l1Strength > 0.0)
		{
			taps[i].rgb *= ProbeL1Factor(l1R, l1G, l1B, slabTexel, n, l1Strength);
		}
	}

	// The fraction before any axis snaps, for the fallback below.
	vec3 fracRaw = frac;

	// The side each axis snapped to when the face itself is the wall (its normal separates the pair):
	// 0 lower, 1 upper, -1 otherwise. The fallbacks keep to it: that wall is still there when the taps
	// on its side are empty. A snap by wall position is not kept - a lattice line grazing the face
	// finds walls on it that a fallback has to be free to read past.
	// Reading past it was the flat bright patch on a room's wall beside a window, lit by the probes
	// outside because the ones just inside the wall were too close to it to carry a value.
	ivec3 snapSide = ivec3(-1);

	ivec3 chosenBit = ivec3(nLocal.x > 0.0 ? 1 : 0,
	                        nLocal.y > 0.0 ? 1 : 0,
	                        nLocal.z > 0.0 ? 1 : 0);

	// Side the surface reads on each axis: the probe in front of it along the normal, which is the
	// slab the side test keeps. An axis that snaps may replace its own bit.
	uint chosen = uint(chosenBit.x | (chosenBit.y << 1) | (chosenBit.z << 2));

	for (int axis = 0; axis < 3; ++axis)
	{
		uint tapBit = 1u << axis;

		// Where the first surface stands between the pair, read from the lower probe of each of the
		// cell's four pairs along this axis that the pixel draws on, whether or not the probe carries
		// a value. An axis the face separates keeps the column in front of the face; an axis the
		// surface runs along takes every column the pixel blends. The pixel goes to the upper probe
		// only past the farthest of those walls: one column read a sloped roof's height at the
		// probe's line rather than at the pixel and stepped across the slope in whole cells, and an
		// average placed a wall nowhere where the columns hit different surfaces.
		bool faceAxis = abs(nLocal[axis]) >= PROBE_FACE_AXIS_MIN;
		float walledWeight = 0.0;
		float wallFraction = 0.0;
		for (int i = 0; i < 8; ++i)
		{
			if ((uint(i) & tapBit) != 0u)
			{
				continue;
			}

			float weight = 1.0;
			for (int other = 0; other < 3; ++other)
			{
				if (other == axis)
				{
					continue;
				}

				int bit = (i >> other) & 1;
				if (abs(nLocal[other]) >= PROBE_FACE_AXIS_MIN)
				{
					weight *= bit == int((chosen >> uint(other)) & 1u) ? 1.0 : 0.0;
				}
				else
				{
					weight *= bit == 1 ? frac[other] : 1.0 - frac[other];
				}
			}

			uint field = ProbeTapWall(taps[i], axis);
			if (weight > 0.0 && field != 0u)
			{
				walledWeight += weight;
				wallFraction = max(wallFraction, (float(field) - 0.5) / PROBE_WALL_STEPS);
			}
		}

		// A face on this axis crosses the pair at the pixel, so any wall in the cell is its own. A
		// surface running along the axis only respects a wall most of the pixel's columns find.
		if (walledWeight <= 0.0 || (!faceAxis && walledWeight < 0.5))
		{
			continue;
		}

		PROBE_GI_MARK(PROBE_GI_SNAPPED);

		// A face whose normal separates the two probes belongs to the one in front of it, never to
		// the one behind it: that probe is inside the solid, the side test drops it, and every tap
		// ends up rejected - the dark gap on the dummy's face.
		ivec3 axisStep = ivec3(axis == 0 ? 1 : 0, axis == 1 ? 1 : 0, axis == 2 ? 1 : 0);
		ivec3 lowerProbe = clamp(cellIndex, ivec3(0), grid - 1);
		ivec3 upperProbe = clamp(lowerProbe + axisStep, ivec3(0), grid - 1);
		vec3 lowerLocal = probeMin.xyz + (vec3(lowerProbe) + 0.5) / res * size;
		vec3 upperLocal = probeMin.xyz + (vec3(upperProbe) + 0.5) / res * size;
		bool lowerFront = dot(lowerLocal - local, nLocal) > 0.0;
		bool upperFront = dot(upperLocal - local, nLocal) > 0.0;

		if (lowerFront != upperFront)
		{
			frac[axis] = upperFront ? 1.0 : 0.0;
			if (faceAxis)
			{
				snapSide[axis] = upperFront ? 1 : 0;
			}
		}
		else if (faceAxis)
		{
			// The face separates the pair but its plane, carried to the probes, puts both on one side:
			// a ridge or a crease. The probe the normal points to is the one in front of the face.
			frac[axis] = nLocal[axis] > 0.0 ? 1.0 : 0.0;
			snapSide[axis] = nLocal[axis] > 0.0 ? 1 : 0;
		}
		else
		{
			// Both probes stand on the same side of the surface - a floor beside a wall, a wall above a
			// floor - so the wall between them crosses the surface, and the pixel belongs to the probe
			// on its own side of it. Deciding that at the middle of the cell handed the strip between
			// the wall and the middle the light of the far side: a flat band along a wall's foot.
			float pixel = frac[axis] + nLocal[axis] * PROBE_WALL_BIAS;
			frac[axis] = pixel < wallFraction ? 0.0 : 1.0;
		}

		// Record the side this axis took, so an axis decided after it reads the pair the surface
		// samples rather than the base corner of the cell.
		chosen = (frac[axis] >= 0.5) ? (chosen | tapBit) : (chosen & ~tapBit);
	}

	vec3 sum = vec3(0.0);
	float weightSum = 0.0;

	for (int i = 0; i < 8; ++i)
	{
		ivec3 bit = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
		float trilinear = (bit.x == 1 ? frac.x : 1.0 - frac.x) *
		                  (bit.y == 1 ? frac.y : 1.0 - frac.y) *
		                  (bit.z == 1 ? frac.z : 1.0 - frac.z);

		if (!ProbeTapCovered(taps[i]) || trilinear <= 0.0)
		{
			continue;
		}

		float tapWeight = trilinear;

		// side is how far in front of the offset-less surface point the probe sits, measured along
		// the geometric normal in volume local space. A probe behind the surface holds light the
		// surface never receives; taper over a quarter cell so the cut does not facet.
		ivec3 probe = clamp(cellIndex + bit, ivec3(0), grid - 1);
		vec3 probeLocal = probeMin.xyz + (vec3(probe) + 0.5) / res * size;
		float side = dot(probeLocal - local, nLocal);
		if (side <= 0.0)
		{
			continue;
		}

		tapWeight *= smoothstep(0.0, 0.25 * cell, side);

		sum += taps[i].rgb * tapWeight;
		weightSum += tapWeight;
	}

	// Dividing by the sum of the weights renormalises what is left, so a probe the pool drops
	// behaves as an absent probe rather than as a black one. The test is for an exactly empty sum,
	// not a small one: a floor just under a lattice plane gives its front probes a side taper near
	// zero, and an absolute cut there handed whole patches of an indoor floor to the sky.
	if (weightSum <= 0.0)
	{
		// Every tap was dropped by the snap, the side test or coverage, yet the cell has a brick: the
		// pixel is inside the volume and the sky is the wrong answer for it. Fall back to the covered
		// taps with the unsnapped fraction, strongly preferring those in front of the surface. The
		// small floor on the trilinear term keeps a covered corner the fraction zeroes in play.
		PROBE_GI_MARK(PROBE_GI_CELL);
		for (int i = 0; i < 8; ++i)
		{
			ivec3 bit = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
			if (!ProbeTapCovered(taps[i]) || !ProbeOnSnappedSide(snapSide, bit))
			{
				continue;
			}

			float trilinear = (bit.x == 1 ? fracRaw.x : 1.0 - fracRaw.x) *
			                  (bit.y == 1 ? fracRaw.y : 1.0 - fracRaw.y) *
			                  (bit.z == 1 ? fracRaw.z : 1.0 - fracRaw.z);
			float tapWeight = trilinear + 1e-4;

			ivec3 probe = clamp(cellIndex + bit, ivec3(0), grid - 1);
			vec3 probeLocal = probeMin.xyz + (vec3(probe) + 0.5) / res * size;
			tapWeight *= dot(probeLocal - local, nLocal) > 0.0 ? 1.0 : 1e-3;

			sum += taps[i].rgb * tapWeight;
			weightSum += tapWeight;
		}

		// No covered probe in the whole cell: typical under a car body or on a hood, where every
		// corner of the cell sits inside or against the mesh and the bake left it untraced. Widen to
		// the ring around the cell (4x4x4) before giving up, weighting by inverse squared distance and
		// again preferring probes in front of the surface. Only what the slab holds is read: its
		// border reaches one probe past the brick on each side, and that is enough for the ring
		// except where it crosses a brick face, which is skipped rather than looked up again.
		if (weightSum <= 0.0)
		{
			PROBE_GI_MARK(PROBE_GI_RING);
			ivec3 slabLo = max(brickOrigin - PROBE_BRICK_BORDER, ivec3(0));
			ivec3 slabHi = min(brickOrigin + PROBE_BRICK_PROBES - 1 + PROBE_BRICK_BORDER, grid - 1);

			for (int i = 0; i < 64; ++i)
			{
				ivec3 probe = cellIndex + ivec3(i & 3, (i >> 2) & 3, (i >> 4) & 3) - 1;
				if (any(lessThan(probe, slabLo)) || any(greaterThan(probe, slabHi)) ||
				    !ProbeOnSnappedSide(snapSide, probe - cellIndex))
				{
					continue;
				}

				ivec3 slabTexel = (probe - brickOrigin) + PROBE_BRICK_BORDER;
				vec4 tap = texelFetch(s_probePool, origin + slabTexel, 0);
				if (!ProbeTapCovered(tap))
				{
					continue;
				}

				if (l1Strength > 0.0)
				{
					tap.rgb *= ProbeL1Factor(l1R, l1G, l1B, slabTexel, n, l1Strength);
				}

				vec3 probeLocal = probeMin.xyz + (vec3(probe) + 0.5) / res * size;
				vec3 toProbe = (probeLocal - local) / cell;
				float tapWeight = 1.0 / (dot(toProbe, toProbe) + 1e-2);

				tapWeight *= dot(probeLocal - local, nLocal) > 0.0 ? 1.0 : 1e-3;

				sum += tap.rgb * tapWeight;
				weightSum += tapWeight;
			}
		}

		// Nothing covered within a cell of the pixel either: nothing to read, so the sky keeps it.
		if (weightSum <= 0.0)
		{
			PROBE_GI_MARK(PROBE_GI_RING_EMPTY);
			weight = 0.0;
			return vec3(0.0);
		}
	}

	// The taps carry their L1 factor already, so this is the DC evaluation: 0.282095 is Y00.
	vec3 irradiance = (sum / weightSum) * 0.282095;

	// An L1 projection of a fully occluded direction can undershoot zero, and a negative
	// irradiance subtracts light.
	return max(irradiance, vec3(0.0)) * perDraw._drawCommand.probeParams.y;
}

#if ProbeGIDebug
// The colour the VisualiseGIPath view paints a pixel with, after ProbeIrradiance ran for it.
//
//   grey     the draw has no volume (or it is off)      sky
//   blue     outside the box                            sky
//   red      no brick around the cell                   sky
//   green    the eight taps                             probe
//   cyan     the eight taps, snapped to a wall's side   probe
//   yellow   cell fallback, every tap was dropped       probe
//   orange   ring fallback, nothing covered in the cell probe
//   magenta  nothing covered in the ring either         sky
//
// A probe colour fades to blue by the edge fade, the share handed to the sky. Dark diagonal stripes
// mark a pixel whose nearest probe's brick is empty and that read a neighbouring corner's brick.
vec3 ProbeGIPathColor(vec3 n, vec3 e, float weight)
{
	vec3 colours[8] = vec3[8](vec3(0.3),
	                          vec3(0.1, 0.25, 1.0),
	                          vec3(1.0, 0.0, 0.0),
	                          vec3(0.1, 0.85, 0.1),
	                          vec3(0.0, 0.8, 0.85),
	                          vec3(1.0, 0.9, 0.0),
	                          vec3(1.0, 0.45, 0.0),
	                          vec3(1.0, 0.0, 1.0));

	vec3 c = colours[clamp(g_probeGIPath, 0, 7)];
	if (g_probeGIPath >= PROBE_GI_DIRECT && g_probeGIPath <= PROBE_GI_RING)
	{
		c = mix(colours[PROBE_GI_OUTSIDE], c, clamp(weight, 0.0, 1.0));
	}

	if (g_probeGICorner && mod(gl_FragCoord.x + gl_FragCoord.y, 8.0) < 3.0)
	{
		c *= 0.35;
	}

	// A little shading from the view direction keeps the shapes readable under flat colours.
	return c * (0.35 + 0.65 * max(dot(n, e), 0.0));
}
#endif

#endif
	-->
	</source>
</shader>
