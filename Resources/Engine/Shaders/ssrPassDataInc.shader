<shader>
  <type name = "includeShader" />
  <include name = "vulkanCompatInc.shader" />
  <uniform slot = "7" name = "SsrPassData" />
  <source>
  <!--

#ifndef SSR_PASS_DATA
#define SSR_PASS_DATA

// Screen space reflection pass UBO. Mirrors `SsrPassDataLayout` in SsrPass.h byte for byte.
TK_UBO_BINDING(7) uniform SsrPassData
{
  mat4 view;               // World -> view. The g buffer stores world space normals.
  mat4 prevView;           // World -> view of the previous frame.
  mat4 viewToPrevView;     // View of this frame -> view of the previous one.
  mat4 viewToPrevClip;     // View of this frame -> clip of the previous one, to find where a surface was.
  vec4 projParams;         // (P00, P11, P20, P21): view position -> UV without a matrix multiply.
  vec4 params;             // x: intensity, y: max distance (the camera's far plane), z: thickness, w: roughness cutoff
  vec4 screenParams;       // xy: 1 / size (texel size), zw: size in pixels
  vec4 flags;              // x: debug view, y: march step count, z: debug view mode, w: frame index
  vec4 fades;              // x: screen border fade, yz: 1 / size of the g buffer
  vec4 temporal;           // x: brdf bias, y: reset the history
  vec4 denoiser;           // x: sample cap, y: history clip weight, z: history response, w: history hold
  vec4 quality;            // x: filter taps, y: resolution scale, z: lobe width
} ssrPass;

#endif
  -->
  </source>
</shader>
