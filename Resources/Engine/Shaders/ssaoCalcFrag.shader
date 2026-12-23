<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "normalEncodingInc.shader" />
	<include name = "ssaoCalcPassDataInc.shader" />
	<texture slot = "1" name = "s_normalDepth" />
	<texture slot = "2" name = "s_linearDepth" />
	<define name = "KERNEL_SIZE" val = "16,8,32" />
	<source>
	<!--

precision highp float;

out vec4 fragColor;

in vec3 v_pos;
in vec3 v_normal;
in vec2 v_texture;

TK_SAMPLER_BINDING(1) uniform sampler2D s_normalDepth; // packed normal (RG) + linear depth (B)
TK_SAMPLER_BINDING(2) uniform sampler2D s_linearDepth; // linear depth alone, see ssaoDepthFrag.shader

vec3 reconstructViewPos(vec2 uv, float linearDepth)
{
	vec2 ndc = uv * 2.0 - 1.0;
#ifdef VULKAN
	// fullQuadVert flips v_texture.y for Vulkan's top-down tex coords, but the projection
	// matrix is GL-style (positive y_view → positive NDC.y), so map the flipped UV back to
	// the projection's NDC convention before inverse-projecting.
	ndc.y = -ndc.y;
#endif
	vec4 clipPos = vec4(ndc, 0.0, 1.0);
	vec4 viewPos = ssaoCalc.inverseProjection * clipPos;
	vec3 viewDir = viewPos.xyz / viewPos.w;
	// viewDir.z is negative in view space, linearDepth is positive
	return viewDir * (linearDepth / -viewDir.z);
}

// A view space vector as the search needs it: xy over z is its place on screen, from the centre and in texture
// coordinates, z its linear depth. Linear, so the tangent frame is projected once for all the samples.
// clip.x = P00*x + P20*z, clip.y = P11*y + P21*z, clip.w = -z
vec3 projectView(vec3 v)
{
	vec2 clip = vec2(ssaoCalc.projParams.x * v.x + ssaoCalc.projParams.z * v.z,
	                 ssaoCalc.projParams.y * v.y + ssaoCalc.projParams.w * v.z);
#ifdef VULKAN
	clip.y = -clip.y; // The mirror of the flip in reconstructViewPos.
#endif
	return vec3(clip * 0.5, -v.z);
}

void main()
{
	vec2 texCoord = v_texture;
	vec4 normalDepthData = texture(s_normalDepth, texCoord);

	vec3 normal = decodeNormal(normalDepthData.rg);
	float linearDepth = normalDepthData.b;

	// A pixel the prepass did not draw - the sky, and anything else that left the target at its
	// clear value - has no depth to reconstruct a position from: the reconstruction would divide by
	// a zero view z, land the position at the camera, and project every sample to infinity, which
	// samples as an edge texel and comes out fully occluded. There is nothing there to occlude, so
	// say so and leave the term at one.
	if (linearDepth <= 0.0)
	{
		fragColor = vec4(1.0, 0.0, 0.0, 1.0);
		return;
	}

	vec3 fragPos = reconstructViewPos(texCoord, linearDepth);

	normal = normalize(mat3(ssaoCalc.normalToView) * normal); // World to View

	// Interleaved Gradient Noise for per-pixel random rotation (no texture needed)
	float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
	float angle = noise * 6.283185;
	float cosA = cos(angle);
	float sinA = sin(angle);

	// Build rotated TBN from normal and noise angle
	vec3 t = normalize(cross(normal, abs(normal.y) > 0.99 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0)));
	vec3 b = cross(normal, t);
	vec3 tangent = t * cosA + b * sinA;
	vec3 bitangent = -t * sinA + b * cosA;

	float radius = ssaoCalc.radiusBiasAndPad.x;
	float bias = ssaoCalc.radiusBiasAndPad.y;

	// Keep the search local on screen. A world radius fixed in metres covers hundreds of pixels at
	// distance and a handful up close, so the same 32 samples are dense on near geometry and sparse
	// on far geometry - the map reads as broad soft patches near the camera and as fine noise in the
	// distance, and at a radius of a metre in this scene it was mostly noise. The world radius a
	// pixel budget allows grows linearly with depth, so clamping to it gives every surface the same
	// sample density and lets a small radius do real work at any distance.
	float screenHeight    = ssaoCalc.radiusBiasAndPad.z;
	float maxRadiusPixels = ssaoCalc.radiusBiasAndPad.w;
	float worldPerPixel   = (2.0 * (-fragPos.z)) / (ssaoCalc.projParams.y * screenHeight);
	radius = min(radius, maxRadiusPixels * worldPerPixel);

	// depth-scaled bias: surfaces further away need more bias to avoid acne
	float depthBias = bias * (1.0 + abs(fragPos.z) * 0.1);

	vec3 center     = projectView(fragPos);
	vec3 kernelX    = projectView(tangent) * radius;
	vec3 kernelY    = projectView(bitangent) * radius;
	vec3 kernelZ    = projectView(normal) * radius;
	float invBias   = 1.0 / depthBias;

	// iterate over the sample kernel and calculate occlusion factor
	float occlusion = 0.0;
	for(int i = 0; i < KERNEL_SIZE; ++i)
	{
		vec3 dir      = ssaoCalc.samples[i].xyz;
		vec3 position = center + kernelX * dir.x + kernelY * dir.y + kernelZ * dir.z;
		float depth   = texture(s_linearDepth, position.xy / position.z + 0.5).r;

		// range check & accumulate, both with a smoothstep instead of a hard binary test
		mediump float inRange = clamp(radius / abs(depth - linearDepth), 0.0, 1.0);
		mediump float hidden  = clamp((position.z - depth) * invBias, 0.0, 1.0);
		occlusion += hidden * hidden * (3.0 - 2.0 * hidden) * inRange * inRange * (3.0 - 2.0 * inRange);
	}
	occlusion = max(1.0 - (occlusion / float(KERNEL_SIZE)), 0.0);
	fragColor = vec4(occlusion, 0.0, 0.0, 1.0);
}

	-->
	</source>
</shader>