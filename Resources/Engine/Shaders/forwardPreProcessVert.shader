<shader>
  <type name = "vertexShader" />
  <define name = "PER_DRAW_GEOMETRY_ONLY" val="1" />
  <include name = "skinning.shader" />
  <include name = "cameraDataInc.shader" />
  <include name = "materialCacheInc.shader" />
  <include name = "perDrawDataInc.shader" />
  <include name="vulkanCompatInc.shader" />
  <include name = "instanceRowsInc.shader" />
  <define name = "PER_DRAW_INSTANCES" val = "0,1" />
  <define name = "Skinned" val = "1,0" />
  <define name = "NormalMapped" val = "1,0" />
  <define name = "Textured" val = "1,0" />
	<source>
  <!--
  
  precision highp float;
  precision highp int;

  layout(location = 0) in vec3 vPosition;
  layout(location = 1) in vec3 vNormal;
  layout(location = 2) in vec2 vTexture;
  layout(location = 3) in vec4 vTangent;

  TK_LOC(0) out float v_linearDepth;
  TK_LOC(1) out vec3 v_normal;
#if Textured
  TK_LOC(2) out highp vec2 v_texture;
#endif
#if NormalMapped
  TK_LOC(3) out highp vec3 v_tangent; // Tangent frame for the normal map; its normal is v_normal.
  TK_LOC(4) out highp vec3 v_bitangent;
#endif

  void main()
  {
      vec4 localPos = vec4(vPosition, 1.0);
      vec3 N = vNormal;
      vec3 T = vTangent.xyz;
      float bitangentSign = vTangent.w;

      // Skinning
#if Skinned
      if (isSkinned)
      {
#if NormalMapped
          skin(localPos, N, T, localPos, N, T);
#else
          skin(localPos, N, localPos, N);
#endif
      }
#endif

      // World-space normal / TBN. The normal is resolved on both paths: an out that is never written
      // is undefined to the spec, and the branch that samples the normal map used to leave this one
      // alone, because the map supplied the normal the fragment shader used.
      mat3 normalMatrix = InstanceNormalMatrix();

      vec3 wN       = normalize(normalMatrix * N);
      v_normal      = wN;

#if NormalMapped
      vec3 wT = normalize(normalMatrix * T);
      wT      = normalize(wT - dot(wT, wN) * wN); // Re orthogonalize.
      v_tangent   = wT;
      v_bitangent = cross(wN, wT) * bitangentSign;
#endif

      // Position
      vec4 worldPos = InstanceWorldPosition(localPos);
      v_linearDepth = -(camera.view * worldPos).z;
#if Textured
      v_texture     = vTexture;
#endif
      gl_Position   = camera.projectionView * worldPos;
  }
  -->
  </source>
</shader>
