<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "gammaTonemapFxaaPassDataInc.shader" />
	<include name = "fxaaFunctions.shader" />
	<include name = "tonemapFunctions.shader" />
	<include name = "gammaFunctions.shader" />
	<texture slot = "0" name = "s_diffuseColor" />
	<texture slot = "1" name = "s_glow" />
	<source>
	<!--
		
		precision highp float;

		TK_SAMPLER_BINDING(0) uniform sampler2D s_diffuseColor;
		TK_SAMPLER_BINDING(1) uniform sampler2D s_glow; // Sum of the bloom, at half the size of the frame.
		in vec3 v_pos;
		in vec3 v_normal;
TK_LOC(2) in vec2 v_texture;

		out vec4 fragColor;

		void main()
		{
			vec2 uv = v_texture;

			if (gtf.enableFlags.x != 0)
			{
				fragColor = Fxaa(uv, s_diffuseColor);
			}
			else
			{
				fragColor = texture(s_diffuseColor, uv);
			}

			// The bloom adds its sum here when nothing before this pass needs it in the frame: one fetch, where a pass of
			// its own has a tile based gpu load and store the whole frame.
			if (gtf.enableFlags.w != 0)
			{
				fragColor.rgb += texture(s_glow, uv).rgb;
			}

			if (gtf.enableFlags.y != 0)
			{
				fragColor.rgb = Tonemap(fragColor.rgb);
			}

			if (gtf.enableFlags.z != 0)
			{
				fragColor.rgb = Gamma(fragColor.rgb);
			}

			// This is the picture the window shows, and alpha has no meaning there. A window surface with an
			// alpha channel (Android) is composited by it, so the scene's alpha of 0 left the screen black
			// everywhere but under the UI, which blends an alpha of its own in.
			fragColor.a = 1.0;
		}
	-->
	</source>
</shader>