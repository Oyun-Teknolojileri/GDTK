<shader>
	<type name = "vertexShader" />
	<define name = "PER_DRAW_GEOMETRY_ONLY" val="1" />
	<include name = "skinning.shader" />
	<include name = "cameraDataInc.shader" />
    <define name = "Pancake" val="0,1" />
    <define name = "DrawAlphaMasked" val="0,1" />
    <define name = "Skinned" val="0,1" />
	<include name = "perDrawDataInc.shader" />
	<include name = "instanceDataInc.shader" />
	<define name = "INSTANCE_TABLE" val = "0,1" />
	<source>
	<!--
	
	precision highp float;
	precision highp int;

    // Fixed Attributes.
    layout (location = 0) in vec3 vPosition;

#if DrawAlphaMasked
    layout (location = 2) in vec2 vTexture;
    out vec2 v_texture;
#endif

#if Pancake
    out float z;
#endif

    void main()
    {
    #if DrawAlphaMasked
      v_texture = vTexture;
    #endif

      vec4 skinnedVPos = vec4(vPosition, 1.0);

      // Only the skinned casters take this variant, so the others do not pay for the skinning
      // path (registers and the branch). isSkinned stays as a guard; a drawable SkinMesh always has a skeleton.
#if Skinned
      if (isSkinned)
      {
        skin(skinnedVPos, skinnedVPos);
      }
#endif

      vec4 clipPos = camera.projectionView * INSTANCE_MODEL_MATRIX * skinnedVPos;

    #if Pancake
      z = clipPos.z / clipPos.w * 0.5 + 0.5;
      clipPos.z = 0.0;
    #endif

      gl_Position = clipPos;
    }
	-->
	</source>
</shader>