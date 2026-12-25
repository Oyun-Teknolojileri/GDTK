<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "lighting.shader" />
	<include name = "ibl.shader" />
	<include name = "AO.shader" />
	<include name = "cameraDataInc.shader" />
	<include name = "materialCacheInc.shader" />
	<define name = "DrawAlphaMasked" val="0,1" />
	<define name = "ShadowPCF" val="0,4,9,16" />
	<define name = "CascadeBlend" val="0,1" />
	<define name = "highlightCascades" val="0,1" />
	<define name = "ShadingMode" val="0,1,2,3,4,5" />
	<define name = "IndirectLight" val="3,0,1,2" />
	<define name = "SSAO" val="1,0" />
	<define name = "SSR" val="0,1" />
	<texture slot = "0" name = "s_diffuseColor" />
	<texture slot = "1" name = "s_emissiveColor" />
	<texture slot = "4" name = "s_metallicRoughness" />
	<texture slot = "9" name = "s_normalMap" />
	<texture slot = "14" name = "s_screenReflection" />
	<texture slot = "17" name = "s_lightmap" />
	<source>
	<!--
	
	precision highp float;
	precision highp sampler2D;
	precision highp sampler2DArray;
	precision highp samplerCube;
	precision highp int;

	// Colors, reflectances and what the material textures hold are kept in half precision (mediump): the textures and the
	// frame store no more than that, and a mobile gpu does two of these operations in the time of one in full precision.
	// Positions, directions, texture coordinates and the lobe of the highlight stay in full precision, half of it shows
	// there as bands and swimming.
	TK_SAMPLER_BINDING(0) uniform mediump sampler2D s_diffuseColor; // color
	TK_SAMPLER_BINDING(1) uniform mediump sampler2D s_emissiveColor; // emissive
	TK_SAMPLER_BINDING(4) uniform mediump sampler2D s_metallicRoughness; // metallic-roughness
	TK_SAMPLER_BINDING(9) uniform mediump sampler2D s_normalMap; // normal
	TK_SAMPLER_BINDING(17) uniform mediump sampler2D s_lightmap; // baked indirect light, see LightmapComponent

	#define SHADE_LIGHTING_ONLY 1
	#define SHADE_ALBEDO_ONLY 2
	#define SHADE_NORMAL_ONLY 3
	#define SHADE_METALLIC_ONLY 4
	#define SHADE_ROUGHNESS_ONLY 5

	// Which baked indirect light this draw reads, chosen per job by ForwardRenderPass. The probe and
	// lightmap lookups are the register peak of this shader (96 VGPR with them, 64 without on a
	// Radeon 660M), so a draw that has neither must not carry them even as a skipped branch.
	#define INDIRECT_NONE 0     // Sky / volume cubemaps only.
	#define INDIRECT_LIGHTMAP 1 // The job is lightmapped: the probe volume is never read.
	#define INDIRECT_PROBE 2    // The job sits in a probe volume and is not lightmapped.
	#define INDIRECT_ANY 3      // Decided at run time from the per draw block; any other user of the shader.

	#ifndef IndirectLight
		#define IndirectLight INDIRECT_ANY
	#endif

	#define INDIRECT_HAS_LIGHTMAP (IndirectLight == INDIRECT_LIGHTMAP || IndirectLight == INDIRECT_ANY)
	#define INDIRECT_HAS_PROBE (IndirectLight == INDIRECT_PROBE || IndirectLight == INDIRECT_ANY)

	// Screen space reflection, see SsrPass. ForwardRenderPass selects it for the opaque surfaces while the reflections
	// are on. INDIRECT_ANY already uses the 16 samplers a GL ES 3.0 device guarantees, so it has to stay off there.
	#ifndef SSR
		#define SSR 0
	#endif

	#if SSR
	TK_SAMPLER_BINDING(14) uniform sampler2D s_screenReflection; // rgb: radiance, a: coverage

	// The reflection of this pixel. The lower quality levels trace fewer pixels than the frame has; the four texels
	// around it are then weighed by their coverage as well, because a texel nothing was found for has no radiance.
	vec4 ScreenReflection()
	{
		ivec2 size     = textureSize(s_screenReflection, 0);
		vec2 viewport  = perDraw._viewportSizeAndPad.xy;
		if (float(size.x) >= viewport.x)
		{
			return texelFetch(s_screenReflection, min(ivec2(gl_FragCoord.xy), size - 1), 0);
		}

		vec2 position  = gl_FragCoord.xy / viewport * vec2(size) - 0.5;
		ivec2 base     = ivec2(floor(position));
		vec2 part      = position - floor(position);
		vec4 sum       = vec4(0.0);
		for (int i = 0; i < 4; ++i)
		{
			ivec2 corner = ivec2(i & 1, i >> 1);
			vec4 texel   = texelFetch(s_screenReflection, clamp(base + corner, ivec2(0), size - 1), 0);
			vec2 share   = mix(1.0 - part, part, vec2(corner));
			float weight = share.x * share.y * texel.a;
			sum         += vec4(texel.rgb * weight, weight);
		}

		return vec4(sum.rgb / max(sum.a, 1e-4), sum.a);
	}
	#endif

	TK_LOC(0) in vec3 v_worldPos;
	TK_LOC(1) in vec3 v_worldNormal;
	TK_LOC(2) in vec2 v_texture;
	TK_LOC(3) in float v_viewDepth;
	TK_LOC(4) in vec3 v_worldTangent;   // Written only when the material has a normal map.
	TK_LOC(5) in vec3 v_worldBitangent;
	TK_LOC(6) in highp vec2 v_lightmapUV;

	layout (location = 0) out vec4 fragColor;

	void main()
	{
		Material material = GetMaterial();

		mediump vec4 color;
		if(material.diffuseTextureInUse > 0)
		{
			color = texture(s_diffuseColor, v_texture);
		}
		else
		{
			color = vec4(material.color, material.alpha);
		}

		mediump vec3 emissive;
		if(material.emissiveTextureInUse > 0)
		{
			emissive = texture(s_emissiveColor, v_texture).xyz;
		}
		else
		{
			emissive = material.emissiveColor;
		}

		mediump float metallic;
		float roughness;
		if (material.metallicRoughnessTextureInUse > 0)
		{
			// Texture Holds Occulussion Roughness Metallic values in rgb.
			// Occulusion is not supported at the moment. ( No Value )
			mediump vec3 orm = texture(s_metallicRoughness, v_texture).rgb;
			metallic = orm.b;
			roughness = orm.g;
		}
		else
		{
			metallic = material.metallic;
			roughness = material.roughness;
		}
		metallic = clamp(metallic, 0.0, 1.0);
		float perceptualRoughness = clamp(roughness, 0.045, 1.0);

	#if DrawAlphaMasked
		if(color.a <= material.alphaMaskThreshold)
		{
			discard;
		}
	#endif

	#if ShadingMode == SHADE_ALBEDO_ONLY
		fragColor = color;
		return;
	#endif

	#if ShadingMode == SHADE_METALLIC_ONLY
		fragColor = vec4(metallic, metallic, metallic, 1.0);
		return;
	#endif

	#if ShadingMode == SHADE_ROUGHNESS_ONLY
		fragColor = vec4(perceptualRoughness, perceptualRoughness, perceptualRoughness, 1.0);
		return;
	#endif

	#if ShadingMode == SHADE_LIGHTING_ONLY
		// The albedo is replaced by the 18 percent grey card, the linear reference the tone curve is
		// exposed for: white washed the frame out and left the reflection with no contrast to read
		// against, and a darker grey still keeps the light response the mode exists to show.
		color.xyz = vec3(0.18);
	#endif

		vec3 n;
		if (material.normalMapInUse > 0)
		{
			n = texture(s_normalMap, v_texture).xyz;
			n = n * 2.0 - 1.0;
			n = mat3(v_worldTangent, v_worldBitangent, v_worldNormal) * n;
			n = normalize(n);
		}
		else
		{
			n = normalize(v_worldNormal);
		}

	#if ShadingMode == SHADE_NORMAL_ONLY
		fragColor = vec4(n * 0.5 + 0.5, 1.0);
		return;
	#endif

		perceptualRoughness = specularAntiAliasing(perceptualRoughness,
		                                           n,
		                                           graphicConstants.specularAntiAliasing.x,
		                                           graphicConstants.specularAntiAliasing.y);
		roughness = perceptualRoughnessToRoughness(perceptualRoughness);

		vec3 e = normalize(camera.position - v_worldPos);

		// Compute energy compensation for multiscattering
		mediump vec3 f0 = BaseReflectivityPBR(vec3(0.04), color.xyz, metallic);
		float NdotV = max(dot(n, e), 0.0);
		mediump vec2 dfg = texture(s_brdfLut, vec2(NdotV, perceptualRoughness)).rg;
		mediump vec3 energyComp = EnergyCompensation(dfg, f0);

		vec3 irradiance = PBRLighting(v_worldPos, v_viewDepth, n, e, camera.position, color.xyz, metallic, roughness, energyComp);

		mediump float ambientOcclusion = AmbientOcclusion();

		mediump vec3 iblDiffuse;
		mediump vec3 skyIrradianceRef;
		mediump vec3 iblSpecular = IBLPBR(n,
		                          e,
		                          color.xyz,
		                          metallic,
		                          perceptualRoughness,
		                          dfg,
		                          energyComp,
		                          v_worldPos,
		                          iblDiffuse,
		                          skyIrradianceRef);

		// IBLPBR returns the cubemap specular term and hands the sky's diffuse back
		// separately: a local volume carries no diffuse any more, so the probe volume
		// below replaces exactly the sky ambient and nothing else.
		mediump vec3 specularAmbient = iblSpecular * ambientOcclusion;
		mediump vec3 diffuseAmbient  = iblDiffuse * ambientOcclusion;

		// Baked probe volume. Where it covers the pixel it is the whole diffuse term: the bake
		// already contains the sky and the scene's light with the visibility the probe saw, so
		// the sky's diffuse is replaced rather than corrected.
		float probeWeight = 0.0;
		vec3 probe = vec3(0.0);
	#if INDIRECT_HAS_LIGHTMAP
		if (perDraw._lightmapParams.x > 0.0)
		{
			// A lightmapped surface reads its baked indirect light instead of the probe volume. The
			// lightmap holds the same quantity the probes do (E / pi), resolved per texel, so it
			// takes the probe's place in everything below with full weight.
			probe = texture(s_lightmap, v_lightmapUV).rgb * perDraw._lightmapParams.y;
			probeWeight = 1.0;
		}
	#endif
	#if INDIRECT_HAS_PROBE
		#if INDIRECT_HAS_LIGHTMAP
		else
		#endif
		{
			probe = ProbeIrradiance(v_worldPos, n, v_worldNormal, probeWeight);
		}
	#endif

	#if ProbeGIDensity
		// A light probe volume's VisualizeProbeDensity: the pixel shows the lattice level it read. A
		// lightmapped surface skipped the lookup above, so the view reads the volume here, or the
		// whole lightmapped scene shows as uncovered.
		#if INDIRECT_HAS_LIGHTMAP && INDIRECT_HAS_PROBE
		if (perDraw._lightmapParams.x > 0.0)
		{
			float densityWeight = 0.0;
			ProbeIrradiance(v_worldPos, n, v_worldNormal, densityWeight);
		}
		#endif
		fragColor = vec4(ProbeGIDensityColor(n, e), 1.0);
		return;
	#endif
	#if IndirectLight != INDIRECT_NONE
		if (probeWeight > 0.0)
		{
			mediump vec3 E = SpecularDFG(dfg, f0);
			mediump vec3 probeDiffuse = probe * color.xyz * (1.0 - metallic) * (1.0 - E) * ambientOcclusion;

			// Specular occlusion from the probe. The cubemap term here is the *unoccluded* sky, while
			// the probe holds the same irradiance as the bake measured it through the geometry, so
			// their ratio is how much of the sky this location really sees. It damps the whole
			// ambient reflection, not only its rough end: the sky the probe could not see must not
			// be reflected at any roughness, or a closed room keeps a sheen of the sky it never
			// receives. A smooth surface inside the volume reflects what the screen space pass and
			// the local volume cubemaps can see, and the sky cubemap is only their fallback.
			float skyLuminance   = dot(skyIrradianceRef, vec3(0.2126, 0.7152, 0.0722));
			float probeLuminance = dot(probe, vec3(0.2126, 0.7152, 0.0722));
			float specularOcc    = skyLuminance > 1e-4 ?
			                           clamp(probeLuminance / skyLuminance, 0.0, 1.0) :
			                           1.0;

			specularAmbient *= mix(1.0, specularOcc, probeWeight);
			diffuseAmbient   = mix(diffuseAmbient, probeDiffuse, probeWeight);
		}
	#endif

	#if SSR
		// What the screen shows of the reflection takes the place of what the cubemaps guess. Both are radiance along
		// the reflected direction, so it goes through the same specular term, and the handover from one to the other
		// changes the picture only as far as the two disagree. The probe's specular occlusion is not applied: it
		// answers for a sky the cubemap could not see, and the ray saw what is there.
		vec4 reflection = ScreenReflection();
		specularAmbient = mix(specularAmbient,
		                      SpecularDFG(dfg, f0) * energyComp * reflection.rgb * ambientOcclusion,
		                      reflection.a);
	#endif

		irradiance += specularAmbient + diffuseAmbient;

		fragColor = vec4(irradiance, color.a) + vec4(emissive, 0.0);
	}
	-->
	</source>
</shader>