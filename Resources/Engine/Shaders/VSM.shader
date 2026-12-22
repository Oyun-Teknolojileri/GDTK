<shader>
	<type name = "includeShader" />
	<include name = "VSMCommon.shader" />
	<source>
	<!--
  #ifndef VSM_SHADER
  #define VSM_SHADER

  // ---------------------------------------------------------------------------
  // Utility
  // ---------------------------------------------------------------------------

  float saturate(float value)
  {
    return clamp(value, 0.0, 1.0);
  }

  // ---------------------------------------------------------------------------
  // Chebyshev Upper Bound (Filament style)
  // https://google.github.io/filament/Filament.html
  // ---------------------------------------------------------------------------

  // Keeps a surface exactly as deep as its casters lit when the variance is zero too.
  const float VsmMinSpread = 1e-12;

  // Part of the light that reaches a surface at depth mean, 1 when it lies in front of the casters.
  // bleedingScale is 1 / (1 - light bleeding reduction).
  float ChebyshevUpperBound(vec2 moments, float mean, float minVariance, float bleedingScale)
  {
      // How far the surface lies behind the mean depth of the casters.
      float d  = max(mean - moments.x, 0.0);
      float d2 = d * d;

      // Variance with clamped minimum to reduce acne
      float variance = max(moments.y - moments.x * moments.x, minVariance);

      // Standard Chebyshev inequality, for the part that is blocked: 1 - variance / (variance + d2).
      float blocked = d2 / max(variance + d2, VsmMinSpread);

      // Light Bleeding Reduction (Filament style)
      // Remaps the lit part from [reduction, 1] to [0, 1]
      return saturate(1.0 - blocked * bleedingScale);
  }

  #endif
	-->
	</source>
</shader>