<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "perDrawDataInc.shader" />
	<uniform slot = "1" name = "GraphicConstatsData" />
	<uniform slot = "3" name = "DirectionalLightBuffer" />
	<uniform slot = "4" name = "PointLightCache" />
	<uniform slot = "5" name = "SpotLightCache" />
	<uniform slot = "6" name = "DirectionalShadowBuffer" />
	<source>
	<!--

	#ifndef DRAW_DATA
	#define DRAW_DATA

	// DrawCommand accessors - back-end is now `perDraw._drawCommand` (PerDrawData UBO, slot 2).
	// Function signatures kept identical so every call site (lighting/ibl/AO) stays untouched.
	// Volume index branches with a ternary; the GLSL compiler folds it when `vol` is constant.
	//////////////////////////////////////////

	// --- Global accessors ---

	bool IsIBLInUse()
	{
		return perDraw._drawCommand.global0.x > 0.5;
	}

	bool IsAmbientOcculusionInUse()
	{
		return perDraw._drawCommand.global0.y > 0.5;
	}

	float GetSkyIntensity()
	{
		return perDraw._drawCommand.global0.z;
	}

	int GetActivePointLightCount()
	{
		return int(perDraw._drawCommand.global1.x);
	}

	int GetActiveSpotLightCount()
	{
		return int(perDraw._drawCommand.global1.y);
	}

	int GetActiveDirectionalLightCount()
	{
		return int(perDraw._drawCommand.global1.z);
	}

	// --- Per-volume accessors ---

	float GetVolumeIntensity(int vol)
	{
		return vol == 0 ? perDraw._drawCommand.vol0Params.x : perDraw._drawCommand.vol1Params.x;
	}

	float GetVolumeFadeDistance(int vol)
	{
		return vol == 0 ? perDraw._drawCommand.vol0Params.y : perDraw._drawCommand.vol1Params.y;
	}

	bool IsVolumePccEnabled(int vol)
	{
		float v = vol == 0 ? perDraw._drawCommand.vol0Params.w : perDraw._drawCommand.vol1Params.w;
		return v > 0.5;
	}

	bool IsVolumeInterior(int vol)
	{
		float v = vol == 0 ? perDraw._drawCommand.vol0Params.z : perDraw._drawCommand.vol1Params.z;
		return v > 0.5;
	}

	vec3 GetVolumeMin(int vol)
	{
		return (vol == 0 ? perDraw._drawCommand.vol0Min : perDraw._drawCommand.vol1Min).xyz;
	}

	vec3 GetVolumeMax(int vol)
	{
		return (vol == 0 ? perDraw._drawCommand.vol0Max : perDraw._drawCommand.vol1Max).xyz;
	}

	mat4 GetVolumeInverseTransform(int vol)
	{
		if (vol == 0)
		{
			return mat4(perDraw._drawCommand.vol0InvT0,
			            perDraw._drawCommand.vol0InvT1,
			            perDraw._drawCommand.vol0InvT2,
			            perDraw._drawCommand.vol0InvT3);
		}
		return mat4(perDraw._drawCommand.vol1InvT0,
		            perDraw._drawCommand.vol1InvT1,
		            perDraw._drawCommand.vol1InvT2,
		            perDraw._drawCommand.vol1InvT3);
	}

	mat4 GetVolumeWorldTransform(int vol)
	{
		if (vol == 0)
		{
			return mat4(perDraw._drawCommand.vol0WldT0,
			            perDraw._drawCommand.vol0WldT1,
			            perDraw._drawCommand.vol0WldT2,
			            perDraw._drawCommand.vol0WldT3);
		}
		return mat4(perDraw._drawCommand.vol1WldT0,
		            perDraw._drawCommand.vol1WldT1,
		            perDraw._drawCommand.vol1WldT2,
		            perDraw._drawCommand.vol1WldT3);
	}

	// Compute per-pixel blend factor for a local volume.
	// Returns 1.0 inside, fades to 0.0 at the edge, 0.0 outside.
	//
	// The fade distance is clamped per axis to that axis' own half extent: a volume can never
	// fade over more than its size, so every volume keeps a full weight core (blend == 1) no
	// matter how small, thin or how large its Fade is. Without the clamp a volume whose fade
	// reaches past its center stays permanently mixed with the sky.
	float ComputeVolumeBlendFactor(int vol, vec3 worldPos)
	{
		float intensity = GetVolumeIntensity(vol);
		if (intensity <= 0.0)
		{
			return 0.0;
		}

		vec3 localPos = (GetVolumeInverseTransform(vol) * vec4(worldPos, 1.0)).xyz;

		vec3 vMin = GetVolumeMin(vol);
		vec3 vMax = GetVolumeMax(vol);

		vec3 halfExtent  = max((vMax - vMin) * 0.5, vec3(0.000001));
		vec3 fadePerAxis = min(vec3(GetVolumeFadeDistance(vol)), halfExtent);

		vec3 distToMin = localPos - vMin;
		vec3 distToMax = vMax - localPos;
		vec3 minDist = min(distToMin, distToMax);
		vec3 ratio   = minDist / fadePerAxis;

		return clamp(min(ratio.x, min(ratio.y, ratio.z)), 0.0, 1.0);
	}

	// Defines
	//////////////////////////////////////////

	#define MAX_CASCADE_COUNT 4

	#define DIRECTIONAL_LIGHT_CACHE_ITEM_COUNT 12
	#define MAX_DIRECTIONAL_LIGHT_PER_OBJECT 8
	#define POINT_LIGHT_CACHE_ITEM_COUNT 32
	#define MAX_POINT_LIGHT_PER_OBJECT 24
	#define SPOT_LIGHT_CACHE_ITEM_COUNT 32
	#define MAX_SPOT_LIGHT_PER_OBJECT 24

	// Graphic Constants Data
	//////////////////////////////////////////

	struct GraphicConstatsDataLayout
	{
		float shadowDistance;
		float shadowAtlasSize;
		int iblMaxReflectionLod;
		int cascadeCount;

		// Where along the view axis each cascade ends. The last cascade and the ones past it have no
		// end, so the distance alone picks the cascade (DirectionalCascadeAt in lighting.shader).
		vec4 cascadeDistances;

		// x: variance scale of the geometric specular AA term, y: ceiling on the squared roughness it
		// may add. Authored in the graphics settings, so a project can tune it without a shader edit.
		vec4 specularAntiAliasing;

		// What follows from the shadow settings above, worked out on the cpu instead of in every pixel.
		float shadowFadeStart;      // Distance from the camera the shadows begin to fade out at
		float shadowFadeScale;      // 1 / length of the fade, which ends at shadowDistance
		float shadowAtlasTexelSize; // 1 / shadowAtlasSize
		float graphicConstantsPad;
	};

	TK_UBO_BINDING(1) uniform GraphicConstatsData
	{
		GraphicConstatsDataLayout graphicConstants;
	};

	// Directional Light Data
	//////////////////////////////////////////

	#define COMMON_LIGHT_DATA												\
	vec3 color;																\
	float intensity;														\
	vec3 position;															\
	int castShadow;															\
	float shadowBias;														\
	float bleedingReduction;												\
	int shadowMode;															\
	float pady;																\
	vec2 shadowAtlasCoord;													\
	float shadowAtlasResRatio;												\
	int shadowAtlasLayer;

	struct DirectionalLightData
	{
		COMMON_LIGHT_DATA

		// Directional light specific fields
		vec3 direction;
		float sourceAngle; // Angular radius of the emitter, in radians.
	};

	TK_UBO_BINDING(3) uniform DirectionalLightBuffer
	{
		DirectionalLightData directionalLightArray[DIRECTIONAL_LIGHT_CACHE_ITEM_COUNT];
	};

	// How to read the shadow maps of a directional light, worked out on the cpu as far as it is the same for
	// all pixels. Mirrors DirectionalShadowData in Light.h, which says how the parts belong together.
	struct DirectionalCascadeData
	{
		vec4 scaleAndLayer;  // .xyz = scale from the first cascade to this one, .w = atlas layer
		vec4 offsetAndRange; // .xyz = offset after the scale, .w = 1 / (1 - light bleeding reduction)
		vec4 uvRect;         // .xy = lowest, .zw = highest uv to read
	};

	struct DirectionalShadowData
	{
		vec4 worldToFirstCascade[3]; // Rows: world position -> atlas uv (x, y), clip space depth (z)
		DirectionalCascadeData cascades[MAX_CASCADE_COUNT];
	};

	TK_UBO_BINDING(6) uniform DirectionalShadowBuffer
	{
		DirectionalShadowData directionalShadowArray[DIRECTIONAL_LIGHT_CACHE_ITEM_COUNT];
	};

	struct PointLightData
	{
		COMMON_LIGHT_DATA

		// Point light specific fields
		float radius;
		float sourceRadius; // Radius of the emitting sphere, in world units.
	};

	TK_UBO_BINDING(4) uniform PointLightCache
	{
		PointLightData pointLightArray[POINT_LIGHT_CACHE_ITEM_COUNT];
	};

	struct SpotLightData
	{
		COMMON_LIGHT_DATA

		// Spot light specific fields
		vec3 direction;
		float radius;

		float outerAngle;
		float innerAngle;
		float sourceRadius; // Radius of the emitting sphere, in world units.

		mat4 projectionViewMatrix;
	};

	TK_UBO_BINDING(5) uniform SpotLightCache
	{
		SpotLightData spotLightArray[SPOT_LIGHT_CACHE_ITEM_COUNT];
	};

	#endif // DRAW_DATA

	-->
	</source>
</shader>
