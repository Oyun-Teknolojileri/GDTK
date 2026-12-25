<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "normalEncodingInc.shader" />
	<include name = "ssrCommonInc.shader" />
	<texture slot = "0" name = "s_diffuseColor" />
	<texture slot = "1" name = "s_normalDepth" />
	<texture slot = "2" name = "s_linearDepth" />
	<texture slot = "3" name = "s_marchDepth" />
	<texture slot = "9" name = "s_blueNoise" />
	<define name = "SSR_STEP_COUNT" val = "8,16,32,64" />
	<define name = "SSR_DEBUG_VIEW" val = "0,1" />
	<source>
	<!--

precision highp float;
precision highp int;

TK_LOC(2) in vec2 v_texture;

// rgb: the reflection radiance, a: coverage - the hit's trust, zero where the ray found nothing. A pixel
// with no coverage keeps the forward pass's own reflection.
layout (location = 0) out vec4 fragColor;

// r: how far the ray went, up to the hit or to the last position a miss reached. The resolve finds the reflected image
// with it.
layout (location = 1) out vec4 fragHit;

// All targets of this pass hold 16 bit floats, so half precision fetches lose nothing and are cheaper on a phone. The
// math on a depth or a position is done in full precision.
TK_SAMPLER_BINDING(0) uniform mediump sampler2D s_diffuseColor; // Color of the previous frame, HDR and pre tonemap.
TK_SAMPLER_BINDING(1) uniform mediump sampler2D s_normalDepth;  // rg: world normal, b: linear depth, a: roughness.

// The depth channel of the g buffer in a target of its own. The march reads it at scattered places, and one channel
// puts four times the pixels in a cache line. Both hold 16 bit floats, so the values are the same.
TK_SAMPLER_BINDING(2) uniform mediump sampler2D s_linearDepth;

// One texel out of every 4x4 of the same depth. The steps of the march are scattered over the whole screen and dozens of
// pixels long, so they miss the cache in the full one and gain nothing from its detail. A hit is refined in the full one.
TK_SAMPLER_BINDING(3) uniform mediump sampler2D s_marchDepth;

// Two blue noise values per pixel, one tile of 128x128 texels. The sampler below walks it with the
// frame index, so consecutive frames draw from different cells of the same tile instead of from a new
// random sequence each time.
TK_SAMPLER_BINDING(9) uniform mediump sampler2D s_blueNoise;

// Distance of a screen border the ray never reaches.
#define SSR_NO_BORDER 1.0e6

// Positive linear view depth the g buffer holds for a scene UV. Zero means background (sky).
float SceneLinearDepth(vec2 uv)
{
	return textureLod(s_linearDepth, uv, 0.0).r;
}

// Geometric normal of the surface at `uv`, rebuilt from the depth buffer instead of read from the
// g buffer. A shading normal can lean away from the geometry it sits on (normal maps, grazing or
// thin surfaces) and a reflection ray has to avoid the geometry, not the shading.
//
// `texelStep` is the baseline of the difference, in texels. The ray start wants one texel so the
// normal follows the surface it starts on. The plane a hit is refined onto wants a wider baseline:
// over a single texel the stored depth quantization dominates the slope, and that noise moves the
// intersection from scanline to scanline.
vec3 GeometricNormal(vec2 uv, float linearDepth, float texelStep)
{
	vec2 texel = ssrPass.fades.yz * texelStep;

	float left   = SceneLinearDepth(uv - vec2(texel.x, 0.0));
	float right  = SceneLinearDepth(uv + vec2(texel.x, 0.0));
	float bottom = SceneLinearDepth(uv - vec2(0.0, texel.y));
	float top    = SceneLinearDepth(uv + vec2(0.0, texel.y));

	// Neighbours that landed on the background keep the centre depth, so they can not bend the plane.
	left   = left   > 0.0 ? left   : linearDepth;
	right  = right  > 0.0 ? right  : linearDepth;
	bottom = bottom > 0.0 ? bottom : linearDepth;
	top    = top    > 0.0 ? top    : linearDepth;

	vec3 dx = SsrViewPos(uv + vec2(texel.x, 0.0), right) - SsrViewPos(uv - vec2(texel.x, 0.0), left);
	vec3 dy = SsrViewPos(uv + vec2(0.0, texel.y), top) - SsrViewPos(uv - vec2(0.0, texel.y), bottom);

	vec3 normal = normalize(cross(dx, dy));

	// The surface the depth buffer holds faces the eye, so its normal has to point back along the view
	// ray to that surface. That is decided against the view direction of the centre pixel, not against
	// the normal's own z: a floor seen at a grazing angle has a z near zero, so the sign of a rounding
	// level value flips the normal from scanline to scanline. A flipped normal points the ray start
	// into the surface it just left, the march then compares the ray against the wrong side of the
	// geometry and whole scanlines drop their reflection.
	vec3 toSurface = SsrViewPos(uv, linearDepth);
	return dot(normal, toSurface) < 0.0 ? normal : -normal;
}

