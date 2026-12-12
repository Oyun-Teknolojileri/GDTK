<shader>
	<type name = "vertexShader" />
	<include name = "shadowAtlasBlurPassDataInc.shader" />
	<include name = "vulkanCompatInc.shader" />
	<source>
	<!--

		precision highp float;

		// Fixed Attributes. One unit quad per slot: pos.xy is the corner, pos.z the slot index.
		layout (location = 0) in vec3 vPosition;
		layout (location = 1) in vec3 vNormal;
		layout (location = 2) in vec2 vTexture;

	TK_LOC(2) out vec2 v_texture;
	TK_LOC(3) flat out vec4 v_clamp;

		void main()
		{
			int slot = int(vPosition.z + 0.5);
			if (slot >= int(atlasBlur.counts.y))
			{
				// Past the slots of this draw: every corner lands on one point, nothing is rasterized.
				v_texture   = vec2(0.0);
				v_clamp     = vec4(0.0);
				gl_Position = vec4(-2.0, -2.0, NDC_NEAR, 1.0);
				return;
			}

			vec4 rect = atlasBlur.slotRects[slot];
			vec2 uv   = mix(rect.xy, rect.zw, vPosition.xy);

			// Taps stay half a texel inside the slot, so bilinear filtering never reaches a neighbour.
			float halfTexel = atlasBlur.counts.z;
			v_clamp   = vec4(rect.xy + halfTexel, rect.zw - halfTexel);
			v_texture = uv;

			// uv addresses texel rows the way the slot coordinates do on both backends. Vulkan's flipped
			// viewport puts that row at the opposite clip y, the same flip the full screen quads apply
			// to their texture coordinate.
			vec2 clipUv = uv;
			clipUv.y    = TEX_COORD_Y(clipUv);
			gl_Position = vec4(clipUv * 2.0 - 1.0, NDC_NEAR, 1.0);
		}
	-->
	</source>
</shader>
