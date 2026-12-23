<shader>
	<type name = "includeShader" />
	<include name = "ssrPassDataInc.shader" />
	<source>
	<!--

#ifndef SSR_COMMON
#define SSR_COMMON

#ifndef SSR_PI
#define SSR_PI 3.14159265359
#endif

// View space position of a pixel from its positive linear view depth. Mirrors the reconstruction
// SSAOPass does, Vulkan's flipped texture v included.
vec3 SsrViewPos(vec2 uv, float linearDepth)
{
	vec2 ndc = uv * 2.0 - 1.0;
#ifdef VULKAN
	ndc.y = -ndc.y;
#endif
	// The inverse of SsrProjectToUV, without the matrix: every ray needs this a dozen times.
	return vec3((ndc + ssrPass.projParams.zw) / ssrPass.projParams.xy, -1.0) * linearDepth;
}

// A view space position, or a direction, in homogeneous screen coordinates: xy over z is the scene UV, z the linear
// depth. Linear in its input, so the points of a ray are start + slope * distance here as well.
vec3 SsrProjectHomogeneous(vec3 v)
{
	vec2 clip = ssrPass.projParams.xy * v.xy + ssrPass.projParams.zw * v.z;
#ifdef VULKAN
	clip.y = -clip.y;
#endif
	return vec3((clip - v.z) * 0.5, -v.z);
}

// Project a view space position to a scene UV. False when it can not be sampled: behind the camera
// or outside the screen. Same projection parameter trick SSAOPass uses.
bool SsrProjectToUV(vec3 viewPos, out vec2 uv)
{
	if (viewPos.z >= 0.0)
	{
		uv = vec2(0.0);
		return false;
	}

	float invW = -1.0 / viewPos.z;
	uv = vec2(ssrPass.projParams.x * viewPos.x + ssrPass.projParams.z * viewPos.z,
	          ssrPass.projParams.y * viewPos.y + ssrPass.projParams.w * viewPos.z) * invW * 0.5 + 0.5;
#ifdef VULKAN
	uv.y = 1.0 - uv.y;
#endif
	return uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0;
}

// Whether the g buffer holds a normal. A mesh without normals - the lines the editor draws - leaves one that is not a
// number, and through the accumulation that would stay on the screen and reach the bloom.
bool SsrHasNormal(vec4 gBuffer)
{
	return !any(isnan(gBuffer.rg));
}

// Where a view space position of this frame was on the previous frame's screen. False when it was not on it.
bool SsrPreviousUV(vec3 viewPos, out vec2 uv)
{
	vec4 clip = ssrPass.viewToPrevClip * vec4(viewPos, 1.0);
	uv        = clip.xy / max(abs(clip.w), 1e-6) * 0.5 + 0.5;
#ifdef VULKAN
	uv.y = 1.0 - uv.y;
#endif
	return clip.w > 0.0 && all(greaterThan(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)));
}

#endif

	-->
	</source>
</shader>