// Cheap per pixel value in [0, 1), the same interleaved gradient noise SSAOPass uses.
float InterleavedGradientNoise(vec2 pixel)
{
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// Two random numbers for this pixel and frame, from the blue noise tile.
//
// Blue noise is what keeps the samples of one frame evenly spread: an uncorrelated random sequence leaves
// clumps and holes at 128x128 scale, and at one sample per pixel those clumps are what the denoiser then
// has to average away. The tile is walked by the frame index with the R2 steps, so consecutive frames draw
// from cells far apart in the tile while each frame stays spatially uniform.
vec2 SampleSequence(vec2 pixel, float frame)
{
	vec2 offset = fract(frame * vec2(0.7548776662, 0.5698402910));
	// The half texel matters: without it every pixel samples the corner shared by four texels, the bilinear
	// filter averages them, and neighbouring pixels then read almost the same two numbers. A sample field that
	// is smooth across the screen makes whole regions hit and miss together, which is a reflection that
	// breathes instead of one that grains.
	vec2 texel = (pixel + 0.5 + offset * 128.0) / 128.0;
	return texture(s_blueNoise, texel).rg;
}

// Visible normal distribution sampling (Heitz 2018). Returns the half vector of a microfacet that
// reflects `Ve` (unit vector towards the eye, tangent space with N = +z) for the given roughness.
vec3 SampleGgxVndf(vec3 Ve, float alpha, vec2 Xi)
{
	vec3 Vh = normalize(vec3(alpha * Ve.x, alpha * Ve.y, Ve.z));

	float lensq = Vh.x * Vh.x + Vh.y * Vh.y;
	vec3 T1 = lensq > 0.0 ? vec3(-Vh.y, Vh.x, 0.0) * inversesqrt(lensq) : vec3(1.0, 0.0, 0.0);
	vec3 T2 = cross(Vh, T1);

	float r = sqrt(Xi.x);
	float phi = 2.0 * SSR_PI * Xi.y;
	float t1 = r * cos(phi);
	float t2 = r * sin(phi);

	// The distribution is stretched towards the horizon by the visible normal term.
	float s = 0.5 * (1.0 + Vh.z);
	t2 = (1.0 - s) * sqrt(max(0.0, 1.0 - t1 * t1)) + s * t2;

	vec3 Nh = t1 * T1 + t2 * T2 + sqrt(max(0.0, 1.0 - t1 * t1 - t2 * t2)) * Vh;
	return normalize(vec3(alpha * Nh.x, alpha * Nh.y, max(1e-6, Nh.z)));
}

// Half vector of a microfacet, in view space, for a surface with normal `N`. `bias` bends the sample
// towards the mirror direction: at 1 the half vector is the normal exactly, at 0 it is the plain lobe.
vec3 SampleReflectionHalf(vec3 V, vec3 N, float alpha, vec2 Xi, float bias)
{
	// Tangent frame around the shading normal.
	vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
	vec3 T  = normalize(cross(up, N));
	vec3 B  = cross(N, T);

	// V points from the eye to the surface, the sampler wants the direction towards the eye.
	vec3 Ve = vec3(dot(-V, T), dot(-V, B), dot(-V, N));
	vec3 Nh = SampleGgxVndf(Ve, alpha, Xi);
	vec3 H  = normalize(T * Nh.x + B * Nh.y + N * Nh.z);

	// The bias is applied to the sampled direction, not to the random sequence. Pinning the second
	// random number to zero (the usual short cut) fixes the azimuth of every sample to one side of the
	// normal, which slides the whole reflection sideways as the bias goes to 1; bending the half vector
	// towards the normal converges on the mirror direction instead, which is what the bias is for.
	return normalize(mix(H, N, clamp(bias, 0.0, 1.0)));
}

// Distance along a ray at which a value that starts at `start` and changes by `slope` per unit falls to zero.
float BorderDistance(float start, float slope)
{
	return slope < 0.0 ? max(start, 0.0) / -slope : SSR_NO_BORDER;
}

// Fades the reflection out towards the screen border, where the depth buffer stops holding the
// geometry the ray would need. A border of zero turns the fade off: smoothstep with two equal edges is
// undefined in GLSL, and a driver may answer it with zero or NaN rather than the one most of them return.
float EdgeFade(vec2 uv)
{
	if (ssrPass.fades.x <= 0.0)
	{
		return 1.0;
	}

	vec2 margin = ssrPass.screenParams.xy * (ssrPass.screenParams.z + ssrPass.screenParams.w) * ssrPass.fades.x;
	vec2 dist   = min(uv, vec2(1.0) - uv);
	return smoothstep(0.0, margin.x, dist.x) * smoothstep(0.0, margin.y, dist.y);
}

// Debug views. A grazing angle artifact has to be told apart by what the pass produces at each
// stage, not by guessing: depth bands point at the stored depth, a striped hit uv points at the
// march, a striped confidence points at the depth test, a low mip points at the gather.
#define SSR_DEBUG_REFLECTION 0
#define SSR_DEBUG_CONFIDENCE 1
#define SSR_DEBUG_DEPTH      2
#define SSR_DEBUG_HIT_UV     3
#define SSR_DEBUG_LENGTH     4
#define SSR_DEBUG_HIT_ERROR  5
// The modes are the numbers the editor's list is indexed with, so they are consecutive: a gap here is a
// slot the panel has to show as unavailable.
#define SSR_DEBUG_MARCH_COST 6
#define SSR_DEBUG_SAMPLE     7

// View space distance the Ray Length debug view maps to white. A fixed range rather than the march's own
// limit: the limit is the camera's far plane, and a view scaled by it is black for every reflection a scene
// actually has.
#define SSR_DEBUG_LENGTH_RANGE 50.0

// Depth a screen pixel spans, for the adaptive thickness of the hit test.
#define SSR_THICKNESS_PIXELS 4.0
// Baseline of the normal the hit plane is built from, in texels.
#define SSR_PLANE_NORMAL_STEP 4.0

// A variant and not a uniform branch: what only a debug view shows would hold registers in every frame.
bool DebugViewEnabled()
{
	return SSR_DEBUG_VIEW == 1;
}

int DebugViewMode()
{
	return int(ssrPass.flags.z + 0.5);
}

void main()
{
	vec2 uv      = v_texture;
	vec4 gBuffer = texture(s_normalDepth, uv);

	fragHit = vec4(0.0);

	float linearDepth = gBuffer.b;
	float roughness   = gBuffer.a;

	// Depth debug view first: it has to be readable everywhere, including the pixels this pass would
	// otherwise leave alone. Scaled by a fixed range so the stored depth is visible as bands.
	if (DebugViewEnabled() && DebugViewMode() == SSR_DEBUG_DEPTH)
	{
		fragColor = vec4(vec3(linearDepth / 50.0), 1.0);
		return;
	}

	// This pass produces one sample of the reflection per pixel and the coverage the resolve needs. Where the
	// screen space march finds nothing the coverage is zero and the pixel keeps the forward pass's reflection.
	//
	// No geometry here (sky, background) or a surface too rough to mirror anything: no reflection.
	if (linearDepth <= 0.0 || roughness >= ssrPass.params.w || !SsrHasNormal(gBuffer))
	{
		fragColor = DebugViewEnabled() ? vec4(0.0, 0.0, 0.0, 1.0) : vec4(0.0);
		return;
	}

	vec3 viewPos   = SsrViewPos(uv, linearDepth);
	vec3 normal    = normalize(mat3(ssrPass.view) * decodeNormal(gBuffer.rg));
	vec3 geoNormal = GeometricNormal(uv, linearDepth, 1.0);

	// One sample of the reflection lobe per pixel instead of the mirror direction. A rough surface
	// reflects a cone, not a ray: sampling the visible normal distribution is what turns roughness
	// into a real blur instead of a mip level picked by hand, and the temporal resolve integrates
	// the samples over the frames. The bias bends the sample back towards the mirror direction.
	vec3 V      = normalize(viewPos);
	vec2 Xi     = SampleSequence(gl_FragCoord.xy, ssrPass.flags.w);
	// The lobe the pixel samples. The width multiplier is the artist's handle on how much of the roughness
	// shows up as noise in a frame rather than as blur over the frames.
	float alpha = clamp(roughness * roughness * max(ssrPass.quality.z, 0.01), 0.0001, 1.0);
	vec3 H      = SampleReflectionHalf(V, normal, alpha, Xi, clamp(ssrPass.temporal.x, 0.0, 1.0));
	vec3 rayDir = reflect(V, H);

	// Push the ray start above the reconstructed surface. The further the shading normal leans away
	// from it, the bigger the push has to be, which is what keeps bumpy surfaces from self reflecting.
	float divergence = 1.0 - pow(clamp(dot(normal, geoNormal), 0.0, 1.0), 8.0);
	viewPos += geoNormal * (0.01 + 0.02 * linearDepth) * divergence;

	// A ray that immediately points into the surface would self intersect: bounce it once.
	if (dot(rayDir, geoNormal) < 0.0)
	{
		rayDir = normalize(reflect(rayDir, geoNormal));
	}

	// A ray pointing back at the camera cannot hit anything the depth buffer holds: what it reflects sits
	// behind the viewer. That is a miss like any other, so the pixel is left to the forward pass - the only
	// place that knows about the scene's reflection probes - and the trace contributes nothing. Writing the
	// environment here with a coverage of one is what painted the middle of a sphere with the sky while the
	// probe's own reflection, which the shading model had already computed, was replaced by it. The early exit
	// also skipped the debug views, which is why the sky used to show up even in the confidence view.
	if (rayDir.z > 0.0)
	{
		fragColor = DebugViewEnabled() ? vec4(0.0, 0.0, 0.0, 1.0) : vec4(0.0);
		return;
	}

	// Per pixel jitter of the first step. The marching error becomes noise that the resolve below
	// averages out, instead of a stable banding pattern along the surface. Kept well under a full
	// step so what is left is small enough to be filtered.
	float jitter      = InterleavedGradientNoise(gl_FragCoord.xy) * 0.35;

	// The march advances in screen space: a step covers `stepPixels` pixels of screen movement, so the
	// whole budget covers `stepCount * stepPixels` pixels (the screen diagonal) whatever the angle,
	// and `stepCount` selects the density. A world space step instead samples the near field finely
	// and the far field coarsely, which is what slices a grazing reflection into bands.
	//
	// The view plane projection of the ray direction is what turns a screen movement into a world
	// step: a steep ray (a floor right in front of the camera) moves less screen distance per world
	// unit, so without it such a ray covers only a fraction of the screen and the reflection drops to
	// the forward pass's with a hard edge. The camera's far plane is the range limit, checked per iteration:
	// nothing past it is in the depth buffer for a ray to find.
	//
	// The requested step count is a uniform used exactly as given; SSR_STEP_COUNT is only the
	// compile time bound of the loop, so the setting never gets rounded to a shader variant.
	float stepCount   = max(ssrPass.flags.y, 1.0);
	float pixelWorld  = 2.0 / (ssrPass.projParams.y * ssrPass.screenParams.w);
	float pixelScale  = pixelWorld / max(length(rayDir.xy), 0.05);
	float stepPixels  = max(length(ssrPass.screenParams.zw) / stepCount, 2.0);
	float maxDistance = ssrPass.params.y;

	// The march runs on the distance along the ray alone. Projected, the ray is a line in homogeneous screen
	// coordinates (xy: uv * depth, z: depth), so a position on it is one division away.
	vec3 rayStart = SsrProjectHomogeneous(viewPos);
	vec3 raySlope = SsrProjectHomogeneous(rayDir);

	// Where the ray leaves the screen or the camera's range. Each border is a value that falls to zero along the ray.
	float rayEnd = maxDistance;
	rayEnd       = min(rayEnd, BorderDistance(rayStart.x, raySlope.x));
	rayEnd       = min(rayEnd, BorderDistance(rayStart.y, raySlope.y));
	rayEnd       = min(rayEnd, BorderDistance(rayStart.z - rayStart.x, raySlope.z - raySlope.x));
	rayEnd       = min(rayEnd, BorderDistance(rayStart.z - rayStart.y, raySlope.z - raySlope.y));

	// Distance one step covers, per unit of depth.
	float stepScale  = pixelScale * stepPixels;
	float rayDist    = stepScale * rayStart.z * jitter;
	vec2 hitUV       = vec2(0.0);
	float hitDistance = 0.0;
	float hitDepthOut = 0.0;
	float hitError    = 0.0;
	float confidence  = 0.0;

	// Delta of the previous sample, so a ray that jumped over the whole thickness in one step (what
	// happens at shallow angles and over thin geometry) is still recognized as a crossing.
	float prevDelta  = -1.0;

	// Iterations the march consumed. A hierarchical march is supposed to spend fewer of them for the
	// same picture, which is what the debug view below reports: it is the only honest measure of what
	// the depth hierarchy buys, since the picture itself is the same either way.
	float marchedIterations = 0.0;

	// Marching and refining are two loops, one inside the other, and not one: a gpu runs the pixels of a group together,
	// and a ray that stops in the middle of the march to refine its hit makes the whole group wait, once for every step
	// at which one of them does. This way the group marches until all of its rays have a candidate and refines them
	// together. A candidate that is turned down sends its ray back into the march where it left it.
	int stepIndex      = 0;
	float prevDist     = rayDist;
	float thicknessNow = ssrPass.params.z;

	for (int candidate = 0; candidate < SSR_STEP_COUNT; ++candidate)
	{
		bool found = false;
		while (stepIndex < SSR_STEP_COUNT && float(stepIndex) < stepCount && rayDist < rayEnd)
		{
			++stepIndex;
			marchedIterations += 1.0;

			// The last step ends on the border, not past it: the part of it still on screen can cross a surface, as a
			// ray aimed at the top of a wall near the frame border does.
			prevDist = rayDist;
			rayDist  = min(rayDist + stepScale * (rayStart.z + raySlope.z * rayDist), rayEnd);

			vec3 rayPoint    = rayStart + raySlope * rayDist;
			float rayDepth   = rayPoint.z;
			vec2 rayUV       = rayPoint.xy / rayDepth;
			float sceneDepth = textureLod(s_marchDepth, rayUV, 0.0).r;

			// One screen pixel spans more depth the further away and the more parallel the surface is to the
			// view. A fixed thickness then ends up thinner than a single pixel, so the hit test flips
			// between neighbouring scanlines: widen it to at least a few pixels worth of depth.
			thicknessNow = max(ssrPass.params.z, pixelWorld * rayDepth * SSR_THICKNESS_PIXELS);

			// Positive delta means the ray walked behind the geometry at that pixel. Inside the thickness
			// it is a regular candidate; a delta that flipped from in front to behind between two samples
			// is a candidate as well, because a shallow ray or a thin surface can be skipped whole. How
			// much of either is trusted is decided by the confidence below, which is what keeps grazing
			// rays from hatching between hit and miss.
			// The sky is infinitely far, so the ray is always in front of it. Its stored depth of zero would
			// otherwise give a positive delta and hide the next real crossing.
			float delta   = sceneDepth > 0.0 ? rayDepth - sceneDepth : -1.0;
			bool inside   = delta > 0.0 && delta < thicknessNow;
			bool crossing = prevDelta <= 0.0 && delta > 0.0;
			prevDelta     = delta;

			if (sceneDepth > 0.0 && (inside || crossing))
			{
				found = true;
				break;
			}
		}

		if (!found)
		{
			break;
		}

		// Refine the crossing between the last two positions.
		float lo = prevDist;
		float hi = rayDist;
		for (int j = 0; j < 6; ++j)
		{
			float mid     = (lo + hi) * 0.5;
			vec3 midPoint = rayStart + raySlope * mid;

			if (midPoint.z - SceneLinearDepth(midPoint.xy / midPoint.z) > 0.0)
			{
				hi = mid;
			}
			else
			{
				lo = mid;
			}
		}

		vec3 hitPoint  = rayStart + raySlope * hi;
		vec2 refinedUV = hitPoint.xy / hitPoint.z;

		float hitDepth = SceneLinearDepth(refinedUV);
		if (hitDepth <= 0.0)
		{
			continue;
		}

		// How far the bisected crossing is from the surface it belongs to.
		float miss = length(viewPos + rayDir * hi - SsrViewPos(refinedUV, hitDepth));

		// The stored shading normal, used to reject backfaces below.
		vec3 hitNormal   = normalize(mat3(ssrPass.view) * decodeNormal(textureLod(s_normalDepth, refinedUV, 0.0).rg));

		// Refine onto the plane of the surface at the hit pixel, built from a wider depth neighbourhood
		// than one texel so the stored depth quantization does not dominate its orientation. The result
		// is continuous in the ray parameters and exact where the surface is flat, so the hit slides
		// smoothly instead of snapping to the depth texel grid. The bisection stays as the fallback for
		// a plane that is degenerate or that projects off screen; a poor plane shows up as a large miss
		// and fades out through the confidence below.
		vec3 surfaceNorm = GeometricNormal(refinedUV, hitDepth, SSR_PLANE_NORMAL_STEP);
		float planeDenom = dot(surfaceNorm, rayDir);
		if (abs(planeDenom) > 0.0001)
		{
			float planeT = dot(surfaceNorm, SsrViewPos(refinedUV, hitDepth) - viewPos) / planeDenom;
			if (planeT > 0.0)
			{
				vec3 planePos = viewPos + rayDir * planeT;
				vec2 planeUV;
				if (SsrProjectToUV(planePos, planeUV))
				{
					float planeDepth = SceneLinearDepth(planeUV);
					if (planeDepth > 0.0)
					{
						refinedUV = planeUV;
						hitDepth  = planeDepth;
						miss      = length(planePos - SsrViewPos(planeUV, planeDepth));
					}
				}
			}
		}

		// Reject the hits the ray walked through: a surface whose normal agrees with the ray is seen from
		// behind, and the depth buffer holds its front. This is checked at any distance, not only next to
		// the ray start. A short step (a high step count) runs its first tests while the ray is still a
		// hair above the surface it left, the stored depth there reads as a crossing, and the "hit" is the
		// reflecting floor itself: its own color and shadows show through as holes in the reflection.
		// Rejecting it lets the march go on to the wall the ray is actually heading for.
		if (dot(rayDir, hitNormal) >= 0.0)
		{
			continue;
		}

		// Trust the hit by how close the ray actually got to the surface it crossed: a grazing
		// crossing touches the reconstructed surface far away and fades out instead of popping.
		float conf = 1.0 - smoothstep(0.0, thicknessNow, miss);
		conf      *= conf;

		if (conf <= 0.0)
		{
			continue;
		}

		hitUV        = refinedUV;
		hitDistance  = hi;
		hitDepthOut  = hitDepth;
		hitError     = miss;
		confidence   = conf;
		break;
	}

	// No fade along the ray. The march covers the screen diagonal and its range is the far plane, so neither
	// limit falls inside the frame where a fade could hide it; the screen border fade is the one edge a hit
	// can actually run into.
	//
	// No fade on the incidence angle. A shallow surface is exactly where a reflection is wanted, and a
	// threshold there is a threshold on a camera dependent value: lowering the camera puts a large part of
	// a floor below it at once, and the reflection disappears in a single frame. No gloss fade either: a
	// rough surface keeps its reflection, the blur it needs comes from the sampled direction and the
	// temporal resolve, not from fading the whole reflection out.
	float hitPixels = length((hitUV - uv) * ssrPass.screenParams.zw);

	// A hit on the pixel's own neighbourhood is the surface reflecting itself: the march starts a fraction
	// of a step along the ray, so an immediate crossing is a depth test artifact and not a reflection.
	float minAdvance = smoothstep(0.0, 2.0, hitPixels);

	float trust = 0.0;
	if (confidence > 0.0)
	{
		trust = clamp(confidence * EdgeFade(hitUV) * minAdvance * ssrPass.params.x, 0.0, 1.0);
	}

	// Confidence and the screen border both hand the pixel back to the forward pass's own reflection, the one
	// that knows about the scene's probes. They do it through the coverage written below, not by blending the
	// radiance towards the sky: a faded hit mixed with the sky and written with full coverage is what turned
	// the screen border into a sky coloured band over a probe lit floor. Losing the screen space hit never
	// loses the reflection: it only makes it coarser.
	//
	// The hit color is read at full resolution. A rough surface gets its blur from the sampled lobe and the
	// temporal resolve; a mip picked from the reflection cone on top of that showed no visible difference.
	//
	// This pass runs before the frame is shaded, so the color is the previous frame's, read where the hit was on
	// that screen. A hit that was not on it has no color and is a miss.
	vec3 hitRadiance = vec3(0.0);
	vec2 hitPrevUV;
	if (confidence > 0.0 && (ssrPass.temporal.y > 0.5 || !SsrPreviousUV(SsrViewPos(hitUV, hitDepthOut), hitPrevUV)))
	{
		confidence = 0.0;
	}

	if (confidence > 0.0)
	{
		hitRadiance = textureLod(s_diffuseColor, hitPrevUV, 0.0).rgb;

		// The color already holds the reflections of the frame before. A value that is not a number would come back
		// through them every frame from here on.
		if (any(isnan(hitRadiance)) || any(isinf(hitRadiance)))
		{
			hitRadiance = vec3(0.0);
		}
		fragHit = vec4(hitDistance, 0.0, 0.0, 1.0);
	}
	else
	{
		// A miss ends at the last position the march reached.
		fragHit = vec4(max(rayDist, 0.001), 0.0, 0.0, 1.0);
	}

	// A miss contributes nothing. The pixel keeps the forward pass's own reflection - the one that knows
	// about the scene's probes - and the coverage the trace writes is what tells the composite to leave it
	// alone. Writing the sky here instead is what painted a probe lit surface with the sky for the frames its
	// coverage took to fade. A hit writes its radiance as it is; how much of it reaches the pixel is the trust.
	vec3  radiance = confidence > 0.0 ? hitRadiance : vec3(0.0);
	float coverage = confidence > 0.0 ? trust : 0.0;

	// Debug view: show what this pass produces at each stage, so an artifact is told apart instead
	// of guessed at. The resolve pass hands these through unchanged.
	if (DebugViewEnabled())
	{
		int mode = DebugViewMode();
		if (mode == SSR_DEBUG_CONFIDENCE)
		{
			fragColor = vec4(vec3(trust), 1.0);
			return;
		}
		if (mode == SSR_DEBUG_HIT_UV)
		{
			fragColor = vec4(hitUV, 0.0, 1.0);
			return;
		}
		if (mode == SSR_DEBUG_LENGTH)
		{
			fragColor = vec4(vec3(clamp(hitDistance / SSR_DEBUG_LENGTH_RANGE, 0.0, 1.0)), 1.0);
			return;
		}
		if (mode == SSR_DEBUG_MARCH_COST)
		{
			// Fraction of the step budget this pixel spent. Bright means the march ran out of iterations,
			// which on a phone is the number that matters: it is what a lower budget would truncate.
			fragColor = vec4(vec3(marchedIterations / max(stepCount, 1.0)), 1.0);
			return;
		}
		// The two random numbers this pixel's lobe sample was drawn from. Per pixel blue noise reads as fine
	// grain here; a value that is flat across the screen would mean every pixel shares one sample.
	if (mode == SSR_DEBUG_SAMPLE)
	{
		fragColor = vec4(fract(Xi), 0.0, 1.0);
		return;
	}

	if (mode == SSR_DEBUG_HIT_ERROR)
		{
			// How far the ray ended up from the surface it crossed, in units of the thickness. Bright
			// bands here mean the depth the march compared against is wrong or too coarse.
			fragColor = vec4(vec3(hitError / max(ssrPass.params.z, 0.001)), 1.0);
			return;
		}

		fragColor = vec4(radiance * coverage, coverage);
		return;
	}

	// rgb: the reflection, a: how much of the pixel the screen space ray answers - the hit's trust, zero on a
	// miss. Zero means the pixel is left alone, which is what keeps the forward pass's own reflection - the one
	// that knows about the scene's reflection probes and falls back to the sky only where a probe does not
	// reach. The trust moves with the sampled direction, so the resolve does not take it as it is: it
	// accumulates it across frames, which is what keeps a noisy confidence from making the reflection pulse.
	fragColor = vec4(radiance, coverage);
}

	-->
	</source>
</shader>
