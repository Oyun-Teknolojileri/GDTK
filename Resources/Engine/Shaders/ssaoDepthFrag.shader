<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<texture slot = "1" name = "s_normalDepth" />
	<source>
	<!--

precision highp float;

out vec4 fragColor;
TK_LOC(2) in vec2 v_texture;

TK_SAMPLER_BINDING(1) uniform sampler2D s_normalDepth; // packed normal (RG) + linear depth (B)

// Copies the linear depth into a target of its own. The occlusion search and the blur read nothing else per sample, and
// one channel is a quarter of the packed texel. Both hold 16 bit floats, so the values stay exactly the same.
void main()
{
	fragColor = vec4(texture(s_normalDepth, v_texture).b, 0.0, 0.0, 1.0);
}

	-->
	</source>
</shader>
