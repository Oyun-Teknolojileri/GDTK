<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "perDrawDataInc.shader" />
	<source>
	<!--
	#ifndef INSTANCE_ROWS
	#define INSTANCE_ROWS

	// Model matrices of the shadow map programs, for the vertex stage of a program that declares
	// PER_DRAW_INSTANCES.
	//
	// They come from the per draw block and not from the instance texture (instanceDataInc.shader) the
	// other passes use. A shadow map is nothing but vertices, and on a tile based gpu every one of them
	// waited for the four texels of its matrix: 6 of the 8 ms the maps took on a PowerVR phone.
	//////////////////////////////////////////

	// World position of a vertex of the instance being drawn. The fourth row of a model matrix is
	// 0 0 0 1, so w passes through.
	vec4 InstanceWorldPosition(vec4 localPos)
	{
		int row = TK_INSTANCE_ID * PER_DRAW_ROWS_PER_INSTANCE;
		return vec4(dot(perDraw._instanceRows[row], localPos),
		            dot(perDraw._instanceRows[row + 1], localPos),
		            dot(perDraw._instanceRows[row + 2], localPos),
		            localPos.w);
	}

	#endif // INSTANCE_ROWS
	-->
	</source>
</shader>
