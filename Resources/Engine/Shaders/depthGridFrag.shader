<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<texture slot = "0" name = "s_depth" />
	<define name = "DepthGridLevel" val = "0,1" />
	<source>
	<!--

precision highp float;
precision highp int;

out vec4 fragColor;

TK_SAMPLER_BINDING(0) uniform sampler2D s_depth;

/*
 * The farthest depth of every 8x8 block of the frame, reduced in two levels.
 *
 * The farthest depth is what an occlusion test needs: a light is hidden only when everything the block
 * covers is in front of it, so the block has to answer with its deepest sample. The source size comes from
 * the texture, so no uniforms are involved and the shader works at any resolution.
 *
 * Level 0 reads the frame's depth attachment - the depth the projection encoded, through the red channel -
 * and writes one texel per 4x4 pixels. Level 1 reads what level 0 wrote and keeps the farthest of 2x2
 * texels, which is the 8x8 block. The same 64 fetches in one pass give the same answer, but a fragment that
 * long is what made the reduction expensive on a phone: 17 ms as a loop, 8 ms unrolled and 3 ms in two
 * levels, at 2071x918 on a PowerVR MT6855. That is also why the 4x4 is written out instead of looped over.
 *
 * Farther is the larger number, so the reduction is a max. A texel nothing was drawn on already holds the
 * far plane, because that is what the attachment is cleared to, so an empty texel needs no special case: a
 * block that is partly sky can never prove that a volume behind the sky is hidden. A block cut by the edge
 * of the screen repeats the last texel, which changes no maximum.
 *
 * The depth leaves as 24 bits spread over the color channels of an RGBA8 target, the low byte in red. One
 * eight bit channel would put both sides of the CPU's comparison inside a single quantization step on a
 * scene with a far plane in the thousands, and a float target takes four times the bytes to read back and
 * an extension to render to on GL ES 3.0 and WebGL 2. The packing rounds away from the camera, the side
 * that can only keep a volume drawn. UnpackDepthGrid in ForwardSceneRenderPath.cpp undoes it.
 */

#if DepthGridLevel == 0

#define DEPTH(X, Y) texelFetch(s_depth, min(base + ivec2(X, Y), last), 0).r
#define ROW4(Y) max(max(DEPTH(0, Y), DEPTH(1, Y)), max(DEPTH(2, Y), DEPTH(3, Y)))

uint FarthestDepth()
{
	ivec2 last     = textureSize(s_depth, 0) - ivec2(1);
	ivec2 base     = ivec2(gl_FragCoord.xy) * 4;
	float farthest = max(max(ROW4(0), ROW4(1)), max(ROW4(2), ROW4(3)));

	return min(uint(farthest * 16777215.0) + 1u, 16777215u);
}

#else

uint UnpackDepth(ivec2 texel)
{
	uvec3 bytes = uvec3(texelFetch(s_depth, texel, 0).rgb * 255.0 + 0.5);
	return bytes.r | (bytes.g << 8) | (bytes.b << 16);
}

uint FarthestDepth()
{
	ivec2 last = textureSize(s_depth, 0) - ivec2(1);
	ivec2 base = ivec2(gl_FragCoord.xy) * 2;

	return max(max(UnpackDepth(base), UnpackDepth(min(base + ivec2(1, 0), last))),
	           max(UnpackDepth(min(base + ivec2(0, 1), last)), UnpackDepth(min(base + ivec2(1, 1), last))));
}

#endif

void main()
{
	uint depth = FarthestDepth();
	fragColor  = vec4(float(depth & 255u), float((depth >> 8) & 255u), float((depth >> 16) & 255u), 255.0) / 255.0;
}
	-->
	</source>
</shader>
