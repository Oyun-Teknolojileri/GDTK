<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "ssrCommonInc.shader" />
	<include name = "normalEncodingInc.shader" />
	<texture slot = "0" name = "s_trace" />
	<texture slot = "1" name = "s_avgRadiance" />
	<texture slot = "2" name = "s_history" />
	<texture slot = "3" name = "s_historyCount" />
	<texture slot = "4" name = "s_normalDepth" />
	<texture slot = "5" name = "s_normalDepthPrev" />
	<texture slot = "6" name = "s_hit" />
	<source>
	<!--

precision highp float;
precision highp int;

TK_LOC(2) in vec2 v_texture;

// rgb: the accumulated reflection, a: how much of the pixel it answers. The forward shader reads both, and so does
// the next frame.
layout (location = 0) out vec4 fragColor;

// r: how many samples the accumulation holds for this pixel, over SSR_COUNT_SCALE.
layout (location = 1) out vec4 fragCount;

// The targets hold 16 bits or less a channel, half precision fetches lose nothing.
TK_SAMPLER_BINDING(0) uniform mediump sampler2D s_trace;           // rgb: this frame's reflection, a: coverage (the hit's trust).
TK_SAMPLER_BINDING(1) uniform mediump sampler2D s_avgRadiance;     // 1/8 resolution average of the trace.
TK_SAMPLER_BINDING(2) uniform mediump sampler2D s_history;         // rgb: accumulated reflection, a: coverage.
TK_SAMPLER_BINDING(3) uniform mediump sampler2D s_historyCount;    // r: accumulated sample count, over SSR_COUNT_SCALE.
TK_SAMPLER_BINDING(4) uniform mediump sampler2D s_normalDepth;     // rg: world normal, b: depth, a: roughness.
TK_SAMPLER_BINDING(5) uniform mediump sampler2D s_normalDepthPrev; // The same g buffer, one frame ago.
TK_SAMPLER_BINDING(6) uniform mediump sampler2D s_hit;             // r: how far the ray went.

// Samples the accumulation may hold, as a share of the configured maximum. A rough surface needs many
// samples to settle and a smooth one settles in a couple, so the cap follows the roughness: without it a
// rough surface carries a long history it can not use, and a smooth one takes too long to converge.
#define SSR_SAMPLES_FOR_ROUGHNESS(r) (1.0 - exp(-(r) * 100.0))

// Below this roughness the reflection is the mirror direction, sampled deterministically. There is
// nothing to average out, so the pixel takes this frame's sample as it is: that is what keeps a mirror
// free of both shimmer and ghosting, and it is the reference's mirror/glossy split.
#define SSR_MIRROR_ROUGHNESS 0.0001

// Multiplier on the standard deviation of the local statistics. The reference uses 1.4; below 1 the clip
// is so tight that the accumulation can never hold anything this frame did not produce.
#define SSR_CLIP_SCALE 1.4

// Share of the 1/8 resolution average in the clipped box. It carries the low frequency the local window
// can not see, so a neighbourhood that happens to agree on a wrong value is still pulled back.
#define SSR_AVG_RADIANCE_WEIGHT 0.2

// The sample count is stored as a fraction of this: its target holds zero to one, where a plain count is cut to one
// sample.
#define SSR_COUNT_SCALE 64.0

// Vote of a ray that hit nothing in that average. It ended somewhere on the way, so its length is only a hint, but
// one that is far better than none: see the image candidate.
#define SSR_LENGTH_MISS_WEIGHT 0.1

// How fast a history is dropped as the surface it was written for leaves the plane of this one. In inverse units of
// the distance to the eye: at 40, a gap of 2 percent of the distance leaves less than half.
#define SSR_PLANE_SHARPNESS 40.0

// The same for the power of the normals' cosine and for the difference of the roughness.
#define SSR_HISTORY_NORMAL_SHARPNESS    16.0
#define SSR_HISTORY_ROUGHNESS_SHARPNESS 8.0

// Share of the surface candidate's match the image candidate has to reach to be taken.
#define SSR_IMAGE_PREFERENCE 0.9

// Edge stopping of the spatial filter, in powers of two: the falloff over the squared difference of the normals, which
// is their cosine to the power of 128, and the falloff over the relative depth.
#define SSR_NORMAL_SHARPNESS 92.332
#define SSR_DEPTH_SHARPNESS  11.5416

