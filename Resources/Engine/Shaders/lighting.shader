<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "pbrCommon.shader" />
	<include name = "shadow.shader" />
	<include name = "perDrawDataInc.shader" />
	<define name = "highlightCascades" val="0,1" />
	<define name = "CascadeCount" val="4,3,2,1" />
	<define name = "SingleDirectionalLight" val="0,1" />
	<define name = "LocalLights" val="1,0" />
	<texture slot = "8" name = "s_shadowAtlas" viewType = "2darray" />
	<source>
	<!--
#ifndef LIGHTING_SHADER
#define LIGHTING_SHADER

TK_SAMPLER_BINDING(8)  uniform sampler2DArray s_shadowAtlas; // Shadow atlas

// The forward pass builds this shader for the lights a draw has (ForwardRenderPass::ProgramFor). Code for
// lights that are not there costs time on a tile based phone even though no pixel runs it: the registers it
// needs are taken from the rest of the shader. The first value of each define is right for any set of lights.
//
// CascadeCount           : shadow cascades the shader tells apart, more than there are does no harm.
// SingleDirectionalLight : 1 leaves out the loop over the second and later directional lights.
// LocalLights            : 0 leaves out the point and spot lights and their shadows.

// ---------------------------------------------------------------------------
// Linear-style attenuation
// ---------------------------------------------------------------------------

// Smooth falloff: (1 - d2/r2)2.
float DistanceAttenuation(float distanceSq, float falloff)
{
	// falloff = 1.0 / (radius * radius)
	float factor = clamp(distanceSq * falloff, 0.0, 1.0);
	float f = 1.0 - factor;
	return f * f;
}

// Filament-style spot light angular attenuation
// cosInner and cosOuter are pre-computed cosine values
float SpotAngleAttenuation(float cosAngle, float cosInner, float cosOuter)
{
	float scale = 1.0 / max(cosInner - cosOuter, 1e-4);
	float offset = -cosOuter * scale;
	float attenuation = clamp(cosAngle * scale + offset, 0.0, 1.0);
	return attenuation * attenuation;
}

// Fades shadow towards 1.0 (no shadow) as the distance to the camera approaches the shadow distance.
// Returns a value to blend with shadow.
float ShadowDistanceFade(float distance)
{
	float fade = clamp((distance - graphicConstants.shadowFadeStart) * graphicConstants.shadowFadeScale, 0.0, 1.0);
	return fade * fade;
}

// ---------------------------------------------------------------------------
// Directional shadow
//
// Only what differs from pixel to pixel is worked out here, the rest comes ready from the cpu
// (DirectionalLight::GetShadowData). The uniform blocks are read with constant indices wherever that is
// possible, for the cascade and for the first light: a gpu that knows the address up front reads the
// data ahead of the shader, while an index found on the way costs a memory access in the middle of it.
// On a tile based phone those took longer than the shadow map lookup itself.
// ---------------------------------------------------------------------------

// The first cascade that ends behind a distance along the view axis, or else the last one.
int DirectionalCascadeAt(float viewDistance)
{
	vec4 ends = graphicConstants.cascadeDistances;
	int cascade = CascadeCount - 1;
#if CascadeCount > 3
	cascade = viewDistance < ends.z ? 2 : cascade;
#endif
#if CascadeCount > 2
	cascade = viewDistance < ends.y ? 1 : cascade;
#endif
#if CascadeCount > 1
	cascade = viewDistance < ends.x ? 0 : cascade;
#endif

	return cascade;
}

DirectionalCascadeData GetDirectionalCascade(int lightIndex, int cascade)
{
	DirectionalCascadeData data = directionalShadowArray[lightIndex].cascades[0];
#if CascadeCount > 1
	if (cascade == 1)
	{
		data = directionalShadowArray[lightIndex].cascades[1];
	}
#endif
#if CascadeCount > 2
	if (cascade == 2)
	{
		data = directionalShadowArray[lightIndex].cascades[2];
	}
#endif
#if CascadeCount > 3
	if (cascade == 3)
	{
		data = directionalShadowArray[lightIndex].cascades[3];
	}
#endif

	return data;
}

