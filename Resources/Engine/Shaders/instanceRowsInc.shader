<shader>
	<type name = "includeShader" />
	<include name = "vulkanCompatInc.shader" />
	<include name = "perDrawDataInc.shader" />
	<source>
	<!--
	#ifndef INSTANCE_ROWS
	#define INSTANCE_ROWS

	// Transform of the object being drawn, for a vertex stage that draws instances (PER_DRAW_INSTANCES)
	// or has a variant that does. Without the define the object is the draw's only one.
	//
	// The matrices of the instances come from the per draw block. They used to be fetched from a texture,
	// and on a tile based gpu every vertex waited for its texels: 6 of the 8 ms the shadow maps took on a
	// PowerVR phone, and 3 to 8 ms of the frame in a map whose shared draws hold many vertices.
	//////////////////////////////////////////

	#if PER_DRAW_INSTANCES

	// World position of a vertex. The fourth row of a model matrix is 0 0 0 1, so w passes through.
	// The product is written as the one below the #else and not as three dot products, which add up in
	// another order: an object can be an instance in one pass and alone in the next, and the forward pass
	// tests its depth against the one the prepass wrote.
	vec4 InstanceWorldPosition(vec4 localPos)
	{
		int row     = TK_INSTANCE_ID * PER_DRAW_ROWS_PER_INSTANCE;
		mat3x4 rows = mat3x4(perDraw._instanceRows[row],
		                     perDraw._instanceRows[row + 1],
		                     perDraw._instanceRows[row + 2]);
		return vec4(transpose(rows) * localPos, localPos.w);
	}

	// Takes normals and tangents to the world, up to a positive scale: every user normalizes the result.
	// The rows of the inverse transpose are the cross products of the matrix's rows over its determinant,
	// so of the determinant only the sign is left to apply. It is negative for a mirrored object.
	mat3 InstanceNormalMatrix()
	{
		int row = TK_INSTANCE_ID * PER_DRAW_ROWS_PER_INSTANCE;
		vec3 x  = perDraw._instanceRows[row].xyz;
		vec3 y  = perDraw._instanceRows[row + 1].xyz;
		vec3 z  = perDraw._instanceRows[row + 2].xyz;

		vec3 yz    = cross(y, z);
		float side = dot(x, yz) < 0.0 ? -1.0 : 1.0;
		return transpose(mat3(yz, cross(z, x), cross(x, y))) * side;
	}

	#else

	vec4 InstanceWorldPosition(vec4 localPos) { return perDraw._model * localPos; }

	mat3 InstanceNormalMatrix() { return mat3(perDraw._inverseTransposeModel); }

	#endif

	#endif // INSTANCE_ROWS
	-->
	</source>
</shader>
