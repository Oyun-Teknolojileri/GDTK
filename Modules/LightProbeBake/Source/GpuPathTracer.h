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
 * OpenGL 4.3 compute version of the bake's path tracer, private to this module.
 *
 * The engine renders through GL 3.3 / GLES 3.0 and its loader carries no compute entry points,
 * so the module owns both halves itself:
 *
 *  - GpuBakeContext: a hidden window with a GL 4.3 core context of its own, created through SDL
 *    next to whatever context the host already has, and restored afterwards. A host thread other
 *    than the creating one may make it current, which is how the editor traces on its worker.
 *  - GpuPathTracer: loads the handful of GL functions it needs, uploads the BakeScene (BVH,
 *    triangles, materials, lights, sky) into storage buffers and runs the same transport
 *    TraceRadiance runs on the CPU - same BVH traversal, same light sampling, same Russian
 *    roulette and clamps - one invocation per texel.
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

    /** A hidden window that owns an OpenGL 4.3 core context for the GPU tracer. */
    class GpuBakeContext
    {
     public:
      GpuBakeContext();
      ~GpuBakeContext();

      GpuBakeContext(const GpuBakeContext&)            = delete;
      GpuBakeContext& operator=(const GpuBakeContext&) = delete;

      /**
       * Creates the window and the context. Call on the thread that runs SDL's video subsystem.
       * Leaves the context current on the calling thread only if no context was current before;
       * otherwise the previous one is restored.
       * @return False with `error` filled when no 4.3 context can be had.
       */
      bool Create(String& error);

      /** Makes the context current on the calling thread. */
      bool MakeCurrent();

      /** Detaches the context from the calling thread. */
      void ReleaseCurrent();

      /** Destroys the context and the window. Call on the creating thread, with no tracer alive. */
      void Destroy();

      bool IsValid() const { return m_context != nullptr; }

     private:
      void* m_window   = nullptr;
      void* m_context  = nullptr;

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

    /**
     * Compute shader path tracer. Every method expects the GpuBakeContext it was initialized
     * with to be current on the calling thread, the destructor included.
     */
    class GpuPathTracer
    {
     public:
      GpuPathTracer();
      ~GpuPathTracer();

      GpuPathTracer(const GpuPathTracer&)            = delete;
      GpuPathTracer& operator=(const GpuPathTracer&) = delete;

      /** Loads the GL functions and builds the compute program. */
      bool Init(String& error);

      /** Uploads the scene. Replaces whatever an earlier call uploaded. */
      bool Upload(const BakeScene& scene, String& error);

      /**
       * Traces every texel. `out` receives, per texel, the mean radiance over the samples in rgb
       * and the validity in w: 1 traced, 0 inside geometry.
       * @return False on cancel or a GL failure.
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
       * @return False on cancel or a GL failure.
       */
      bool TraceProbes(const std::vector<GpuTexel>& probes,
                       const GpuTraceParams& params,
                       uint coefficientCount,
                       std::vector<float>& out,
                       String& error);

      /** The GL_RENDERER string of the context, for the log. */
      const String& DeviceName() const { return m_deviceName; }

      /** Frees every GL object. Called by the destructor too. */
      void Release();

     private:
      struct Impl;
      std::unique_ptr<Impl> m_impl;
      String m_deviceName;
    };

    /**
     * A GpuPathTracer several threads trace through, the probe bake's. The scene is uploaded once,
     * and every call takes a lock and makes the context current around itself, because a GL context
     * is current on one thread at a time and the refinement verifies its regions from several. The
     * context must therefore not be current on any thread while this is in use.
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

      const String& DeviceName() const { return m_deviceName; }

     private:
      std::mutex m_mutex;
      GpuBakeContext* m_context = nullptr;
      std::unique_ptr<GpuPathTracer> m_tracer;
      String m_deviceName;
    };

  } // namespace LightProbeBake
} // namespace ToolKit