// Part of a directional light one cascade lets through. firstCascadePos is the surface in the map of the
// first cascade: atlas uv and clip space depth.
float SampleDirectionalShadow(vec3 firstCascadePos, DirectionalCascadeData cascade, float shadowBias)
{
#if CastShadow
	vec3 mapPos = firstCascadePos * cascade.scaleAndLayer.xyz + cascade.offsetAndRange.xyz;
#ifdef VULKAN
	// The atlas was rendered with a negative viewport height, so a map is upside down in its slot, and
	// with GLM_FORCE_DEPTH_ZERO_TO_ONE the clip space depth is in [0, 1] already.
	mapPos.y = cascade.uvRect.y + cascade.uvRect.w - mapPos.y;
	float warpedDepth = WarpDepth(mapPos.z);
#else
	float warpedDepth = WarpSignedDepth(mapPos.z);
#endif

	vec2 moments = SampleShadowMoments(s_shadowAtlas,
	                                   mapPos.xy,
	                                   cascade.scaleAndLayer.w,
	                                   cascade.uvRect,
	                                   graphicConstants.shadowAtlasTexelSize);

	return EvaluateEVSM(moments, warpedDepth, shadowBias, cascade.offsetAndRange.w);
#else
	// No shadow in this frame: nothing is sampled and the term is fully lit.
	return 1.0;
#endif
}

float CalculateDirectionalShadow(int lightIndex, int cascade, vec3 pos, float viewDistance, vec3 viewCamPos, float shadowBias)
{
	vec4 worldPos = vec4(pos, 1.0);
	vec3 firstCascadePos = vec3(dot(directionalShadowArray[lightIndex].worldToFirstCascade[0], worldPos),
	                            dot(directionalShadowArray[lightIndex].worldToFirstCascade[1], worldPos),
	                            dot(directionalShadowArray[lightIndex].worldToFirstCascade[2], worldPos));

	float shadow = SampleDirectionalShadow(firstCascadePos, GetDirectionalCascade(lightIndex, cascade), shadowBias);

#if CascadeBlend && CascadeCount > 1
	// Fade into the next cascade across the far end of this one, so the split does not show
	// as a line across the ground. The band is a fraction of this cascade's own depth span
	// and not a world distance, so it scales with the cascade.
	//
	// The weight is a plain smoothstep and deliberately not dithered: a dithered weight
	// would put a different blend on neighbouring pixels every frame, which is the temporal
	// shimmer the stable cascade fit exists to remove.
	if (cascade < CascadeCount - 1)
	{
		// Keep in sync with CascadeBlendBand in DirectionalLight::GetCascadeViewRange, which widens
		// the next cascade's fit by this band so the blend never samples outside its map.
		const float CascadeBlendBand = 0.15;
		vec4 ends        = graphicConstants.cascadeDistances;
		float splitNear  = cascade == 0 ? 0.0 : (cascade == 1 ? ends.x : ends.y);
		float splitFar   = cascade == 0 ? ends.x : (cascade == 1 ? ends.y : ends.z);
		float span       = max(splitFar - splitNear, 1e-4);
		float fadeFactor = (splitFar - viewDistance) / span;

		if (fadeFactor < CascadeBlendBand)
		{
			DirectionalCascadeData next = GetDirectionalCascade(lightIndex, cascade + 1);
			float nextShadow            = SampleDirectionalShadow(firstCascadePos, next, shadowBias);

			shadow = mix(nextShadow, shadow, smoothstep(0.0, CascadeBlendBand, fadeFactor));
		}
	}
#endif

	float camDist = length(pos - viewCamPos);
	return clamp(shadow + ShadowDistanceFade(camDist), 0.0, 1.0);
}

float CalculateSpotShadow
(
	vec3 pos,
	vec3 lightPos,
	mat4 lightProjView,
	float shadowCameraFar,
	vec2 shadowAtlasCoord,
	float shadowAtlasResRatio,
	int shadowAtlasLayer,
	float lightBleedReduction,
	float shadowBias,
	float lightDistance
)
{
	vec4 fragPosForLight = lightProjView * vec4(pos, 1.0);
	vec3 projCoord = fragPosForLight.xyz / fragPosForLight.w;
	projCoord = projCoord * 0.5 + 0.5;
#ifdef VULKAN
	// Same UV.y origin correction as directional shadow.
	projCoord.y = 1.0 - projCoord.y;
#endif

	float currFragDepth = lightDistance / shadowCameraFar;

	vec2 startCoord = shadowAtlasCoord;
	vec3 coord = vec3(startCoord + shadowAtlasResRatio * projCoord.xy, shadowAtlasLayer);

	float texelSize = graphicConstants.shadowAtlasTexelSize;

	return SampleShadow2D
	(
		s_shadowAtlas,
		coord,
		startCoord,
		startCoord + shadowAtlasResRatio,
		texelSize,
		currFragDepth,
		lightBleedReduction,
		shadowBias
	);
}

float CalculatePointShadow
(
	vec3 pos,
	vec3 lightPos,
	float shadowCameraFar,
	vec2 shadowAtlasCoord,
	float shadowAtlasResRatio,
	int shadowAtlasLayer,
	int shadowMode,
	float lightBleedReduction,
	float shadowBias,
	float precomputedDist
)
{
	vec3 lightToFrag = pos - lightPos;
	float currFragDepth = precomputedDist / shadowCameraFar;

	float texelSize = graphicConstants.shadowAtlasTexelSize;

	return SampleShadowOmni
	(
		s_shadowAtlas,
		shadowAtlasCoord,
		shadowAtlasResRatio,
		shadowAtlasLayer,
		lightToFrag,
		shadowMode,
		texelSize,
		currFragDepth,
		lightBleedReduction,
		shadowBias
	);
}

