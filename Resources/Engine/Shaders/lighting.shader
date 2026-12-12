<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "pbrCommon.shader" />
	<include name = "shadow.shader" />
	<include name = "perDrawDataInc.shader" />
	<define name = "highlightCascades" val="0,1" />
	<texture slot = "8" name = "s_shadowAtlas" viewType = "2darray" />
	<source>
	<!--
#ifndef LIGHTING_SHADER
#define LIGHTING_SHADER

TK_SAMPLER_BINDING(8)  uniform sampler2DArray s_shadowAtlas; // Shadow atlas

const float shadowFadeOutDistanceNorm = 0.9;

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

// Fades shadow towards 1.0 (no shadow) as distance approaches maxDist.
// Fade starts at 90% of maxDist. Returns a value to blend with shadow.
float ShadowDistanceFade(float distance, float maxDist)
{
	float fadeStart = maxDist * shadowFadeOutDistanceNorm;
	float fade = (distance - fadeStart) / (maxDist - fadeStart);
	fade = clamp(fade, 0.0, 1.0);
	return fade * fade;
}

// Depth scale of a directional cascade relative to cascade 0, in (0, 1] for the wider cascades.
//
// The depth scale is read from the projection view matrix: the view part is rigid, so the length of
// the row that produces z is the projection's own z scale (2 / span, or 1 / span on Vulkan; the
// factor cancels in the ratio). A cascade four times deeper than cascade 0 returns 0.25.
float DirectionalCascadeDepthRatio(mat4 cascade0ProjView, mat4 cascadeProjView)
{
	float zScale0 = length(vec3(cascade0ProjView[0][2], cascade0ProjView[1][2], cascade0ProjView[2][2]));
	float zScale  = length(vec3(cascadeProjView[0][2], cascadeProjView[1][2], cascadeProjView[2][2]));
	return clamp(zScale / max(zScale0, 1e-12), 0.0, 1.0);
}

// Exponent of the light bleeding reduction ramp over the cascades. 0 turns the ramp off and every
// cascade uses the light's own value; larger values tighten the wider cascades harder.
const float CascadeBleedingReductionExponent = 0.25;

// Raises a directional light's bleeding reduction in the wider cascades.
//
// Bleeding reduction cuts the Chebyshev tail, which is where a leak lives, but it also hardens and
// darkens the penumbra. The blur kernel is fixed in texels, so it spreads over a larger world area
// in a wider cascade and mixes more depths into the moments there; that is where the tail needs
// cutting, while cascade 0 keeps the soft edge the light was tuned for. The unreduced range
// (1 - lbr) shrinks by depthRatio ^ exponent: a cascade four times deeper than cascade 0 turns
// 0.2 into about 0.43 at the default exponent, and cascade 0 is left unchanged.
float DirectionalCascadeBleedingReduction(float bleedingReduction, float depthRatio)
{
	return 1.0 - (1.0 - bleedingReduction) * pow(depthRatio, CascadeBleedingReductionExponent);
}

