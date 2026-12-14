<shader>
	<type name = "fragmentShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "materialCacheInc.shader" />
	<include name = "drawDataInc.shader" />
	<texture slot = "0" name = "s_diffuseColor" />
	<source>
	<!--
	// Text drawn from a single channel glyph atlas (FontAtlas). The red channel holds the glyph coverage,
	// the color and the opacity come from the material, so one atlas serves every text color.

	precision highp float;
	precision highp int;

	TK_LOC(2) in vec2 v_texture;
	layout(location = 0) out vec4 fragColor;

	TK_SAMPLER_BINDING(0) uniform sampler2D s_diffuseColor;

	void main()
	{
		Material material = GetMaterial();
		float coverage    = texture(s_diffuseColor, v_texture).r;
		fragColor         = vec4(material.color, material.alpha * coverage);
	}
	-->
	</source>
</shader>
