<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<texture slot = "0" name = "s_trace" />
	<source>
	<!--

precision highp float;
precision highp int;

TK_LOC(2) in vec2 v_texture;

layout (location = 0) out vec4 fragColor;

TK_SAMPLER_BINDING(0) uniform sampler2D s_trace; // rgb: the stage the debug view shows.

// Shows the debug view of the reflections in place of the frame. The reflections themselves are blended by the
// forward shader (ScreenReflection in defaultFragment.shader), so nothing is composited here.
void main()
{
	fragColor = vec4(texture(s_trace, v_texture).rgb, 1.0);
}

	-->
	</source>
</shader>
