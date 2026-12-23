/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "IGraphicsBackend.h"
#include "Stats.h"
#include "Types.h"

namespace ToolKit
{

  struct RHIConstants
  {
    static constexpr ubyte TextureSlotCount              = 32;

    /**
     * Upper bound any backend this engine runs on supports, and the answer a backend that cannot
     * ask its device gives. GL ES 3.0 only guarantees 4096; the constant is the ceiling, not a
     * promise, which is why the renderer asks and only falls back to it.
     */
    static constexpr int MaxTextureSize                  = 16384;
    static constexpr ubyte MaxLightsPerObject            = 128;
    static constexpr uint ShadowAtlasSlot                = 8;
    static constexpr uint SpecularIBLLods                = 7;
    static constexpr uint BrdfLutTextureSize             = 512;
    static constexpr float ShadowBiasMultiplier          = 0.01f;

    /** Update drawDataInc.shader MAX_CASCADE_COUNT accordingly. */
    static constexpr uint MaxCascadeCount                = 4;

    /** Update drawDataInc.shader DIRECTIONAL_LIGHT_CACHE_ITEM_COUNT accordingly. */
    static constexpr uint DirectionalLightCacheItemCount = 12;

    /** Update drawDataInc.shader MAX_DIRECTIONAL_LIGHT_PER_OBJECT accordingly. */
    static constexpr uint MaxDirectionalLightPerObject   = 8;

    /** Update drawDataInc.shader POINT_LIGHT_CACHE_ITEM_COUNT accordingly. */
    static constexpr uint PointLightCacheItemCount       = 32;

    /** Update drawDataInc.shader MAX_POINT_LIGHT_PER_OBJECT accordingly. */
    static constexpr uint MaxPointLightPerObject         = 24;

    /** Update drawDataInc.shader SPOT_LIGHT_CACHE_ITEM_COUNT accordingly. */
    static constexpr uint SpotLightCacheItemCount        = 32;

    /** Update drawDataInc.shader MAX_SPOT_LIGHT_PER_OBJECT accordingly. */
    static constexpr uint MaxSpotLightPerObject          = 24;

    /**
     * Instances one draw can carry, see Renderer::RenderInstances. A longer run takes more draws.
     * Update perDrawDataInc.shader PER_DRAW_MAX_INSTANCES accordingly.
     */
    static constexpr uint MaxInstancesPerDraw            = 20;
  };

  /** Reserved uniform buffer slot assignments for global engine UBOs.
   *  Custom (pass-specific) UBOs must use slots >= FirstCustomSlot. */
  namespace ReservedUniformBufferSlots
  {
    constexpr int CameraData              = 0;
    constexpr int GraphicConstantsData    = 1;
    constexpr int PerDrawData             = 2;
    constexpr int DirectionalLightBuffer  = 3;
    constexpr int PointLightCache         = 4;
    constexpr int SpotLightCache          = 5;
    constexpr int DirectionalShadowBuffer = 6;

    constexpr int GlobalBufferCount       = 7;
    constexpr int FirstCustomSlot         = GlobalBufferCount;
  } // namespace ReservedUniformBufferSlots

} // namespace ToolKit
