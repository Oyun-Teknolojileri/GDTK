<shader>
  <type name = "includeShader" />
  <include name = "vulkanCompatInc.shader" />
  <uniform slot = "7" name = "ShadowAtlasBlurPassData" />
  <source>
  <!--

#ifndef SHADOW_ATLAS_BLUR_PASS_DATA
#define SHADOW_ATLAS_BLUR_PASS_DATA

// Pass-specific UBO consumed by shadowAtlasBlurVert.shader and shadowAtlasBlurFrag.shader.
// Mirrors `ShadowAtlasBlurPassDataLayout` in Renderer.h byte-for-byte (std140): the array sizes
// are its MaxTaps and MaxSlots.
//
// Fields:
//   stepAndLayer.xy : uv step of one texel along the blur axis
//   stepAndLayer.w  : source layer (used only when TextureArray==1)
//   counts.x        : tap count (the shader loops over the TapCount define instead)
//   counts.y        : slot count of this draw
//   counts.z        : half a texel in uv
//   taps[i].x       : tap offset in texels
//   taps[i].y       : tap weight
//   slotRects[i]    : uv min (.xy) and uv max (.zw) of slot i
TK_UBO_BINDING(7) uniform ShadowAtlasBlurPassData
{
  vec4 stepAndLayer;
  vec4 counts;
  vec4 taps[32];
  vec4 slotRects[128];
} atlasBlur;

#endif // SHADOW_ATLAS_BLUR_PASS_DATA
  -->
  </source>
</shader>
