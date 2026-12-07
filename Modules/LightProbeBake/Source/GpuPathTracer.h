/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file GpuPathTracer.h
 *
 * Compute shader version of the bake's path tracer, private to this module. It runs on Vulkan when
 * a Vulkan device can be had, and on OpenGL 4.3 otherwise; both run Shaders/GpuTrace.comp.
 *
 * The engine's own renderer carries no compute entry points, so the module owns both halves:
 *
 *  - GpuBakeContext: picks the device. Vulkan lists every GPU of the machine, so the context takes
 *    the most capable one and, among equals, the least busy: one that drives no display, with the
 *    lowest load and the most free memory (GpuVulkan.cpp). Tracing on a GPU that also draws the
 *    desktop stalls the desktop and the game for every dispatch. Without Vulkan the context is a
 *    hidden window with a GL 4.3 core context of its own, created through SDL next to whatever
 *    context the host already has; OpenGL can not choose the GPU, the driver does.
 *  - GpuPathTracer: uploads the BakeScene (BVH, triangles, materials, lights, sky) into storage
 *    buffers and runs the same transport TraceRadiance runs on the CPU - same BVH traversal, same
 *    light sampling, same Russian roulette and clamps - one invocation per texel.
 *
 * The environment variable TK_GPUBAKE_API=gl skips Vulkan, TK_GPUBAKE_API=vulkan refuses the GL
 * fallback, and TK_GPUBAKE_DEVICE=<text> takes the first Vulkan device whose name contains it.
 *
 * Random numbers differ from the CPU tracer (no 64 bit integers in GLSL 4.30), so the two do not
 * produce the same bytes, but they estimate the same quantity.
 */

#include "BakeScene.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

namespace ToolKit
{
  namespace LightProbeBake
  {

    struct VulkanRuntime;
    class GpuTraceDevice;

    /** The GPU the tracer runs on: a chosen Vulkan device, or a hidden window with a GL 4.3 context. */
    class GpuBakeContext
    {
     public:
      GpuBakeContext();
      ~GpuBakeContext();

      GpuBakeContext(const GpuBakeContext&)            = delete;
      GpuBakeContext& operator=(const GpuBakeContext&) = delete;

      /**
       * Picks a Vulkan device, or creates the GL window and context when there is none. Call on the
       * thread that runs SDL's video subsystem. The GL context is left current on the calling thread
       * only if no context was current before; otherwise the previous one is restored.
       * @return False with `error` filled when neither API can be had.
       */
      bool Create(String& error);

      /** Makes a GL context current on the calling thread. Nothing to do for Vulkan. */
      bool MakeCurrent();

      /** Detaches a GL context from the calling thread. */
      void ReleaseCurrent();

      /** Destroys the context. Call on the creating thread, with no GL tracer alive. */
      void Destroy();

      bool IsValid() const { return m_context != nullptr || m_vulkan != nullptr; }

      /** The chosen Vulkan device, null when the context is OpenGL. */
      const std::shared_ptr<VulkanRuntime>& Vulkan() const { return m_vulkan; }

      /** The device the context runs on and why it was taken, for the log. */
      const String& Description() const { return m_description; }

     private:
      bool CreateGl(String& error);

     private:
      void* m_window  = nullptr;
      void* m_context = nullptr;
      std::shared_ptr<VulkanRuntime> m_vulkan;
      String m_description;

      /** True when Create started SDL's video subsystem and Destroy has to stop it again. */
      bool m_ownsVideo = false;
    };

    /** One texel to trace, in the layout the compute shader reads. */
    struct GpuTexel
    {
      /** Ray origin, already lifted off the surface. */
      Vec3 origin    = Vec3(0.0f);

      /** Distance within which back faces count against the texel; zero skips the test. */
      float reach    = 0.0f;

      /** Shading normal the hemisphere is sampled around. */
      Vec3 normal    = Vec3(0.0f, 1.0f, 0.0f);

      /** Per texel random seed. */
      uint seed      = 0;

      /** Face normal; rays below it are folded back up. */
      Vec3 geoNormal = Vec3(0.0f, 1.0f, 0.0f);

      float unused   = 0.0f;
    };

    static_assert(sizeof(GpuTexel) == 48, "GpuTexel must match the shader's TexelData.");

    struct GpuTraceParams
    {
      int samples                            = 128;
      int bounces                            = 3;

      /** Rays of the inside-geometry test; zero turns it off. */
      int validityRays                       = 0;

      /** Share of validity rays that may hit a back face before the texel is dropped. */
      float backfaceThreshold                = 0.25f;

      /** Polled between dispatches. May be null. */
      std::atomic<bool>* cancel              = nullptr;

      /** Texels finished so far. Called between dispatches. May be null. */
      std::function<void(size_t)> onProgress = nullptr;
    };