// ---------------------------------------------------------------------------
// Filament-style surface shading for a single light
// Combines BRDF evaluation with light color, intensity, attenuation, NoL and shadow
// ---------------------------------------------------------------------------

vec3 SurfaceShading
(
	vec3 normal,
	vec3 fragToEye,
	mediump vec3 albedo,
	mediump float metallic,
	float roughness,
	vec3 lightDir,
	vec3 lightColor,
	float lightIntensity,
	float attenuation,
	mediump float shadow,
	mediump vec3 energyCompensation,
	float lightAlpha
)
{
	mediump vec3 F0 = BaseReflectivityPBR(vec3(0.04), albedo, metallic);
	mediump vec3 diffuseColor = albedo * (1.0 - metallic);

	vec3 halfway = normalize(lightDir + fragToEye);

	float NoV = clamp(dot(normal, fragToEye), 1e-4, 1.0);
	float NoL = clamp(dot(normal, lightDir), 0.0, 1.0);
	float NoH = clamp(dot(normal, halfway), 0.0, 1.0);
	float LoH = clamp(dot(lightDir, halfway), 0.0, 1.0);

	// The emitter is not a point: a sun has a disc and a bulb has a sphere, and a highlight narrower than that
	// cannot be drawn at any resolution. Widening the lobe by the emitter's angular radius is what keeps a mirror
	// like surface from carrying a highlight smaller than a pixel, which is the source of the flicker a moving
	// camera sees. Reflection and normal detail are filtered separately, by specularAntiAliasing().
	float alpha = sqrt(roughness * roughness + lightAlpha * lightAlpha);

	// Specular BRDF
	vec3 h = halfway;
	float D = distribution(alpha, NoH, h);
	float V = visibility(alpha, NoV, NoL);
	mediump vec3 F = fresnel(F0, LoH);
	vec3 Fr = (D * V) * F;

	// Diffuse BRDF
	mediump vec3 Fd = diffuseColor * diffuse(roughness, NoV, NoL, LoH);

	// Thin surfaces produce flicker when the view angle is grazing. Fade out the contribution to hide the flickering.
	float edgeFade = smoothstep(0.0, 1.0, NoV); 

	// Combine: Fd + Fr * energyCompensation (Filament style)
	vec3 color = Fd + Fr * energyCompensation * edgeFade;

	// Apply light contribution: color * lightColor * (intensity * attenuation * NoL * shadow)
	return color * lightColor * (lightIntensity * attenuation * NoL * shadow);
}

// Light a surface sends to the eye from one directional light.
vec3 DirectionalLighting
(
	int lightIndex,
	vec3 fragPos,
	float viewPosDepth,
	vec3 normal,
	vec3 fragToEye,
	vec3 viewCamPos,
	mediump vec3 albedo,
	mediump float metallic,
	float roughness,
	mediump vec3 energyCompensation
)
{
	DirectionalLightData light = directionalLightArray[lightIndex];
	vec3 lightDir = normalize(-light.direction);

	// Nothing reaches a surface that faces away, so it has no use for the shadow either.
	if (dot(normal, lightDir) <= 0.0)
	{
		return vec3(0.0);
	}

	float shadow = 1.0;
	vec3 cascadeMultiplier = vec3(1.0);

	if (light.castShadow == 1)
	{
		float viewDistance = abs(viewPosDepth);
		int cascade = DirectionalCascadeAt(viewDistance);

#if highlightCascades
		if (cascade == 0)
		{
			cascadeMultiplier = vec3(4.0, 1.0, 1.0);
		}
		else if (cascade == 1)
		{
			cascadeMultiplier = vec3(1.0, 4.0, 1.0);
		}
		else if (cascade == 2)
		{
			cascadeMultiplier = vec3(1.0, 1.0, 4.0);
		}
		else if (cascade == 3)
		{
			cascadeMultiplier = vec3(4.0, 4.0, 1.0);
		}
#endif

		shadow = CalculateDirectionalShadow(lightIndex, cascade, fragPos, viewDistance, viewCamPos, light.shadowBias);
	}

	// Directional lights have no distance attenuation
	vec3 Lo = SurfaceShading(normal, fragToEye, albedo, metallic, roughness,
		lightDir, light.color, light.intensity, 1.0, shadow, energyCompensation, light.sourceAngle);

	return Lo * cascadeMultiplier;
}

