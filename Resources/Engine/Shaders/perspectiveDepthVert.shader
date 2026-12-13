<shader>
	<type name = "vertexShader" />
	<define name = "PER_DRAW_GEOMETRY_ONLY" val="1" />
	<include name = "skinning.shader" />
	<include name = "cameraDataInc.shader" />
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

	out vec4 v_pos;

#if DrawAlphaMasked
	layout (location = 2) in vec2 vTexture;
	out vec2 v_texture;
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

			vec4 worldPos = INSTANCE_MODEL_MATRIX * skinnedVPos;

			// Precompute inverse far plane on CPU if possible.
			v_pos       = (camera.view * worldPos) * (1.0 / camera.farPlane);
			gl_Position = camera.projectionView * worldPos;
	}
	-->
	</source>
</shader>