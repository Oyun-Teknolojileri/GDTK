<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "perDrawDataInc.shader" />
	<texture slot = "6" name = "s_probePool" viewType = "3d" />
	<texture slot = "15" name = "s_probeIndirection" viewType = "3d" />
	<define name = "ProbeGIDebug" val="0,1" />
	<source>
	<!--

#ifndef PROBE_GI_SHADER
#define PROBE_GI_SHADER

// Baked diffuse global illumination from a sparse light probe brick pool.
//
// The bake stores, per probe, the irradiance arriving there divided by pi, expanded in spherical
// harmonics and reduced to the DC term. A brick is 8x8x8 probes and the pool keeps it as a bordered
// 10x10x10 slab of RGBA16F texels (see ToolKit/Resources/ProbeBrickPool.h). rgb is the DC term and
// alpha is one plus the packed six bit neighbour visibility mask divided by 1024; alpha zero means
// the probe carries no value at all and is dropped instead of being read as black.
//
// Two 3D textures carry the pool: the brick slabs (slot 6) and one R32F texel per brick cell saying
// which slab holds it (slot 15). Slot zero means the brick is empty and the pixel falls back to the
// sky; that is the sparseness the pool exists for.
//
// The sampler is NEAREST on purpose. The eight taps below are fetched with texelFetch and weighted
// by hand, because the weight carries a coverage test, a normal side test and a visibility mask that
// a hardware filter could not see. The alpha packing relies on it too: FP16 represents 1 + mask/1024
// exactly for all 64 masks, and only an unfiltered fetch keeps that exactness.

TK_SAMPLER_BINDING(6) uniform sampler3D s_probePool;
TK_SAMPLER_BINDING(15) uniform sampler3D s_probeIndirection;

const int PROBE_BRICK_PROBES = 8;
const int PROBE_BRICK_SLAB   = 10;
const int PROBE_BRICK_BORDER = 1;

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