vec3 PBRLighting
(
	vec3 fragPos,
	float viewPosDepth,
	vec3 normal,
	vec3 fragToEye,
	vec3 viewCamPos,
	mediump vec3 albedo,
	mediump float metallic,
	float roughness,
	mediump vec3 energyCompensation
)
{
	vec3 irradiance = vec3(0.0);

	// ----- Directional Lights -----
	// The first one stands outside of the loop for its constant index, see "Directional shadow" above.
	int directionalLightCount = GetActiveDirectionalLightCount();
	if (directionalLightCount > 0)
	{
		irradiance += DirectionalLighting(0, fragPos, viewPosDepth, normal, fragToEye, viewCamPos,
			albedo, metallic, roughness, energyCompensation);
	}

#if !SingleDirectionalLight
	for (int i = 1; i < directionalLightCount; i++)
	{
		irradiance += DirectionalLighting(i, fragPos, viewPosDepth, normal, fragToEye, viewCamPos,
			albedo, metallic, roughness, energyCompensation);
	}
#endif

#if LocalLights
	// ----- Point Lights -----
	for (int i = 0; i < GetActivePointLightCount(); i++)
	{
		int ii = perDraw._activePointLightIndices[i >> 2][i & 3];
		PointLightData light = pointLightArray[ii];

		vec3 fragToLight = light.position - fragPos;
		float lightDistanceSq = dot(fragToLight, fragToLight);
		float lightDistance = sqrt(lightDistanceSq);

		if (lightDistance >= light.radius)
		{
			continue;
		}

		float resRatio = light.shadowAtlasResRatio;
		float falloff = 1.0 / (light.radius * light.radius);
		float attenuation = DistanceAttenuation(lightDistanceSq, falloff);

		vec3 lightDir = fragToLight / lightDistance;

		float shadow = 1.0;
		if (light.castShadow == 1)
		{
			shadow = CalculatePointShadow
			(
				fragPos,
				light.position,
				light.radius,
				light.shadowAtlasCoord,
				resRatio,
				light.shadowAtlasLayer,
				light.shadowMode,
				light.bleedingReduction,
				light.shadowBias,
				lightDistance
			);

			float camDist = length(fragPos - viewCamPos);
			float fade = ShadowDistanceFade(camDist);
			shadow = clamp(shadow + fade, 0.0, 1.0);
		}

		// A sphere of world radius r at distance d subtends r / d radians, which is the lobe widening.
		float pointAlpha = light.sourceRadius > 0.0 ? light.sourceRadius / max(lightDistance, 1e-4) : 0.0;
		vec3 Lo = SurfaceShading(normal, fragToEye, albedo, metallic, roughness,
			lightDir, light.color, light.intensity, attenuation, shadow, energyCompensation, pointAlpha);

		irradiance += Lo;
	}

	// ----- Spot Lights -----
	for (int i = 0; i < GetActiveSpotLightCount(); i++)
	{
		int ii = perDraw._activeSpotLightIndices[i >> 2][i & 3];
		SpotLightData light = spotLightArray[ii];

		vec3 fragToLight = light.position - fragPos;
		float lightDistanceSq = dot(fragToLight, fragToLight);
		float lightDistance = sqrt(lightDistanceSq);

		if (lightDistance >= light.radius)
		{
			continue;
		}

		float resRatio = light.shadowAtlasResRatio;
		float falloff = 1.0 / (light.radius * light.radius);
		float attenuation = DistanceAttenuation(lightDistanceSq, falloff);

		// Filament-style spot cone attenuation
		vec3 lightDirNorm = fragToLight / lightDistance;
		float cosAngle = dot(-lightDirNorm, light.direction);
		// light.innerAngle and light.outerAngle are pre-computed cosine values from CPU
		attenuation *= SpotAngleAttenuation(cosAngle, light.innerAngle, light.outerAngle);

		float shadow = 1.0;
		if (light.castShadow == 1)
		{
			shadow = CalculateSpotShadow
			(
				fragPos,
				light.position,
				light.projectionViewMatrix,
				light.radius,
				light.shadowAtlasCoord / graphicConstants.shadowAtlasSize,
				resRatio,
				light.shadowAtlasLayer,
				light.bleedingReduction,
				light.shadowBias,
				lightDistance
			);

			float camDist = length(fragPos - viewCamPos);
			float fade = ShadowDistanceFade(camDist);
			shadow = clamp(shadow + fade, 0.0, 1.0);
		}

		float spotAlpha = light.sourceRadius > 0.0 ? light.sourceRadius / max(lightDistance, 1e-4) : 0.0;
		vec3 Lo = SurfaceShading(normal, fragToEye, albedo, metallic, roughness,
			lightDirNorm, light.color, light.intensity, attenuation, shadow, energyCompensation, spotAlpha);

		irradiance += Lo;
	}
#endif // LocalLights

	return irradiance;
}

#endif
	-->
	</source>
</shader>