float CalculateDirectionalShadow
(
	vec3 pos,
	vec3 viewCamPos,
	mat4 lightProjView,
	vec2 shadowAtlasCoord,
	float shadowAtlasResRatio,
	int shadowAtlasLayer,
	float lightBleedReduction,
	float shadowBias
)
{
	vec4 fragPosForLight = lightProjView * vec4(pos, 1.0);
	vec3 projCoord = fragPosForLight.xyz * 0.5 + 0.5;
#ifdef VULKAN
	// Vulkan textures: UV.y=0 is top (opposite of OpenGL's bottom-origin convention).
	// Negate to match where the shadow atlas was rendered with the negative-viewport trick.
	projCoord.y = 1.0 - projCoord.y;
	// GLM_FORCE_DEPTH_ZERO_TO_ONE: ortho clip Z is already [0,1]; no * 0.5 + 0.5 needed.
	projCoord.z = fragPosForLight.z;
#endif

	vec2 startCoord = shadowAtlasCoord;
	vec2 endCoord = shadowAtlasCoord + shadowAtlasResRatio;

	vec2 uvInAtlas = startCoord + shadowAtlasResRatio * projCoord.xy;
	vec3 sampleCoord = vec3(uvInAtlas, shadowAtlasLayer);

	float texelSize = 1.0 / graphicConstants.shadowAtlasSize;

	float shadow = SampleShadow2D
	(
		s_shadowAtlas,
		sampleCoord,
		startCoord,
		endCoord,
		texelSize,
		projCoord.z,
		lightBleedReduction,
		shadowBias
	);

	float camDist = length(pos - viewCamPos);
	float fade = ShadowDistanceFade(camDist, graphicConstants.shadowDistance);
	return clamp(shadow + fade, 0.0, 1.0);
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

	float texelSize = 1.0 / graphicConstants.shadowAtlasSize;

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

	float texelSize = 1.0 / graphicConstants.shadowAtlasSize;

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
	vec3 albedo,
	float metallic,
	float roughness,
	vec3 lightDir,
	vec3 lightColor,
	float lightIntensity,
	float attenuation,
	float shadow,
	vec3 energyCompensation,
	float lightAlpha
)
{
	vec3 F0 = BaseReflectivityPBR(vec3(0.04), albedo, metallic);
	vec3 diffuseColor = albedo * (1.0 - metallic);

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
	vec3 F = fresnel(F0, LoH);
	vec3 Fr = (D * V) * F;

	// Diffuse BRDF
	vec3 Fd = diffuseColor * diffuse(roughness, NoV, NoL, LoH);

	// Thin surfaces produce flicker when the view angle is grazing. Fade out the contribution to hide the flickering.
	float edgeFade = smoothstep(0.0, 1.0, NoV); 

	// Combine: Fd + Fr * energyCompensation (Filament style)
	vec3 color = Fd + Fr * energyCompensation * edgeFade;

	// Apply light contribution: color * lightColor * (intensity * attenuation * NoL * shadow)
	return color * lightColor * (lightIntensity * attenuation * NoL * shadow);
}