    /** What the device did, summed over every call of a tracer, for the bake log. */
    struct GpuTraceStats
    {
      /** GPU time of the dispatches, from the device's timer. */
      double gpuSeconds = 0.0;

      /** The longest dispatch. */
      double longest    = 0.0;
      size_t dispatches = 0;
    };

    /**
     * Compute shader path tracer. On a GL context every method expects the GpuBakeContext it was
     * initialized with to be current on the calling thread, the destructor included.
     */
    class GpuPathTracer
    {
     public:
      GpuPathTracer();
      ~GpuPathTracer();

      GpuPathTracer(const GpuPathTracer&)            = delete;
      GpuPathTracer& operator=(const GpuPathTracer&) = delete;

      /** Builds the compute programs on the device of `context`. */
      bool Init(GpuBakeContext& context, String& error);

      /** Uploads the scene. Replaces whatever an earlier call uploaded. */
      bool Upload(const BakeScene& scene, String& error);

      /**
       * Traces every texel. `out` receives, per texel, the mean radiance over the samples in rgb
       * and the validity in w: 1 traced, 0 inside geometry.
       * @return False on cancel or a device failure.
       */
      bool Trace(const std::vector<GpuTexel>& texels,
                 const GpuTraceParams& params,
                 std::vector<Vec4>& out,
                 String& error);

      /**
       * Traces every probe over the whole sphere and projects the radiance onto spherical
       * harmonics on the GPU. `out` receives 27 floats per probe - nine coefficients, rgb each,
       * in ShBasis order - holding the plain sum of radiance times basis over the samples; the
       * caller applies 4 pi / N and the band factors. Coefficients past `coefficientCount` stay
       * zero. GpuTexel::normal, geoNormal and reach are not read.
       * @return False on cancel or a device failure.
       */
      bool TraceProbes(const std::vector<GpuTexel>& probes,
                       const GpuTraceParams& params,
                       uint coefficientCount,
                       std::vector<float>& out,
                       String& error);

      /**
       * Runs the probe placement test (EvaluateProbeValidity's rays) for every probe. GpuTexel::origin
       * is the position, reach the enclosure distance and normal.x the distance past which a hit
       * counts as open. `out` receives GpuPlacementFloats per probe, laid out as the shader's
       * EvaluatePlacement writes them; ProbeValidityFromGpu turns a row into a ProbeValidity.
       * @return False on cancel or a device failure.
       */
      bool EvaluatePlacement(const std::vector<GpuTexel>& probes,
                             int rayCount,
                             std::atomic<bool>* cancel,
                             std::vector<float>& out,
                             String& error);

      /** The device's name and API, for the log. */
      const String& DeviceName() const { return m_deviceName; }

      /** Totals over every call since Init. */
      const GpuTraceStats& Stats() const { return m_stats; }

      /** Frees every device object. Called by the destructor too. */
      void Release();

     private:
      std::unique_ptr<GpuTraceDevice> m_device;
      String m_deviceName;

      /**
       * Seconds one sample of one item took on the device, kept between calls; zero before the first.
       * A lightmap bake traces atlas by atlas and a probe refinement region by region; starting every
       * call from small dispatches again spent most of each one on the wait behind every dispatch.
       */
      double m_texelRate     = 0.0;
      double m_probeRate     = 0.0;
      double m_placementRate = 0.0;
      GpuTraceStats m_stats;
    };

    /**
     * A GpuPathTracer several threads trace through, the probe bake's. The scene is uploaded once,
     * and every call takes a lock and makes the context current around itself, because a GL context
     * is current on one thread at a time (and a Vulkan queue takes one submit at a time) and the
     * refinement verifies its regions from several. A GL context must therefore not be current on
     * any thread while this is in use.
     */
    class SharedGpuTracer
    {
     public:
      SharedGpuTracer();
      ~SharedGpuTracer();

      SharedGpuTracer(const SharedGpuTracer&)            = delete;
      SharedGpuTracer& operator=(const SharedGpuTracer&) = delete;

      /** Builds the tracer on `context` and uploads `scene`. False with `error` filled on failure. */
      bool Start(GpuBakeContext* context, const BakeScene& scene, String& error);

      /** GpuPathTracer::TraceProbes, under the lock. */
      bool TraceProbes(const std::vector<GpuTexel>& probes,
                       const GpuTraceParams& params,
                       uint coefficientCount,
                       std::vector<float>& out,
                       String& error);

      /** GpuPathTracer::EvaluatePlacement, under the lock. */
      bool EvaluatePlacement(const std::vector<GpuTexel>& probes,
                             int rayCount,
                             std::atomic<bool>* cancel,
                             std::vector<float>& out,
                             String& error);

      const String& DeviceName() const { return m_deviceName; }

     private:
      std::mutex m_mutex;
      GpuBakeContext* m_context = nullptr;
      std::unique_ptr<GpuPathTracer> m_tracer;
      String m_deviceName;
    };

  } // namespace LightProbeBake
} // namespace ToolKit