// Share of the 1/8 resolution average mixed into every new sample, ballast against a firefly.
#define SSR_AVG_RADIANCE_PULL 0.05

// How much a neighbouring pixel is the same surface. The normal has to agree and the depth has to be
// within what a hole of this distance spans; both terms are ratios, so nothing is tuned per scene scale.
//
// Every input is a 16 bit float already, so the tap is worked out at that precision, which a mobile gpu does two
// values at a time. The normals are compared by their difference and not by their cosine: near one the cosine has
// hardly any bits left at this precision.
mediump float SurfaceWeight(mediump vec3 normal, mediump float depth, mediump float inverseDepth, mediump vec4 neighbour)
{
	if (neighbour.b <= 0.0 || !SsrHasNormal(neighbour))
	{
		return 0.0;
	}

	mediump vec3  apart = normal - decodeNormalHalf(neighbour.rg);
	mediump float gap   = abs(depth - neighbour.b) * inverseDepth;

	return exp2(-SSR_NORMAL_SHARPNESS * dot(apart, apart) - SSR_DEPTH_SHARPNESS * gap);
}

// Distance between two radiance values. The exponential bounds a firefly's vote instead of letting it
// drag the average on its own.
mediump float RadianceWeight(mediump vec3 center, mediump vec3 other)
{
	return max(exp(-0.7 * length(center - other)), 0.01);
}

// Vote of a ray in the average of the ray lengths.
mediump float LengthWeight(mediump float coverage)
{
	return coverage > 0.0 ? 1.0 : SSR_LENGTH_MISS_WEIGHT;
}

// How much the surface the previous frame had at `prevUV` is the surface of this pixel: the same plane, the same
// orientation and the same roughness. Measured against the plane and not the depth, because the reflected image is
// looked up at another point of the same floor, whose depth differs while the surface does not.
//
// `plane` is the plane of this pixel in the view space of the previous frame.
float HistoryMatch(vec2 prevUV, vec4 plane, vec3 worldNormal, float depth, float roughness)
{
	vec4 prev = texture(s_normalDepthPrev, prevUV);
	if (prev.b <= 0.0 || !SsrHasNormal(prev))
	{
		return 0.0;
	}

	// Both frames are drawn with the same lens.
	float gap    = abs(dot(plane, vec4(SsrViewPos(prevUV, prev.b), 1.0))) / max(depth, 0.001);
	float cosine = max(dot(worldNormal, decodeNormal(prev.rg)), 1e-6);

	return exp(SSR_HISTORY_NORMAL_SHARPNESS * log(cosine) - SSR_PLANE_SHARPNESS * gap -
	           SSR_HISTORY_ROUGHNESS_SHARPNESS * abs(prev.a - roughness));
}

// Pulls a value into the box around `centre` with the given extent, along the line to the centre. Used to
// clip the history into what this frame produced.
vec3 ClipAabb(vec3 centre, vec3 extent, vec3 value)
{
	vec3  offset = value - centre;
	vec3  unit   = offset / extent;
	float reach  = max(abs(unit.x), max(abs(unit.y), abs(unit.z)));

	return reach > 1.0 ? centre + offset / reach : value;
}

// Sums of the spatial filter. The ones of the radiance hold more than 16 bits can.
float         g_weightSum;
vec3          g_filtered;
float         g_squareSum;
mediump float g_coverSum;
mediump float g_coverWeight;
mediump float g_lengthWeight;
float         g_inverseLength;

// Adds the sample `offset` texels away. `eyeDistance` is above zero for the taps that also vote for the ray length.
void AddTap(vec2 offset, vec2 texel, mediump vec3 normal, mediump float depth, mediump float inverseDepth,
            mediump vec3 avgRadiance, float eyeDistance)
{
	vec2          uv     = v_texture + offset * texel;
	mediump float weight = SurfaceWeight(normal, depth, inverseDepth, texture(s_normalDepth, uv));
	mediump vec4  trace  = texture(s_trace, uv);

	g_coverSum    += trace.a * weight;
	g_coverWeight += weight;

	if (eyeDistance > 0.0)
	{
		mediump float vote = LengthWeight(trace.a) * weight;
		g_lengthWeight    += vote;
		g_inverseLength   += vote / (eyeDistance + texture(s_hit, uv).r);
	}

	weight       *= RadianceWeight(avgRadiance, trace.rgb) * trace.a;

	vec3 radiance = trace.rgb;
	vec3 weighted = radiance * weight;
	g_weightSum  += weight;
	g_filtered   += weighted;
	g_squareSum  += dot(radiance, weighted);
}

