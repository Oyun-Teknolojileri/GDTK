/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file GpuTraceDevice.h
 *
 * The device half of the GPU tracer, private to this module. GpuPathTracer splits the work into
 * chunks, times the dispatches and handles cancel and progress; a GpuTraceDevice only uploads,
 * dispatches one kernel and reads back. There is one per API: the OpenGL 4.3 one in
 * GpuPathTracer.cpp and the Vulkan one in GpuVulkan.cpp, both running Shaders/GpuTrace.comp.
 */

#include "GpuPathTracer.h"

#include <memory>
#include <vector>

namespace ToolKit
{
  namespace LightProbeBake
  {

    /** The scene in the layout the shader reads, built once by GpuPathTracer::Upload. */
    struct GpuSceneData
    {
      std::vector<Vec4> nodes;
      std::vector<Vec4> triangles;
      std::vector<Vec4> normals;
      std::vector<Vec4> materials;
      std::vector<Vec4> lights;
      const std::vector<float>* hdri = nullptr;

      uint nodeCount                 = 0;
      uint materialCount             = 0;
      uint lightCount                = 0;
      int skyMode                    = 0;
      Vec3 skyTop                    = Vec3(0.0f);
      Vec3 skyMiddle                 = Vec3(0.0f);
      Vec3 skyBottom                 = Vec3(0.0f);
      float skyExponent              = 1.0f;
      IVec2 hdriSize                 = IVec2(1);
      Mat3 skyRotation               = Mat3(1.0f);
    };

    /**
     * The three variants of the shader. Probe dispatched with no samples runs the probe placement
     * test instead of the trace and writes GpuPlacementFloats per item into the SH buffer.
     */
    enum class GpuKernel
    {
      Validity,
      Trace,
      Probe
    };

    /** Floats the placement test writes per item, at the start of the item's SH row. */
    constexpr uint GpuPlacementFloats = 12;

    /** Values that stay fixed for a whole trace. */
    struct GpuTraceSettings
    {
      int bounces             = 3;
      int validityRays        = 0;
      float backfaceThreshold = 0.25f;
      uint coefficientCount   = 0;
    };

    /** Floats a probe accumulates: nine spherical harmonic coefficients, three channels each. */
    constexpr uint GpuProbeShFloats = 27;

    /** Invocations per work group, the shader's local_size_x. */
    constexpr uint GpuGroupSize     = 32;

    class GpuTraceDevice
    {
     public:
      virtual ~GpuTraceDevice()                                                   = default;

      /** Uploads the scene buffers. Replaces an earlier upload. */
      virtual bool Upload(const GpuSceneData& scene, String& error)               = 0;

      /** Makes room for `items` texels or probes per dispatch. */
      virtual bool Reserve(size_t items, bool probes, String& error)              = 0;

      /** Sets the values that stay fixed for the trace that follows. */
      virtual bool Begin(const GpuTraceSettings& settings, String& error)         = 0;

      /** Writes the items of the next chunk. */
      virtual bool WriteItems(const GpuTexel* items, size_t count, String& error) = 0;

      /**
       * Runs one kernel over `count` items and waits for it, so the queue stays one dispatch deep
       * and no command runs long enough to trip the driver's watchdog.
       * @param seconds receives the GPU's own time for the dispatch, zero when it can not be had.
       */
      virtual bool Dispatch(GpuKernel kernel,
                            uint count,
                            uint sampleBase,
                            uint sampleCount,
                            double& seconds,
                            String& error)                                        = 0;

      /** Reads the first `count` accumulator entries. */
      virtual bool ReadAccum(Vec4* out, size_t count, String& error)              = 0;

      /** Reads the spherical harmonic sums of the first `count` probes, GpuProbeShFloats each. */
      virtual bool ReadSh(float* out, size_t count, String& error)                = 0;

      /**
       * Wall time one dispatch should take. A device that also draws the desktop gets a short one,
       * because every dispatch holds the screen for its length; a device with no display can take
       * a long one and lose less to the wait between dispatches.
       */
      virtual double TargetDispatchSeconds() const                                = 0;

      virtual const String& Name() const                                          = 0;
    };

    /**
     * Wall time a dispatch takes on a GPU that also draws the desktop. The desktop and every game on
     * that GPU wait for the dispatch, so it is kept to about a frame at 30 Hz.
     */
    constexpr double GpuDisplayDispatchSeconds  = 0.03;

    /**
     * Wall time a dispatch takes on a GPU that drives no display. Nobody waits for it, but Windows
     * still resets a GPU whose command runs for two seconds (TDR, "device lost"), and the next
     * dispatch can be several times heavier than the one it was sized from, so it stays twenty times
     * below that. The wait between dispatches costs well under a millisecond on Vulkan.
     */
    constexpr double GpuHeadlessDispatchSeconds = 0.1;

    /**
     * Loads Vulkan, lists the GPUs and picks the one to trace on: the most capable (discrete over
     * integrated) and among equals the least busy (no display attached, lowest load, most free
     * memory). Logs every candidate.
     * @param description receives the chosen device and why, for the log.
     * @return Null with `error` filled when there is no usable Vulkan device.
     */
    std::shared_ptr<VulkanRuntime> CreateVulkanRuntime(String& description, String& error);

    /** Builds a trace device on the chosen Vulkan GPU. Null with `error` filled when it can not. */
    std::unique_ptr<GpuTraceDevice> CreateVulkanTraceDevice(const std::shared_ptr<VulkanRuntime>& runtime,
                                                            String& error);

  } // namespace LightProbeBake
} // namespace ToolKit
