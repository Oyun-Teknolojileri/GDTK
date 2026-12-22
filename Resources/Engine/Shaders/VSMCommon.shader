<shader>
	<type name = "includeShader" />
	<source>
	<!--
  #ifndef VSM_COMMON_SHADER
  #define VSM_COMMON_SHADER

  // ---------------------------------------------------------------------------
  // EVSM Configuration (Filament style)
  // https://google.github.io/filament/Filament.html
  // ---------------------------------------------------------------------------

  const float VsmExponent = 5.54;
  const float VsmMaxMoment = 65000.0;

  // exp(x) is exp2(x * Log2E), which is how the hardware computes it. Written out so the constants fold.
  const float Log2E = 1.44269504;

  // ---------------------------------------------------------------------------
  // Depth warping (Filament: evaluateEVSM)
  // ---------------------------------------------------------------------------

  // exp(VsmExponent * depth) of a depth in [-1, 1], such as the clip space depth of an orthographic camera.
  float WarpSignedDepth(float depth)
  {
      return exp2(depth * (VsmExponent * Log2E));
  }

  // The same for a depth in [0, 1].
  float WarpDepth(float depth)
  {
      return exp2(depth * (2.0 * VsmExponent * Log2E) - VsmExponent * Log2E);
  }

  #endif
	-->
	</source>
</shader>