void main()
{
	vec2  uv    = v_texture;
	vec4  gBuf  = texture(s_normalDepth, uv);
	float depth = gBuf.b;

	fragColor = vec4(0.0);
	fragCount = vec4(0.0);

	// Not a reflective surface: nothing to accumulate, and the composite leaves the pixel to the forward
	// shading.
	if (depth <= 0.0 || gBuf.a >= ssrPass.params.w || !SsrHasNormal(gBuf))
	{
		return;
	}

	float roughness   = gBuf.a;
	vec3  worldNormal = decodeNormal(gBuf.rg);
	vec4  center    = texture(s_trace, uv);

	// A debug view shows what the trace produced for this frame, so it has to bypass the accumulation: a
	// resolved debug view is a temporal average of the very thing that is being looked at.
	if (ssrPass.flags.x > 0.5)
	{
		fragColor = center;
		return;
	}

	// A mirror is sampled along the exact mirror direction: there is nothing to average and nothing to ghost, so it
	// takes this frame's sample as it is.
	if (roughness < SSR_MIRROR_ROUGHNESS)
	{
		fragColor = center;
		fragCount = vec4(1.0 / SSR_COUNT_SCALE, 0.0, 0.0, 0.0);
		return;
	}

	// --- spatial filter of this frame's samples -------------------------------------------------------
	// The window is in texels of the resolution the reflection was traced at. Every sample votes for the radiance by
	// its trust: a miss carries no radiance - its rgb is zero, not a reflection. It does vote for the coverage. One
	// ray says all or nothing about a pixel, and taken alone that made the handover to the cubemap flicker; the share
	// of the rays around it that hit is what the pixel really sees.
	vec2  texel       = ssrPass.screenParams.xy / max(ssrPass.quality.y, 0.001);
	vec3  avgRadiance = texture(s_avgRadiance, uv).rgb;
	float inverseDepth = 1.0 / max(depth, 0.001);

	g_weightSum   = RadianceWeight(avgRadiance, center.rgb) * center.a;
	g_filtered    = center.rgb * g_weightSum;
	g_squareSum   = dot(center.rgb, center.rgb) * g_weightSum;
	g_coverSum    = center.a;
	g_coverWeight = 1.0;

	// The distance of the reflected image from the eye, averaged as its inverse. That is what the image's movement on
	// the screen is proportional to, and it keeps one ray that ran to the horizon from outvoting the rest.
	float eyeDistance   = length(SsrViewPos(uv, depth));
	g_lengthWeight    = LengthWeight(center.a);
	g_inverseLength   = g_lengthWeight / (eyeDistance + texture(s_hit, uv).r);

	// The Halton(2,3) offsets the reference filters with, stretched to +-3 texels. Written out, because a table indexed
	// by a loop counter goes through memory on a mobile gpu. The quality setting drops the last nine.
	AddTap(vec2( 0.0,  1.0), texel, worldNormal, depth, inverseDepth, avgRadiance, eyeDistance);
	AddTap(vec2(-2.0,  1.0), texel, worldNormal, depth, inverseDepth, avgRadiance, eyeDistance);
	AddTap(vec2( 2.0, -3.0), texel, worldNormal, depth, inverseDepth, avgRadiance, eyeDistance);
	AddTap(vec2(-3.0,  0.0), texel, worldNormal, depth, inverseDepth, avgRadiance, eyeDistance);
	AddTap(vec2( 1.0,  2.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
	AddTap(vec2(-1.0, -2.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
	if (ssrPass.quality.x > 6.0)
	{
		AddTap(vec2( 3.0,  0.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2(-3.0,  3.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2( 0.0, -3.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2(-1.0, -1.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2( 2.0,  1.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2(-2.0, -2.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2( 1.0,  0.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2( 0.0,  2.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
		AddTap(vec2( 3.0, -1.0), texel, worldNormal, depth, inverseDepth, avgRadiance, 0.0);
	}

	float newCover = clamp(g_coverSum / g_coverWeight, 0.0, 1.0);

	// --- reprojection ---------------------------------------------------------------------------------
	// Image candidate. A reflection does not move with the surface that shows it, it moves like the image behind that
	// surface: as far past it, along the view ray, as the reflected ray went. The surface candidate alone leaves the
	// image standing on the floor while the camera moves, which is the smear behind a reflection.
	vec3 viewPos     = SsrViewPos(uv, depth);
	vec3 planeNormal = mat3(ssrPass.prevView) * worldNormal;
	vec4 plane       = vec4(planeNormal, -dot(planeNormal, (ssrPass.viewToPrevView * vec4(viewPos, 1.0)).xyz));

	vec2  prevUV  = uv;
	float match   = 0.0;
	if (ssrPass.temporal.y <= 0.5)
	{
		vec3 imagePos = normalize(viewPos) * (g_lengthWeight / g_inverseLength);
		if (SsrPreviousUV(imagePos, prevUV))
		{
			match = HistoryMatch(prevUV, plane, worldNormal, depth, roughness);
		}

		// Surface candidate: where this pixel was last frame, through the camera motion. An object's own motion is not
		// followed, its history fails the match. It has to be clearly better, so a good image match settles it.
		if (match < SSR_IMAGE_PREFERENCE)
		{
			vec2 surfaceUV;
			if (SsrPreviousUV(viewPos, surfaceUV))
			{
				float surfaceMatch = HistoryMatch(surfaceUV, plane, worldNormal, depth, roughness);
				if (match < surfaceMatch * SSR_IMAGE_PREFERENCE)
				{
					prevUV = surfaceUV;
					match  = surfaceMatch;
				}
			}
		}
	}

	float cap     = max(8.0, ssrPass.denoiser.x * SSR_SAMPLES_FOR_ROUGHNESS(roughness));
	vec4  history = match > 0.0 ? texture(s_history, prevUV) : vec4(0.0);
	float count   = match > 0.0 ? texture(s_historyCount, prevUV).r * SSR_COUNT_SCALE : 0.0;
	count         = clamp(count * match + 1.0, 1.0, cap);

	// No ray around here found anything. The pixel keeps the reflection it had and loses weight, so it settles on the
	// cubemaps over a few frames instead of jumping.
	if (g_weightSum <= 0.0)
	{
		fragColor = vec4(history.rgb, history.a * match * clamp(ssrPass.denoiser.w, 0.0, 0.99));
		fragCount = vec4(count / SSR_COUNT_SCALE, 0.0, 0.0, 0.0);
		return;
	}

	vec3  localMean     = g_filtered / g_weightSum;
	float localVariance = max(g_squareSum / g_weightSum - dot(localMean, localMean), 0.0);

	// --- variance clipping and blend ------------------------------------------------------------------
	// The local statistics bound what the history may contribute, widened towards the frame's average
	// radiance so the low frequency the window can not see is not clipped away. The mean leans the same
	// way, which keeps a pixel that sits next to a large change from holding its old value.
	vec3 mean   = mix(localMean, avgRadiance, SSR_AVG_RADIANCE_WEIGHT);
	vec3 extent = max((vec3(sqrt(localVariance)) + vec3(length(localMean - avgRadiance))) *
	                      max(ssrPass.denoiser.y, 0.0) * SSR_CLIP_SCALE,
	                  vec3(1e-4));

	vec3 clippedHistory = ClipAabb(mean, extent, history.rgb);
	vec3 newSignal      = mix(localMean, avgRadiance, SSR_AVG_RADIANCE_PULL);

	// The history keeps the share of the setting where the surface matches, and never more than its samples are
	// worth: a pixel that just came into view averages its first frames evenly instead of holding on to the first.
	float blend = min(clamp(ssrPass.denoiser.z, 0.0, 0.99) * smoothstep(0.0, 1.0, match), 1.0 - 1.0 / count);

	// Radiance and coverage are averaged together, the radiance weighed by the coverage it came with. A frame in which
	// few rays hit then says little about the color as well.
	float coverage = mix(newCover, history.a, blend);
	vec3  result   = mix(newSignal * newCover, clippedHistory * history.a, blend) / max(coverage, 1e-4);

	if (any(isnan(result)) || any(isinf(result)))
	{
		result   = vec3(0.0);
		coverage = 0.0;
	}

	fragColor = vec4(result, coverage);
	fragCount = vec4(count / SSR_COUNT_SCALE, 0.0, 0.0, 0.0);
}

	-->
	</source>
</shader>
