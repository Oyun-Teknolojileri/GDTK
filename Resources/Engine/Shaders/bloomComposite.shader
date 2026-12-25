<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "bloomPassDataInc.shader" />
	<texture slot = "0" name = "s_glow0" />
	<texture slot = "1" name = "s_glow1" />
	<texture slot = "2" name = "s_glow2" />
	<texture slot = "3" name = "s_glow3" />
	<texture slot = "4" name = "s_glow4" />
	<texture slot = "5" name = "s_glow5" />
	<source>
	<!--

precision highp float;
precision mediump sampler2D; // Half precision holds the colors, see bloomGlow.shader.

TK_SAMPLER_BINDING(0) uniform sampler2D s_glow0;
TK_SAMPLER_BINDING(1) uniform sampler2D s_glow1;
TK_SAMPLER_BINDING(2) uniform sampler2D s_glow2;
TK_SAMPLER_BINDING(3) uniform sampler2D s_glow3;
TK_SAMPLER_BINDING(4) uniform sampler2D s_glow4;
TK_SAMPLER_BINDING(5) uniform sampler2D s_glow5;

TK_LOC(2) in vec2 v_texture;
out mediump vec4 fragColor;

/*
 * Composite of the glow pyramid.
 *
 * The bright pass wrote level zero and every level above it is the 13 tap tent of the level below,
 * each in its own target. Sampling level i at the frame's resolution gives the halo at 2^i the glow
 * resolution - narrow levels keep the highlight tight to what emits it, wide levels carry the
 * spread - so the weighted sum of the levels IS the bloom, and there is no upsample chain to run.
 *
 * Every level is read at its own size, from textureSize. A level is half of the one below rounded
 * down, so an odd size makes it smaller than an exact halving, and a texel size derived from level
 * zero put the taps between texels and the halo showed the level grid as squares.
 *
 * The weights are the radius: flat across the levels the iteration count selects is the widest
 * halo that count allows, and a Gaussian falloff over the same levels tightens it without the
 * reach moving. They are normalized, so the shape of the halo changes and its brightness does not.
 *
 * A wide level is only a few dozen texels across, and reading it with a single bilinear sample
 * shows those texels as squares where the sum overlaps the frame. Every fetch is therefore a 2x2 box
 * of bilinear taps half a texel apart, a tent over three texels of the level. The levels are already
 * tent filtered by the downsample, so this is enough to hide their grid; a B-spline reconstruction was
 * tried here and gave no visible difference for its extra arithmetic.
 */

mediump vec3 ReadLevel (mediump sampler2D level, vec2 uv)
{
	vec2 texel = 0.5 / vec2(textureSize(level, 0));
	mediump vec3 sum = textureLod(level, uv + vec2( texel.x,  texel.y), 0.0).rgb;
	sum       += textureLod(level, uv + vec2(-texel.x,  texel.y), 0.0).rgb;
	sum       += textureLod(level, uv + vec2( texel.x, -texel.y), 0.0).rgb;
	sum       += textureLod(level, uv + vec2(-texel.x, -texel.y), 0.0).rgb;

	return sum * 0.25;
}

void main()
{
	vec2 uv   = v_texture.xy;
	mediump vec3 glow = vec3(0.0);

	// A level the radius leaves at zero is not fetched at all. Both the reach and the radius leave
	// most of the pyramid at zero in the usual settings, and the filter costs four fetches a level.
	if (bloom.weightsA.x > 0.001) { glow += ReadLevel(s_glow0, uv) * bloom.weightsA.x; }
	if (bloom.weightsA.y > 0.001) { glow += ReadLevel(s_glow1, uv) * bloom.weightsA.y; }
	if (bloom.weightsA.z > 0.001) { glow += ReadLevel(s_glow2, uv) * bloom.weightsA.z; }
	if (bloom.weightsA.w > 0.001) { glow += ReadLevel(s_glow3, uv) * bloom.weightsA.w; }
	if (bloom.weightsB.x > 0.001) { glow += ReadLevel(s_glow4, uv) * bloom.weightsB.x; }
	if (bloom.weightsB.y > 0.001) { glow += ReadLevel(s_glow5, uv) * bloom.weightsB.y; }

	fragColor = vec4(glow * bloom.composite.x * bloom.composite.y, 1.0);
}
	-->
	</source>
</shader>
