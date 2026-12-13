<shader>
	<type name = "vertexShader" />
    <include name = "skinning.shader" />
	  <include name = "cameraDataInc.shader" />
    <include name = "materialCacheInc.shader" />
    <include name = "drawDataInc.shader" />
    <include name = "perDrawDataInc.shader" />
    <include name = "instanceDataInc.shader" />
    <define name = "INSTANCE_TABLE" val = "0,1" />
    <define name = "Skinned" val = "1,0" />
	<source>
	<!--
  
  precision highp float;
  precision highp int;

  layout(location = 0) in vec3 vPosition;
  layout(location = 1) in vec3 vNormal;
  layout(location = 2) in vec2 vTexture;
  layout(location = 3) in vec4 vTangent;
  layout(location = 6) in vec2 vLightmapUV; // LightmapMesh only; see perDraw._lightmapParams.

  TK_LOC(0) out vec3 v_worldPos;
  TK_LOC(1) out vec3 v_worldNormal;
  TK_LOC(3) out float v_viewDepth;
  TK_LOC(2) out highp vec2 v_texture;
  // Tangent frame for the normal map; its normal is v_worldNormal. Two vectors instead of a mat3: the
  // third column was the same normal a second time, three more floats per vertex for every draw.
  TK_LOC(4) out highp vec3 v_worldTangent;
  TK_LOC(5) out highp vec3 v_worldBitangent;
  TK_LOC(6) out highp vec2 v_lightmapUV;

    void main()
    {
	    bool normalMapInUse = IsNormalMapInUse();
  
      vec4 localPos = vec4(vPosition, 1.0);
	  vec3 N = vNormal;
	  vec3 T = vTangent.xyz;
	  float bitangentSign = vTangent.w;

	  // Skinning. ForwardRenderPass builds the Skinned 0 variant for every job whose mesh is not
	  // skinned, so those programs do not carry the skinning path: 80 VGPR and up to 26 KB of code with
	  // it, 32 VGPR and 1.7 KB without (48 VGPR and 2.3 KB instanced) on a Radeon 660M. The default (1) keeps the runtime check for
	  // every other user of the shader, and it stays inside the variant as a guard.
#if Skinned
	  if (isSkinned)
	  {
		  if (normalMapInUse)
			  {
				  skin(localPos, N, T, localPos, N, T);
			  }    
		  else
			  {
			skin(localPos, N, localPos, N);
			  }
	  }
#endif

	  // World-space normal / TBN. The normal is resolved on both paths: an out that is never written
	  // is undefined to the spec, and the branch that samples the normal map used to leave this one
	  // alone, because the map supplied the normal the fragment shader used.
	  mat3 normalMatrix = mat3(INSTANCE_NORMAL_MATRIX);

	  vec3 wN       = normalize(normalMatrix * N);
	  v_worldNormal = wN;

		if (normalMapInUse)
		{
			vec3 wT = normalize(normalMatrix * T);
			wT = normalize(wT - dot(wT, wN) * wN); // Re orthogonalize.
			v_worldTangent   = wT;
			v_worldBitangent = cross(wN, wT) * bitangentSign;
		}

      vec4 worldPos = INSTANCE_MODEL_MATRIX * localPos;
      v_worldPos = worldPos.xyz;
      v_viewDepth = (camera.view * worldPos).z;
      v_texture = vTexture;
      v_lightmapUV = vLightmapUV * perDraw._lightmapScaleOffset.xy + perDraw._lightmapScaleOffset.zw;
      gl_Position = camera.projectionView * worldPos;
    }
	-->
	</source>
</shader>