<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<define name = "TextureArray" val = "0,1" />
	<include name = "shadowAtlasBlurPassDataInc.shader" />
	<texture slot = "0" name = "s_diffuseColor" />
	<texture slot = "1" name = "s_sourceArray" viewType = "2darray" />
	<source>
	<!--

		precision highp float;
		precision highp sampler2D;
		precision highp sampler2DArray;

		TK_SAMPLER_BINDING(0) uniform sampler2D s_diffuseColor;
		TK_SAMPLER_BINDING(1) uniform sampler2DArray s_sourceArray;

	TK_LOC(2) in vec2 v_texture;
	TK_LOC(3) flat in vec4 v_clamp;

		out vec4 fragColor;

		// One axis of a binomial blur over the slot this fragment belongs to. Every tap is clamped to the
		// slot, which keeps neighbouring slots out of the result.
		void main()
		{
			vec4 color   = vec4(0.0);
			int tapCount = int(atlasBlur.counts.x);

			for (int i = 0; i < tapCount; i++)
			{
				vec4 tap = atlasBlur.taps[i];
				vec2 uv  = clamp(v_texture + tap.x * atlasBlur.stepAndLayer.xy, v_clamp.xy, v_clamp.zw);

			#if TextureArray == 1
				color += texture(s_sourceArray, vec3(uv, atlasBlur.stepAndLayer.w)) * tap.y;
			#else
				color += texture(s_diffuseColor, uv) * tap.y;
			#endif
			}

			fragColor = color;
		}
	-->
	</source>
</shader>
