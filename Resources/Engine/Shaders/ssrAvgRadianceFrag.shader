<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "ssrCommonInc.shader" />
	<texture slot = "0" name = "s_trace" />
	<source>
	<!--

precision highp float;
precision highp int;

TK_LOC(2) in vec2 v_texture;

layout (location = 0) out vec4 fragColor;

TK_SAMPLER_BINDING(0) uniform mediump sampler2D s_trace; // rgb: this frame's reflection, a: coverage.

// One texel of this target covers 8x8 texels of the trace. The reference keeps such an average for two
// reasons: it is the low frequency anchor the temporal clip leans towards, and it lets a pixel with few
// samples borrow the radiance of its block instead of showing a single noisy ray.
//
// The average is luminance weighted, so one pixel that caught a specular highlight can not drag a whole
// block: the weight is the inverse of the luminance, bounded.
void main()
{
	vec2  texel  = ssrPass.screenParams.xy / max(ssrPass.quality.y, 0.001);
	vec2  origin = v_texture - texel * 3.5;
	vec3  sum    = vec3(0.0);
	float weight = 0.0;

	for (int y = 0; y < 8; ++y)
	{
		// A row is summed up in half precision, which has the range for it: a sample's weighted radiance is below nine.
		mediump vec4 row = vec4(0.0);
		for (int x = 0; x < 8; ++x)
		{
			mediump vec4 sampleValue = texture(s_trace, origin + vec2(float(x), float(y)) * texel);

			// Luminance weighted to hold a firefly back, and by the hit's trust: a hit the screen border faded
			// out is a reflection the composite barely shows, so it should not anchor the average either. A miss
			// has no trust and falls out of the sums by itself.
			mediump float luminance = max(dot(sampleValue.rgb, vec3(0.299, 0.587, 0.114)), 0.001);
			mediump float w         = sampleValue.a / (1.0 + luminance);

			row += vec4(sampleValue.rgb * w, w);
		}

		sum    += row.rgb;
		weight += row.a;
	}

	fragColor = vec4(weight > 0.0 ? sum / weight : vec3(0.0), 1.0);
}

	-->
	</source>
</shader>