// Visibility mask of one tap, zero when the probe holds nothing. An uncovered probe is not a place
// to interpolate across, so reading it as open everywhere would snap the cell onto a texel that
// carries no value.
uint ProbeTapMask(vec4 tap)
{
	if (tap.a <= 0.5)
	{
		return 0u;
	}

	return uint(floor((tap.a - 1.0) * 1024.0 + 0.5));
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
	int slot = int(texelFetch(s_probeIndirection, brick, 0).r + 0.5);

	// The nearest probe's brick can be empty while the cell straddles a face into one the pool
	// holds. Any corner's brick serves: the other corners are one probe away from it, inside that
	// slab's border, so the eight taps read the same values whichever slab they come from.
	for (int i = 0; i < 8 && slot <= 0; ++i)
	{
		ivec3 corner = clamp(cellIndex + ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1), ivec3(0), grid - 1);
		ivec3 cornerBrick = corner / ivec3(PROBE_BRICK_PROBES);
		int cornerSlot = int(texelFetch(s_probeIndirection, cornerBrick, 0).r + 0.5);
		if (cornerSlot > 0)
		{
			brick = cornerBrick;
			slot = cornerSlot;
			PROBE_GI_MARK_CORNER();
		}
	}

	PROBE_GI_MARK(PROBE_GI_NO_BRICK);
	if (slot <= 0)
	{
		// No brick here: the pool is sparse, so the pixel falls back to the sky. The weight has to
		// go to zero with it, or the caller keeps the volume's occlusion while it reads the sky.
		weight = 0.0;
		return vec3(0.0);
	}

	PROBE_GI_MARK(PROBE_GI_DIRECT);
	ivec3 poolBricks = textureSize(s_probePool, 0) / PROBE_BRICK_SLAB;
	int slotIndex = slot - 1;
	ivec3 poolBrick = ivec3(slotIndex % poolBricks.x,
	                        (slotIndex / poolBricks.x) % poolBricks.y,
	                        slotIndex / (poolBricks.x * poolBricks.y));
	ivec3 origin = poolBrick * PROBE_BRICK_SLAB;
	ivec3 brickOrigin = brick * PROBE_BRICK_PROBES;

	vec4 taps[8];
	for (int i = 0; i < 8; ++i)
	{
		ivec3 bit = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
		ivec3 probe = clamp(cellIndex + bit, ivec3(0), grid - 1);
		taps[i] = texelFetch(s_probePool, origin + (probe - brickOrigin) + PROBE_BRICK_BORDER, 0);
	}

	// The fraction before any axis snaps, for the fallback below.
	vec3 fracRaw = frac;

	// Alpha one plus mask/1024, unfiltered, so this recovers the six bits exactly.
	bool baseCoverage = taps[0].a > 0.5;

	if (baseCoverage)
	{
		ivec3 chosenBit = ivec3(nLocal.x > 0.0 ? 1 : 0,
		                        nLocal.y > 0.0 ? 1 : 0,
		                        nLocal.z > 0.0 ? 1 : 0);
		int chosenIndex = chosenBit.x | (chosenBit.y << 1) | (chosenBit.z << 2);

		// Side the surface reads on each axis: the probe in front of it along the normal, which is the
		// slab the side test keeps. An axis that snaps may replace its own bit.
		uint chosen = uint(chosenIndex);

		for (int axis = 0; axis < 3; ++axis)
		{
			uint tapBit = 1u << axis;

			// The segment the surface point straddles is described by BOTH of its endpoints: the
			// lower probe's +axis bit and the upper probe's -axis bit. Reading only the probe on the
			// normal side asks about the segment past that probe whenever the normal points along
			// +axis, so a wall standing between the two taps went unseen and the cell blended the
			// near side with the far one - one edge of the face lit from outside and the other from
			// inside, with a gradient across it.
			//
			// Only a pair where both ends carry a value has a segment to test: an uncovered probe is
			// not a wall, it is a probe the bake left empty, and the tap loop already drops it and
			// renormalises. Reading it as blocked everywhere snapped the whole grid.
			uint lowerMask   = ProbeTapMask(taps[int(chosen & ~tapBit)]);
			uint upperMask   = ProbeTapMask(taps[int(chosen | tapBit)]);
			bool bothCovered = taps[int(chosen & ~tapBit)].a > 0.5 && taps[int(chosen | tapBit)].a > 0.5;
			bool blocked     = bothCovered && (((lowerMask >> (axis * 2 + 1)) & 1u) == 0u ||
			                                   ((upperMask >> (axis * 2)) & 1u) == 0u);

			if (blocked)
			{
				PROBE_GI_MARK(PROBE_GI_SNAPPED);
				// The side the surface belongs to is the one in front of the geometric normal. A
				// face whose normal points down an axis must not be snapped onto the probe behind
				// it just because the fraction is past half: that probe is inside the solid (it is
				// a relocated probe the bake left covered), the side test drops it, and every tap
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
				}
				else
				{
					// Neither probe stands in front of the surface along this axis (a floor beside a
					// wall lies in it), so the two sit on opposite sides of whatever is between them.
					// Take the side that carries a value, and the nearer one when both or neither do.
					//
					// Coverage is read in the slab the surface actually samples, held in `chosen`, not
					// at the base corner of the cell: the probe across a wall can be covered in the
					// slab below the surface and empty in the one it reads, and judging the side from
					// the wrong slab snapped a floor onto the wall's own empty texel - the dark strip
					// one cell wide along the wall's foot.
					bool lowerCovered = taps[int(chosen & ~tapBit)].a > 0.5;
					bool upperCovered = taps[int(chosen | tapBit)].a > 0.5;

					if (upperCovered != lowerCovered)
					{
						frac[axis] = upperCovered ? 1.0 : 0.0;
					}
					else
					{
						frac[axis] = frac[axis] >= 0.5 ? 1.0 : 0.0;
					}
				}

				// Record the side this axis took, so an axis decided after it reads its coverage from
				// the probes the surface samples rather than from the base corner of the cell.
				chosen = (frac[axis] >= 0.5) ? (chosen | tapBit) : (chosen & ~tapBit);
			}
		}
	}

	vec3 sum = vec3(0.0);
	float weightSum = 0.0;

	for (int i = 0; i < 8; ++i)
	{
		ivec3 bit = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
		float trilinear = (bit.x == 1 ? frac.x : 1.0 - frac.x) *
		                  (bit.y == 1 ? frac.y : 1.0 - frac.y) *
		                  (bit.z == 1 ? frac.z : 1.0 - frac.z);

		if (taps[i].a <= 0.5 || trilinear <= 0.0)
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
			if (taps[i].a <= 0.5)
			{
				continue;
			}

			ivec3 bit = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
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
				if (any(lessThan(probe, slabLo)) || any(greaterThan(probe, slabHi)))
				{
					continue;
				}

				vec4 tap = texelFetch(s_probePool, origin + (probe - brickOrigin) + PROBE_BRICK_BORDER, 0);
				if (tap.a <= 0.5)
				{
					continue;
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

	// Only the DC term travels in the pool; 0.282095 is Y00, the same constant the dense path
	// applied to its first coefficient.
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