vec3 PBRLighting
(
	vec3 fragPos,
	float viewPosDepth,
	vec3 normal,
	vec3 fragToEye,
	vec3 viewCamPos,
	vec3 albedo,
	float metallic,
	float roughness,
	vec3 energyCompensation
)
{
	vec3 irradiance = vec3(0.0);

	// ----- Directional Lights -----
	for (int i = 0; i < GetActiveDirectionalLightCount(); i++)
	{
		DirectionalLightData light = directionalLightArray[i];

		float resRatio = light.shadowAtlasResRatio;

		vec3 lightDir = normalize(-light.direction);

		float shadow = 1.0;
		vec3 cascadeMultiplier = vec3(1.0);

		if (light.castShadow == 1)
		{
			int numCascade = graphicConstants.cascadeCount;
			int cascadeOfThisPixel = numCascade - 1;

			float depth = abs(viewPosDepth);
			for (int ci = 0; ci < numCascade; ci++)
			{
				if (depth < graphicConstants.cascadeDistances[ci])
				{
					cascadeOfThisPixel = ci;
					break;
				}
			}

#if highlightCascades
			if (cascadeOfThisPixel == 0)
			{
				cascadeMultiplier = vec3(4.0, 1.0, 1.0);
			}
			else if (cascadeOfThisPixel == 1)
			{
				cascadeMultiplier = vec3(1.0, 4.0, 1.0);
			}
			else if (cascadeOfThisPixel == 2)
			{
				cascadeMultiplier = vec3(1.0, 1.0, 4.0);
			}
			else if (cascadeOfThisPixel == 3)
			{
				cascadeMultiplier = vec3(4.0, 4.0, 1.0);
			}
#endif

			float shadowMapSize = resRatio * graphicConstants.shadowAtlasSize;
			int layer = 0;
			vec2 coord = vec2(0.0);
			ShadowAtlasLut(shadowMapSize, light.shadowAtlasCoord, cascadeOfThisPixel, layer, coord);

			layer += light.shadowAtlasLayer;

			float depthRatio = DirectionalCascadeDepthRatio(directionalLightPVMArray[i].projectionViewMatrices[0],
			                                                directionalLightPVMArray[i].projectionViewMatrices[cascadeOfThisPixel]);

			shadow = CalculateDirectionalShadow
			(
				fragPos,
				viewCamPos,
				directionalLightPVMArray[i].projectionViewMatrices[cascadeOfThisPixel],
				coord / graphicConstants.shadowAtlasSize,
				resRatio,
				layer,
				DirectionalCascadeBleedingReduction(light.bleedingReduction, depthRatio),
				light.shadowBias
			);

#if CascadeBlend
			// Fade into the next cascade across the far end of this one, so the split does not show
			// as a line across the ground. The band is a fraction of this cascade's own depth span
			// and not a world distance, so it scales with the cascade.
			//
			// The weight is a plain smoothstep and deliberately not dithered: a dithered weight
			// would put a different blend on neighbouring pixels every frame, which is the temporal
			// shimmer the stable cascade fit exists to remove.
			if (cascadeOfThisPixel != numCascade - 1)
			{
				// Keep in sync with CascadeBlendBand in DirectionalLight::UpdateShadowFrustum, which widens
				// the next cascade's fit by this band so the blend never samples outside its map.
				const float CascadeBlendBand = 0.15;
				float splitNear              = cascadeOfThisPixel == 0
				                                   ? 0.0
				                                   : graphicConstants.cascadeDistances[cascadeOfThisPixel - 1];
				float splitFar               = graphicConstants.cascadeDistances[cascadeOfThisPixel];
				float span                   = max(splitFar - splitNear, 1e-4);
				float fadeFactor             = (splitFar - depth) / span;

				if (fadeFactor < CascadeBlendBand)
				{
					int nextLayer    = 0;
					vec2 nextCoord   = vec2(0.0);
					ShadowAtlasLut(shadowMapSize,
					               light.shadowAtlasCoord,
					               cascadeOfThisPixel + 1,
					               nextLayer,
					               nextCoord);

					nextLayer += light.shadowAtlasLayer;

					float nextDepthRatio = DirectionalCascadeDepthRatio(
					    directionalLightPVMArray[i].projectionViewMatrices[0],
					    directionalLightPVMArray[i].projectionViewMatrices[cascadeOfThisPixel + 1]);

					float nextShadow = CalculateDirectionalShadow
					(
						fragPos,
						viewCamPos,
						directionalLightPVMArray[i].projectionViewMatrices[cascadeOfThisPixel + 1],
						nextCoord / graphicConstants.shadowAtlasSize,
						resRatio,
						nextLayer,
						DirectionalCascadeBleedingReduction(light.bleedingReduction, nextDepthRatio),
						light.shadowBias
					);

					shadow = mix(nextShadow, shadow, smoothstep(0.0, CascadeBlendBand, fadeFactor));
				}
			}
#endif
		}

		// Directional lights have no distance attenuation
		vec3 Lo = SurfaceShading(normal, fragToEye, albedo, metallic, roughness,
			lightDir, light.color, light.intensity, 1.0, shadow, energyCompensation, light.sourceAngle);

		irradiance += Lo * cascadeMultiplier;
	}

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
			float fade = ShadowDistanceFade(camDist, graphicConstants.shadowDistance);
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
			float fade = ShadowDistanceFade(camDist, graphicConstants.shadowDistance);
			shadow = clamp(shadow + fade, 0.0, 1.0);
		}

		float spotAlpha = light.sourceRadius > 0.0 ? light.sourceRadius / max(lightDistance, 1e-4) : 0.0;
		vec3 Lo = SurfaceShading(normal, fragToEye, albedo, metallic, roughness,
			lightDirNorm, light.color, light.intensity, attenuation, shadow, energyCompensation, spotAlpha);

		irradiance += Lo;
	}

	return irradiance;
}

#endif
	-->
	</source>
</shader>