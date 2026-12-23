<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<uniform slot = "2" name = "PerDrawData" />
	<uniform slot = "2" name = "PerDrawInstanceData" />
	<source>
	<!--
#ifndef PER_DRAW_DATA
#define PER_DRAW_DATA

// PerDrawData UBO - slot 2 (Vulkan binding 34 after UboBindingFor remap).
//
// Mirror of `PerDrawUboLayout` in Renderer.h. Add or reorder fields ONLY in lockstep - shader
// and C++ are byte-identical std140 layouts.
//
// Migrated shaders read these fields directly: `perDraw._model * localPos`,
// `perDraw._inverseTransposeModel`, etc. No accessor macros - those would clash with bare
// `uniform <type> <name>` declarations in not-yet-migrated includes (e.g. skinning.shader's
// `uniform vec4 skinParams;` is hit if we `#define skinParams perDraw._skinParams`).
// Migrate the include first, then call sites here can be tightened.
//
// Texture samplers stay outside the UBO - they cannot live in a uniform block.
//////////////////////////////////////////

struct DrawCommandLayout
{
	vec4 global0;     // x: iblInUse, y: aoInUse, z: skyIntensity, w: aoStrength
	vec4 global1;     // x: pointLightCount, y: spotLightCount, z: directionalLightCount, w: pad

	vec4 vol0Params;  // x: intensity, y: fadeDistance, z: interior, w: pccEnabled
	vec4 vol0Min;
	vec4 vol0Max;
	vec4 vol0InvT0;
	vec4 vol0InvT1;
	vec4 vol0InvT2;
	vec4 vol0InvT3;
	vec4 vol0WldT0;
	vec4 vol0WldT1;
	vec4 vol0WldT2;
	vec4 vol0WldT3;

	vec4 vol1Params;
	vec4 vol1Min;
	vec4 vol1Max;
	vec4 vol1InvT0;
	vec4 vol1InvT1;
	vec4 vol1InvT2;
	vec4 vol1InvT3;
	vec4 vol1WldT0;
	vec4 vol1WldT1;
	vec4 vol1WldT2;
	vec4 vol1WldT3;

	// Probe volume (L1 irradiance grid). x: enabled, y: intensity, z: unused, w: L1 strength.
	vec4 probeParams;
	vec4 probeMin;
	vec4 probeMax;
	vec4 probeRes;
	vec4 probeInvT0;
	vec4 probeInvT1;
	vec4 probeInvT2;
	vec4 probeInvT3;
};

struct MaterialDataLayout
{
	vec4 colorAlpha;        // rgb=color, a=alpha
	vec4 emissiveThreshold; // rgb=emissive, a=alphaMaskThreshold
	vec4 metallicRoughness; // x=metallic, y=roughness, z=useAlphaMask, w=diffuseInUse
	vec4 textureFlags;      // x=emissiveInUse, y=normalInUse, z=metallicRoughInUse, w=pad
};

// A program whose two stages declare PER_DRAW_GEOMETRY_ONLY (the depth passes) ends the block after
// the geometry head, PerDrawGeometryLayout in Renderer.h, and its draws upload only that much. Such a
// program must not include anything that reads the rest; the compile fails if it does.
#ifndef PER_DRAW_GEOMETRY_ONLY
#define PER_DRAW_GEOMETRY_ONLY 0
#endif

// The vertex stage of a program that draws instances declares PER_DRAW_INSTANCES and finds their model
// matrices behind the block's last field, see instanceRowsInc.shader. The fragment stage does not know
// about them. GL links no program whose stages declare one block in two ways, so the vertex stage has a
// name of its own for it; both names stand for the one buffer of the draw. The alternative, declaring
// the matrices in both stages, would compile the forward fragment shader a second time for them.
#ifndef PER_DRAW_INSTANCES
#define PER_DRAW_INSTANCES 0
#endif

// RHIConstants::MaxInstancesPerDraw and the rows of an InstanceRows.
#define PER_DRAW_MAX_INSTANCES 20
#define PER_DRAW_ROWS_PER_INSTANCE 3

#if PER_DRAW_INSTANCES
TK_UBO_BINDING(2) uniform PerDrawInstanceData
#else
TK_UBO_BINDING(2) uniform PerDrawData
#endif
{
	// Geometry head, read by every program.
	mat4 _model;
	mat4 _inverseTransposeModel;

	vec4 _keyFrameData;
	vec4 _blendFrameData;
	vec4 _skinParams;
	vec4 _animBlendFactorAndPad;       // .x = animationBlendFactor

	MaterialDataLayout _materialData;

#if !PER_DRAW_GEOMETRY_ONLY
	mat4 _modelWithoutTranslate;
	mat4 _iblRotation;
	mat4 _iblSecondaryRotation;

	vec4 _viewportSizeAndPad;          // .xy = viewportSize

	DrawCommandLayout _drawCommand;

	ivec4 _activePointLightIndices[6]; // 24 ints packed
	ivec4 _activeSpotLightIndices[6];
	ivec4 _lightCounts;                // .x = pointCount, .y = spotCount

	// Baked lightmap. Scale and offset take the mesh's lightmap uv into the atlas;
	// params .x = 1 when the draw is lightmapped, .y = intensity.
	vec4 _lightmapScaleOffset;
	vec4 _lightmapParams;
#endif

#if PER_DRAW_INSTANCES
	vec4 _instanceRows[PER_DRAW_MAX_INSTANCES * PER_DRAW_ROWS_PER_INSTANCE];
#endif
} perDraw;

#endif // PER_DRAW_DATA
	-->
	</source>
</shader>
