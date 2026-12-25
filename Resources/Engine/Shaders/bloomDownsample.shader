<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<texture slot = "0" name = "s_source" />
	<source>
	<!--

precision highp float;
precision highp sampler2D;

// Half precision holds the colors, see bloomGlow.shader. The coordinates need the full one.
TK_SAMPLER_BINDING(0) uniform mediump sampler2D s_source;

TK_LOC(2) in vec2 v_texture;
out mediump vec4 fragColor;

/*
 * One level of the glow pyramid, drawn from the level below.
 *
 * The 13 tap downsample from Jimenez, "Next Generation Post Processing in Call of Duty: Advanced
 * Warfare" (SIGGRAPH 2014). Thirteen bilinear taps, which is five overlapping 2x2 boxes: one in the
 * centre with half the weight, four at the corners with an eighth each. Together they are a tent over
 * six texels of the source.
 *
 * The overlap is the point. A 2x2 box - what a mip chain is built with - does not overlap its
 * neighbours, so a highlight's share of a target texel jumps when it crosses a box edge, and a light
 * moving by a pixel makes the wide levels swim and shows their grid as squares. The tent hands the
 * energy from one texel to the next as the highlight moves.
 */
void main()
{
	vec2 t  = 1.0 / vec2(textureSize(s_source, 0));
	vec2 uv = v_texture;

	mediump vec3 a = texture(s_source, uv + t * vec2(-2.0,  2.0)).rgb;
	mediump vec3 b = texture(s_source, uv + t * vec2( 0.0,  2.0)).rgb;
	mediump vec3 c = texture(s_source, uv + t * vec2( 2.0,  2.0)).rgb;
	mediump vec3 d = texture(s_source, uv + t * vec2(-2.0,  0.0)).rgb;
	mediump vec3 e = texture(s_source, uv).rgb;
	mediump vec3 f = texture(s_source, uv + t * vec2( 2.0,  0.0)).rgb;
	mediump vec3 g = texture(s_source, uv + t * vec2(-2.0, -2.0)).rgb;
	mediump vec3 h = texture(s_source, uv + t * vec2( 0.0, -2.0)).rgb;
	mediump vec3 i = texture(s_source, uv + t * vec2( 2.0, -2.0)).rgb;
	mediump vec3 j = texture(s_source, uv + t * vec2(-1.0,  1.0)).rgb;
	mediump vec3 k = texture(s_source, uv + t * vec2( 1.0,  1.0)).rgb;
	mediump vec3 l = texture(s_source, uv + t * vec2(-1.0, -1.0)).rgb;
	mediump vec3 m = texture(s_source, uv + t * vec2( 1.0, -1.0)).rgb;

	mediump vec3 sum = e * 0.125;
	sum     += (a + c + g + i) * 0.03125;
	sum     += (b + d + f + h) * 0.0625;
	sum     += (j + k + l + m) * 0.125;

	fragColor = vec4(sum, 1.0);
}
	-->
	</source>
</shader>
