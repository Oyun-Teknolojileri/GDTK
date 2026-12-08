/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "GpuPathTracer.h"

#include "GpuTraceDevice.h"

#include <SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <DebugNew.h>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
#ifdef _WIN32
  #define TK_GPUBAKE_APIENTRY __stdcall
#else
  #define TK_GPUBAKE_APIENTRY
#endif

      // The GL values the tracer uses, spelled out so this file does not depend on a loader header.
      constexpr uint GlComputeShader             = 0x91B9;
      constexpr uint GlCompileStatus             = 0x8B81;
      constexpr uint GlLinkStatus                = 0x8B82;
      constexpr uint GlInfoLogLength             = 0x8B84;
      constexpr uint GlShaderStorageBuffer       = 0x90D2;
      constexpr uint GlStaticDraw                = 0x88E4;
      constexpr uint GlDynamicCopy               = 0x88EA;
      constexpr uint GlShaderStorageBarrierBit   = 0x00002000;
      constexpr uint GlBufferUpdateBarrierBit    = 0x00000200;
      constexpr uint GlRenderer                  = 0x1F01;
      constexpr uint GlVersion                   = 0x1F02;
      constexpr uint GlMaxShaderStorageBlockSize = 0x90DE;
      constexpr uint GlNoError                   = 0;
      constexpr uint GlTimeElapsed               = 0x88BF;
      constexpr uint GlQueryResult               = 0x8866;

      /** Texels per dispatch the tracer starts with, before it has timed one. */
      constexpr size_t InitialChunk              = 16384;
      constexpr size_t MinChunk                  = 1024;
      constexpr size_t MaxChunk                  = 262144;

      /** Samples one invocation takes per dispatch, before the timing has seen one. */
      constexpr int SamplesPerPass               = 4;

      /**
       * Most samples a dispatch may take. A refinement region is a few thousand probes and a lightmap
       * atlas a few hundred thousand texels, too few to fill a dispatch of the target length at
       * SamplesPerPass, so the dispatches would be short with a wait behind every one and the GPU
       * idle half the time; the samples per dispatch grow instead, up to this.
       */
      constexpr int MaxSamplesPerPass            = 256;

      /** Scene buffer slots, the shader's binding points. */
      enum Binding : uint
      {
        NodeBinding     = 0,
        TriangleBinding = 1,
        NormalBinding   = 2,
        MaterialBinding = 3,
        LightBinding    = 4,
        SkyBinding      = 5,
        TexelBinding    = 6,
        AccumBinding    = 7,
        ShBinding       = 8,
        BindingCount    = 9
      };

      // Shaders/GpuTrace.comp as a string, written by the build (CMake/EmbedShaderText.cmake).
#include "GpuTraceSource.inl"

      float BitsToFloat(uint value)
      {
        float result = 0.0f;
        std::memcpy(&result, &value, sizeof(result));
        return result;
      }

      /** The SDL attributes the context creation changes, saved and restored around it. */
      const SDL_GLattr SavedAttributes[] = {SDL_GL_CONTEXT_PROFILE_MASK,
                                            SDL_GL_CONTEXT_MAJOR_VERSION,
                                            SDL_GL_CONTEXT_MINOR_VERSION,
                                            SDL_GL_CONTEXT_FLAGS,
                                            SDL_GL_SHARE_WITH_CURRENT_CONTEXT,
                                            SDL_GL_DOUBLEBUFFER,
                                            SDL_GL_DEPTH_SIZE,
                                            SDL_GL_STENCIL_SIZE,
                                            SDL_GL_FRAMEBUFFER_SRGB_CAPABLE};

      /** Coordinate of the box padded into a node without a second child; far beyond RayFar. */
      constexpr float EmptyBoxCoordinate = 3.0e30f;

      constexpr int RequiredMajor        = 4;
      constexpr int RequiredMinor        = 3;

      /** The environment's TK_GPUBAKE_API, lower case: "gl", "vulkan" or empty. */
      String RequestedApi()
      {
        const char* value = SDL_getenv("TK_GPUBAKE_API");
        String api        = value != nullptr ? value : "";
        std::transform(api.begin(),
                       api.end(),
                       api.begin(),
                       [](char c) -> char { return (char) std::tolower((unsigned char) c); });
        return api;
      }
    } // namespace

    ////////////////////////////////////////
    // GpuBakeContext
    ////////////////////////////////////////

    GpuBakeContext::GpuBakeContext() {}

    GpuBakeContext::~GpuBakeContext() { Destroy(); }

    namespace
    {
      /**
       * Binds the caller's GL context again after Vulkan was brought up on the same thread.
       *
       * Creating a Vulkan instance loads every implicit layer installed on the machine, and a layer
       * may hook OpenGL as well (OBS's capture hook loaded at that moment where this was found). The
       * editor's next GL call then read through a null context inside the driver (an access
       * violation at a small address in nvoglv64.dll, on the first mesh upload after Bake). SDL
       * caches the current context per thread and skips a MakeCurrent it believes is a no-op, so
       * the context is released first to force the real bind.
       */
      void RestoreGlContext(SDL_Window* window, SDL_GLContext context)
      {
        if (window == nullptr || context == nullptr)
        {
          return;
        }

        SDL_GL_MakeCurrent(window, nullptr);
        if (SDL_GL_MakeCurrent(window, context) != 0)
        {
          TK_ERR("GPU bake: the caller's OpenGL context could not be made current again: %s", SDL_GetError());
        }
      }
    } // namespace

    bool GpuBakeContext::Create(String& error)
    {
      Destroy();

      const String api = RequestedApi();
      String vulkanError;
#ifdef TK_GPUBAKE_VULKAN
      if (api != "gl")
      {
        SDL_Window* callerWindow    = SDL_WasInit(SDL_INIT_VIDEO) != 0 ? SDL_GL_GetCurrentWindow() : nullptr;
        SDL_GLContext callerContext = callerWindow != nullptr ? SDL_GL_GetCurrentContext() : nullptr;
        m_vulkan                    = CreateVulkanRuntime(m_description, vulkanError);
        RestoreGlContext(callerWindow, callerContext);
        if (m_vulkan != nullptr)
        {
          return true;
        }
      }
      else
      {
        vulkanError = "TK_GPUBAKE_API=gl";
      }
#else
      vulkanError = "this build has no Vulkan tracer";
#endif

      if (api == "vulkan")
      {
        error = "No Vulkan GPU (" + vulkanError + ") and TK_GPUBAKE_API=vulkan refuses OpenGL.";
        return false;
      }

      if (!CreateGl(error))
      {
        error = "No Vulkan GPU (" + vulkanError + "). " + error;
        return false;
      }

      m_description = "OpenGL 4.3, on the GPU the driver picks";
      TK_WRN("GPU bake: no Vulkan GPU (%s), tracing on OpenGL. OpenGL can not choose the GPU, so the bake may "
             "share the one that draws the desktop.",
             vulkanError.c_str());
      return true;
    }

    bool GpuBakeContext::CreateGl(String& error)
    {
      if (SDL_WasInit(SDL_INIT_VIDEO) == 0)
      {
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0)
        {
          error = String("SDL video could not start: ") + SDL_GetError();
          return false;
        }
        m_ownsVideo = true;
      }

      SDL_Window* previousWindow      = SDL_GL_GetCurrentWindow();
      SDL_GLContext previousContext   = SDL_GL_GetCurrentContext();

      constexpr size_t attributeCount = sizeof(SavedAttributes) / sizeof(SavedAttributes[0]);
      int saved[attributeCount]       = {};
      for (size_t i = 0; i < attributeCount; ++i)
      {
        SDL_GL_GetAttribute(SavedAttributes[i], &saved[i]);
      }

      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, RequiredMajor);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, RequiredMinor);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
      SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
      SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 0);
      SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
      SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
      SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 0);

      SDL_Window* window    = SDL_CreateWindow("GpuBake", 0, 0, 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
      SDL_GLContext context = nullptr;
      if (window == nullptr)
      {
        error = String("Hidden bake window could not be created: ") + SDL_GetError();
      }
      else
      {
        context = SDL_GL_CreateContext(window);
        if (context == nullptr)
        {
          error = String("OpenGL 4.3 core context could not be created: ") + SDL_GetError();
          SDL_DestroyWindow(window);
          window = nullptr;
        }
      }

      for (size_t i = 0; i < attributeCount; ++i)
      {
        SDL_GL_SetAttribute(SavedAttributes[i], saved[i]);
      }

      if (previousContext != nullptr)
      {
        SDL_GL_MakeCurrent(previousWindow, previousContext);
      }

      if (context == nullptr)
      {
        if (m_ownsVideo)
        {
          SDL_QuitSubSystem(SDL_INIT_VIDEO);
          m_ownsVideo = false;
        }
        return false;
      }

      m_window  = window;
      m_context = context;
      return true;
    }

    bool GpuBakeContext::MakeCurrent()
    {
      if (m_vulkan != nullptr)
      {
        return true;
      }

      if (m_context == nullptr)
      {
        return false;
      }

      return SDL_GL_MakeCurrent((SDL_Window*) m_window, (SDL_GLContext) m_context) == 0;
    }

    void GpuBakeContext::ReleaseCurrent()
    {
      if (m_context != nullptr && SDL_GL_GetCurrentContext() == (SDL_GLContext) m_context)
      {
        SDL_GL_MakeCurrent((SDL_Window*) m_window, nullptr);
      }
    }

    void GpuBakeContext::Destroy()
    {
      // A tracer still alive keeps its own reference, so the instance outlives it either way. Releasing
      // the last reference tears the layers down on this thread, so the caller's GL context is bound
      // again as after creating it (RestoreGlContext).
      if (m_vulkan != nullptr)
      {
        SDL_Window* callerWindow    = SDL_WasInit(SDL_INIT_VIDEO) != 0 ? SDL_GL_GetCurrentWindow() : nullptr;
        SDL_GLContext callerContext = callerWindow != nullptr ? SDL_GL_GetCurrentContext() : nullptr;
        m_vulkan                    = nullptr;
        RestoreGlContext(callerWindow, callerContext);
      }
      m_description.clear();

      if (m_context != nullptr)
      {
        SDL_GLContext current = SDL_GL_GetCurrentContext();
        SDL_Window* window    = SDL_GL_GetCurrentWindow();
        SDL_GL_DeleteContext((SDL_GLContext) m_context);

        // Deleting a current context leaves the thread without one; put back the host's.
        if (current != nullptr && current != (SDL_GLContext) m_context)
        {
          SDL_GL_MakeCurrent(window, current);
        }
        m_context = nullptr;
      }

      if (m_window != nullptr)
      {
        SDL_DestroyWindow((SDL_Window*) m_window);
        m_window = nullptr;
      }

      if (m_ownsVideo)
      {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        m_ownsVideo = false;
      }
    }

    ////////////////////////////////////////
    // GlTraceDevice
    ////////////////////////////////////////

    namespace
    {
      /** The OpenGL 4.3 device. Every call needs the context it was made on current. */
      class GlTraceDevice : public GpuTraceDevice
      {
       public:
        // Function table, loaded from the current context.
        typedef void(TK_GPUBAKE_APIENTRY* GetIntegervFn)(uint, int*);
        typedef void(TK_GPUBAKE_APIENTRY* GetInteger64vFn)(uint, int64*);
        typedef const ubyte*(TK_GPUBAKE_APIENTRY* GetStringFn)(uint);
        typedef uint(TK_GPUBAKE_APIENTRY* GetErrorFn)();
        typedef uint(TK_GPUBAKE_APIENTRY* CreateShaderFn)(uint);
        typedef void(TK_GPUBAKE_APIENTRY* ShaderSourceFn)(uint, int, const char* const*, const int*);
        typedef void(TK_GPUBAKE_APIENTRY* CompileShaderFn)(uint);
        typedef void(TK_GPUBAKE_APIENTRY* GetShaderivFn)(uint, uint, int*);
        typedef void(TK_GPUBAKE_APIENTRY* GetShaderInfoLogFn)(uint, int, int*, char*);
        typedef void(TK_GPUBAKE_APIENTRY* DeleteShaderFn)(uint);
        typedef uint(TK_GPUBAKE_APIENTRY* CreateProgramFn)();
        typedef void(TK_GPUBAKE_APIENTRY* AttachShaderFn)(uint, uint);
        typedef void(TK_GPUBAKE_APIENTRY* LinkProgramFn)(uint);
        typedef void(TK_GPUBAKE_APIENTRY* GetProgramivFn)(uint, uint, int*);
        typedef void(TK_GPUBAKE_APIENTRY* GetProgramInfoLogFn)(uint, int, int*, char*);
        typedef void(TK_GPUBAKE_APIENTRY* DeleteProgramFn)(uint);
        typedef void(TK_GPUBAKE_APIENTRY* UseProgramFn)(uint);
        typedef int(TK_GPUBAKE_APIENTRY* GetUniformLocationFn)(uint, const char*);
        typedef void(TK_GPUBAKE_APIENTRY* Uniform1uiFn)(int, uint);
        typedef void(TK_GPUBAKE_APIENTRY* Uniform1iFn)(int, int);
        typedef void(TK_GPUBAKE_APIENTRY* Uniform1fFn)(int, float);
        typedef void(TK_GPUBAKE_APIENTRY* Uniform2iFn)(int, int, int);
        typedef void(TK_GPUBAKE_APIENTRY* Uniform3fFn)(int, float, float, float);
        typedef void(TK_GPUBAKE_APIENTRY* UniformMatrix3fvFn)(int, int, ubyte, const float*);
        typedef void(TK_GPUBAKE_APIENTRY* GenBuffersFn)(int, uint*);
        typedef void(TK_GPUBAKE_APIENTRY* DeleteBuffersFn)(int, const uint*);
        typedef void(TK_GPUBAKE_APIENTRY* BindBufferFn)(uint, uint);
        typedef void(TK_GPUBAKE_APIENTRY* BufferDataFn)(uint, intptr_t, const void*, uint);
        typedef void(TK_GPUBAKE_APIENTRY* BufferSubDataFn)(uint, intptr_t, intptr_t, const void*);
        typedef void(TK_GPUBAKE_APIENTRY* GetBufferSubDataFn)(uint, intptr_t, intptr_t, void*);
        typedef void(TK_GPUBAKE_APIENTRY* BindBufferBaseFn)(uint, uint, uint);
        typedef void(TK_GPUBAKE_APIENTRY* DispatchComputeFn)(uint, uint, uint);
        typedef void(TK_GPUBAKE_APIENTRY* MemoryBarrierFn)(uint);
        typedef void(TK_GPUBAKE_APIENTRY* GenQueriesFn)(int, uint*);
        typedef void(TK_GPUBAKE_APIENTRY* DeleteQueriesFn)(int, const uint*);
        typedef void(TK_GPUBAKE_APIENTRY* BeginQueryFn)(uint, uint);
        typedef void(TK_GPUBAKE_APIENTRY* EndQueryFn)(uint);
        typedef void(TK_GPUBAKE_APIENTRY* GetQueryObjectui64vFn)(uint, uint, uint64*);

        ~GlTraceDevice() override
        {
          // The objects die with the context anyway; without it current there is nothing to call.
          if (SDL_GL_GetCurrentContext() == nullptr || deleteBuffers == nullptr)
          {
            return;
          }

          deleteBuffers(BindingCount, buffers);
          for (uint program : programs)
          {
            if (program != 0)
            {
              deleteProgram(program);
            }
          }
          if (timerQuery != 0)
          {
            deleteQueries(1, &timerQuery);
          }
        }

        /** Loads the GL functions and builds the three programs. */
        bool Init(String& error)
        {
          if (SDL_GL_GetCurrentContext() == nullptr)
          {
            error = "No OpenGL context is current.";
            return false;
          }

          if (!LoadAll(error))
          {
            return false;
          }

          int major           = 0;
          int minor           = 0;
          const char* version = (const char*) getString(GlVersion);
          if (version == nullptr || std::sscanf(version, "%d.%d", &major, &minor) != 2 ||
              major * 10 + minor < RequiredMajor * 10 + RequiredMinor)
          {
            error = String("OpenGL 4.3 is required, the context reports ") + (version ? version : "nothing") + ".";
            return false;
          }

          const char* renderer = (const char*) getString(GlRenderer);
          name                 = String(renderer != nullptr ? renderer : "unknown device") + " (OpenGL)";
          getInteger64v(GlMaxShaderStorageBlockSize, &maxBlockSize);

          if (!BuildProgram("#version 430\n#define VALIDITY_PASS 1\n#define PROBE_PASS 0\n",
                            programs[(int) GpuKernel::Validity],
                            error) ||
              !BuildProgram("#version 430\n#define VALIDITY_PASS 0\n#define PROBE_PASS 0\n",
                            programs[(int) GpuKernel::Trace],
                            error) ||
              !BuildProgram("#version 430\n#define VALIDITY_PASS 0\n#define PROBE_PASS 1\n",
                            programs[(int) GpuKernel::Probe],
                            error))
          {
            return false;
          }

          genBuffers(BindingCount, buffers);
          genQueries(1, &timerQuery);
          if (getError() != GlNoError)
          {
            error = "GL error while creating the bake tracer.";
            return false;
          }
          return true;
        }

        bool Upload(const GpuSceneData& scene, String& error) override
        {
          if (!Fill(NodeBinding, scene.nodes.data(), scene.nodes.size() * sizeof(Vec4), error) ||
              !Fill(TriangleBinding, scene.triangles.data(), scene.triangles.size() * sizeof(Vec4), error) ||
              !Fill(NormalBinding, scene.normals.data(), scene.normals.size() * sizeof(Vec4), error) ||
              !Fill(MaterialBinding, scene.materials.data(), scene.materials.size() * sizeof(Vec4), error) ||
              !Fill(LightBinding, scene.lights.data(), scene.lights.size() * sizeof(Vec4), error) ||
              !Fill(SkyBinding,
                    scene.hdri != nullptr ? scene.hdri->data() : nullptr,
                    scene.hdri != nullptr ? scene.hdri->size() * sizeof(float) : 0,
                    error))
          {
            return false;
          }

          nodeCount     = scene.nodeCount;
          materialCount = scene.materialCount;
          lightCount    = scene.lightCount;
          skyMode       = scene.skyMode;
          skyTop        = scene.skyTop;
          skyMiddle     = scene.skyMiddle;
          skyBottom     = scene.skyBottom;
          skyExponent   = scene.skyExponent;
          hdriSize      = scene.hdriSize;
          skyRotation   = scene.skyRotation;

          if (getError() != GlNoError)
          {
            error = "GL error while uploading the bake scene.";
            return false;
          }
          return true;
        }

        bool Reserve(size_t items, bool probes, String& error) override
        {
          if (items > texelCapacity)
          {
            bindBuffer(GlShaderStorageBuffer, buffers[TexelBinding]);
            bufferData(GlShaderStorageBuffer, (intptr_t) (items * sizeof(GpuTexel)), nullptr, GlDynamicCopy);
            bindBuffer(GlShaderStorageBuffer, buffers[AccumBinding]);
            bufferData(GlShaderStorageBuffer, (intptr_t) (items * sizeof(Vec4)), nullptr, GlDynamicCopy);
            texelCapacity = items;
          }

          if (probes && items > probeCapacity)
          {
            bindBuffer(GlShaderStorageBuffer, buffers[ShBinding]);
            bufferData(GlShaderStorageBuffer,
                       (intptr_t) (items * GpuProbeShFloats * sizeof(float)),
                       nullptr,
                       GlDynamicCopy);
            probeCapacity = items;
          }

          if (getError() != GlNoError)
          {
            error = "GL error while allocating the bake buffers.";
            return false;
          }
          return true;
        }

        bool Begin(const GpuTraceSettings& settings, String& error) override
        {
          // The spherical harmonic buffer has no store until a probe trace reserved one.
          const uint bound = probeCapacity > 0 ? BindingCount : (uint) ShBinding;
          for (uint binding = 0; binding < bound; ++binding)
          {
            bindBufferBase(GlShaderStorageBuffer, binding, buffers[binding]);
          }

          for (int kernel = 0; kernel < 3; ++kernel)
          {
            const uint program = programs[kernel];
            useProgram(program);
            const auto location = [&](const char* uniform) -> int { return getUniformLocation(program, uniform); };
            uniform1i(location("u_bounces"), glm::max(settings.bounces, 0));
            uniform1ui(location("u_lightCount"), lightCount);
            uniform1ui(location("u_materialCount"), materialCount);
            uniform1ui(location("u_nodeCount"), nodeCount);
            uniform1i(location("u_validityRays"), glm::max(settings.validityRays, 0));
            uniform1f(location("u_backfaceThreshold"), settings.backfaceThreshold);
            uniform1i(location("u_skyMode"), skyMode);
            uniform3f(location("u_skyTop"), skyTop.x, skyTop.y, skyTop.z);
            uniform3f(location("u_skyMiddle"), skyMiddle.x, skyMiddle.y, skyMiddle.z);
            uniform3f(location("u_skyBottom"), skyBottom.x, skyBottom.y, skyBottom.z);
            uniform1f(location("u_skyExponent"), skyExponent);
            uniform2i(location("u_hdriSize"), hdriSize.x, hdriSize.y);
            uniformMatrix3fv(location("u_skyRotation"), 1, 0, &skyRotation[0][0]);
            uniform1ui(location("u_coefficientCount"), settings.coefficientCount);

            texelCountLocation[kernel]  = location("u_texelCount");
            sampleBaseLocation[kernel]  = location("u_sampleBase");
            sampleCountLocation[kernel] = location("u_sampleCount");
          }

          if (getError() != GlNoError)
          {
            error = "GL error while setting up the trace.";
            return false;
          }
          return true;
        }

        bool WriteItems(const GpuTexel* items, size_t count, String& error) override
        {
          bindBuffer(GlShaderStorageBuffer, buffers[TexelBinding]);
          bufferSubData(GlShaderStorageBuffer, 0, (intptr_t) (count * sizeof(GpuTexel)), items);
          return true;
        }

        bool Dispatch(GpuKernel kernel, uint count, uint sampleBase, uint sampleCount, double& seconds, String& error)
            override
        {
          const int index = (int) kernel;
          useProgram(programs[index]);
          uniform1ui(texelCountLocation[index], count);
          uniform1ui(sampleBaseLocation[index], sampleBase);
          uniform1ui(sampleCountLocation[index], sampleCount);

          beginQuery(GlTimeElapsed, timerQuery);
          dispatchCompute((count + GpuGroupSize - 1) / GpuGroupSize, 1, 1);
          endQuery(GlTimeElapsed);
          memoryBarrier(GlShaderStorageBarrierBit);

          // Waiting for the result keeps the queue one dispatch deep. The time is the GPU's own:
          // wall time would also count the frames of a host (the editor) rendering on the same GPU
          // meanwhile, and the chunks would shrink to nothing around them.
          uint64 nanoseconds = 0;
          getQueryObjectui64v(timerQuery, GlQueryResult, &nanoseconds);
          seconds = (double) nanoseconds * 1.0e-9;
          return true;
        }

        bool ReadAccum(Vec4* out, size_t count, String& error) override
        {
          return ReadBack(AccumBinding, out, count * sizeof(Vec4), error);
        }

        bool ReadSh(float* out, size_t count, String& error) override
        {
          return ReadBack(ShBinding, out, count * GpuProbeShFloats * sizeof(float), error);
        }

        /** OpenGL runs where the driver puts it, which is the GPU of the desktop. */
        double TargetDispatchSeconds() const override { return GpuDisplayDispatchSeconds; }

        const String& Name() const override { return name; }

       private:
        template <typename T>
        bool Load(T& function, const char* functionName, String& error)
        {
          function = (T) SDL_GL_GetProcAddress(functionName);
          if (function == nullptr)
          {
            error = String("Missing GL function ") + functionName + ".";
            return false;
          }
          return true;
        }

        bool LoadAll(String& error)
        {
          return Load(getIntegerv, "glGetIntegerv", error) && Load(getInteger64v, "glGetInteger64v", error) &&
                 Load(getString, "glGetString", error) && Load(getError, "glGetError", error) &&
                 Load(createShader, "glCreateShader", error) && Load(shaderSource, "glShaderSource", error) &&
                 Load(compileShader, "glCompileShader", error) && Load(getShaderiv, "glGetShaderiv", error) &&
                 Load(getShaderInfoLog, "glGetShaderInfoLog", error) && Load(deleteShader, "glDeleteShader", error) &&
                 Load(createProgram, "glCreateProgram", error) && Load(attachShader, "glAttachShader", error) &&
                 Load(linkProgram, "glLinkProgram", error) && Load(getProgramiv, "glGetProgramiv", error) &&
                 Load(getProgramInfoLog, "glGetProgramInfoLog", error) &&
                 Load(deleteProgram, "glDeleteProgram", error) && Load(useProgram, "glUseProgram", error) &&
                 Load(getUniformLocation, "glGetUniformLocation", error) && Load(uniform1ui, "glUniform1ui", error) &&
                 Load(uniform1i, "glUniform1i", error) && Load(uniform1f, "glUniform1f", error) &&
                 Load(uniform2i, "glUniform2i", error) && Load(uniform3f, "glUniform3f", error) &&
                 Load(uniformMatrix3fv, "glUniformMatrix3fv", error) && Load(genBuffers, "glGenBuffers", error) &&
                 Load(deleteBuffers, "glDeleteBuffers", error) && Load(bindBuffer, "glBindBuffer", error) &&
                 Load(bufferData, "glBufferData", error) && Load(bufferSubData, "glBufferSubData", error) &&
                 Load(getBufferSubData, "glGetBufferSubData", error) &&
                 Load(bindBufferBase, "glBindBufferBase", error) && Load(dispatchCompute, "glDispatchCompute", error) &&
                 Load(memoryBarrier, "glMemoryBarrier", error) && Load(genQueries, "glGenQueries", error) &&
                 Load(deleteQueries, "glDeleteQueries", error) && Load(beginQuery, "glBeginQuery", error) &&
                 Load(endQuery, "glEndQuery", error) && Load(getQueryObjectui64v, "glGetQueryObjectui64v", error);
        }

        /** Fills buffer `binding` with `bytes`; an empty array still gets a few bytes, GL wants a store. */
        bool Fill(uint binding, const void* data, size_t bytes, String& error)
        {
          static const float zeros[16] = {};
          if (bytes == 0)
          {
            data  = zeros;
            bytes = sizeof(zeros);
          }

          if (maxBlockSize > 0 && (int64) bytes > maxBlockSize)
          {
            error = "Scene buffer of " + std::to_string(bytes >> 20) + " MB exceeds the device's " +
                    std::to_string(maxBlockSize >> 20) + " MB storage block limit.";
            return false;
          }

          bindBuffer(GlShaderStorageBuffer, buffers[binding]);
          bufferData(GlShaderStorageBuffer, (intptr_t) bytes, data, GlStaticDraw);
          return true;
        }

        /** Compiles the shader with `prologue` (version line and defines) in front of it. */
        bool BuildProgram(const char* prologue, uint& out, String& error)
        {
          const uint shader      = createShader(GlComputeShader);
          const char* sources[2] = {prologue, GpuTraceShaderSource};
          shaderSource(shader, 2, sources, nullptr);
          compileShader(shader);

          int status = 0;
          getShaderiv(shader, GlCompileStatus, &status);
          if (status == 0)
          {
            int length = 0;
            getShaderiv(shader, GlInfoLogLength, &length);
            String log((size_t) glm::max(length, 1), '\0');
            getShaderInfoLog(shader, length, nullptr, &log[0]);
            error = "Bake compute shader failed to compile: " + log;
            deleteShader(shader);
            return false;
          }

          out = createProgram();
          attachShader(out, shader);
          linkProgram(out);
          deleteShader(shader);

          getProgramiv(out, GlLinkStatus, &status);
          if (status == 0)
          {
            int length = 0;
            getProgramiv(out, GlInfoLogLength, &length);
            String log((size_t) glm::max(length, 1), '\0');
            getProgramInfoLog(out, length, nullptr, &log[0]);
            error = "Bake compute shader failed to link: " + log;
            return false;
          }
          return true;
        }

        bool ReadBack(uint binding, void* out, size_t bytes, String& error)
        {
          memoryBarrier(GlBufferUpdateBarrierBit);
          bindBuffer(GlShaderStorageBuffer, buffers[binding]);
          getBufferSubData(GlShaderStorageBuffer, 0, (intptr_t) bytes, out);
          if (getError() != GlNoError)
          {
            error = "GL error while tracing.";
            return false;
          }
          return true;
        }

       private:
        GetIntegervFn getIntegerv                 = nullptr;
        GetInteger64vFn getInteger64v             = nullptr;
        GetStringFn getString                     = nullptr;
        GetErrorFn getError                       = nullptr;
        CreateShaderFn createShader               = nullptr;
        ShaderSourceFn shaderSource               = nullptr;
        CompileShaderFn compileShader             = nullptr;
        GetShaderivFn getShaderiv                 = nullptr;
        GetShaderInfoLogFn getShaderInfoLog       = nullptr;
        DeleteShaderFn deleteShader               = nullptr;
        CreateProgramFn createProgram             = nullptr;
        AttachShaderFn attachShader               = nullptr;
        LinkProgramFn linkProgram                 = nullptr;
        GetProgramivFn getProgramiv               = nullptr;
        GetProgramInfoLogFn getProgramInfoLog     = nullptr;
        DeleteProgramFn deleteProgram             = nullptr;
        UseProgramFn useProgram                   = nullptr;
        GetUniformLocationFn getUniformLocation   = nullptr;
        Uniform1uiFn uniform1ui                   = nullptr;
        Uniform1iFn uniform1i                     = nullptr;
        Uniform1fFn uniform1f                     = nullptr;
        Uniform2iFn uniform2i                     = nullptr;
        Uniform3fFn uniform3f                     = nullptr;
        UniformMatrix3fvFn uniformMatrix3fv       = nullptr;
        GenBuffersFn genBuffers                   = nullptr;
        DeleteBuffersFn deleteBuffers             = nullptr;
        BindBufferFn bindBuffer                   = nullptr;
        BufferDataFn bufferData                   = nullptr;
        BufferSubDataFn bufferSubData             = nullptr;
        GetBufferSubDataFn getBufferSubData       = nullptr;
        BindBufferBaseFn bindBufferBase           = nullptr;
        DispatchComputeFn dispatchCompute         = nullptr;
        MemoryBarrierFn memoryBarrier             = nullptr;
        GenQueriesFn genQueries                   = nullptr;
        DeleteQueriesFn deleteQueries             = nullptr;
        BeginQueryFn beginQuery                   = nullptr;
        EndQueryFn endQuery                       = nullptr;
        GetQueryObjectui64vFn getQueryObjectui64v = nullptr;

        /** Indexed by GpuKernel. */
        uint programs[3]                          = {};
        int texelCountLocation[3]                 = {-1, -1, -1};
        int sampleBaseLocation[3]                 = {-1, -1, -1};
        int sampleCountLocation[3]                = {-1, -1, -1};
        uint timerQuery                           = 0;
        uint buffers[BindingCount]                = {};
        size_t texelCapacity                      = 0;
        size_t probeCapacity                      = 0;
        int64 maxBlockSize                        = 0;
        String name;

        // Scene state the uniforms carry.
        uint nodeCount     = 0;
        uint materialCount = 0;
        uint lightCount    = 0;
        int skyMode        = 0;
        Vec3 skyTop        = Vec3(0.0f);
        Vec3 skyMiddle     = Vec3(0.0f);
        Vec3 skyBottom     = Vec3(0.0f);
        float skyExponent  = 1.0f;
        IVec2 hdriSize     = IVec2(1);
        Mat3 skyRotation   = Mat3(1.0f);
      };
    } // namespace

    ////////////////////////////////////////
    // GpuPathTracer
    ////////////////////////////////////////

    GpuPathTracer::GpuPathTracer() {}

    GpuPathTracer::~GpuPathTracer() { Release(); }

    bool GpuPathTracer::Init(GpuBakeContext& context, String& error)
    {
      Release();

#ifdef TK_GPUBAKE_VULKAN
      if (context.Vulkan() != nullptr)
      {
        m_device = CreateVulkanTraceDevice(context.Vulkan(), error);
        if (m_device == nullptr)
        {
          return false;
        }
        m_deviceName = m_device->Name();
        return true;
      }
#endif

      std::unique_ptr<GlTraceDevice> device = std::make_unique<GlTraceDevice>();
      if (!device->Init(error))
      {
        return false;
      }

      m_device     = std::move(device);
      m_deviceName = m_device->Name();
      return true;
    }

    bool GpuPathTracer::Upload(const BakeScene& scene, String& error)
    {
      if (m_device == nullptr)
      {
        error = "GPU tracer is not initialized.";
        return false;
      }

      const std::vector<TriangleBvh::Node>& nodes = scene.bvh.Nodes();
      const std::vector<uint>& indices       = scene.bvh.Indices();
      const std::vector<Triangle>& triangles      = scene.triangles;
      GpuSceneData data;

      // Nodes carry their children's boxes: (min, first) and (max, count) per child, the integers in
      // the w bits. A leaf child is entered by its triangle range, an interior one by its index; the
      // tree keeps the CPU numbering (left child at i + 1, right at node.first), so leaf entries of
      // the array stay unused. A root that is itself a leaf gets a parent of its own.
      std::vector<Vec4>& nodeData = data.nodes;
      const auto pushChild        = [&](uint child) -> void
      {
        const TriangleBvh::Node& node = nodes[child];
        nodeData.push_back(Vec4(node.bmin, BitsToFloat(node.count > 0 ? node.first : child)));
        nodeData.push_back(Vec4(node.bmax, BitsToFloat(node.count)));
      };
      const auto pushEmpty = [&]() -> void
      {
        // A box no ray within RayFar reaches.
        nodeData.push_back(Vec4(Vec3(EmptyBoxCoordinate), BitsToFloat(0u)));
        nodeData.push_back(Vec4(Vec3(EmptyBoxCoordinate), BitsToFloat(0u)));
      };

      if (nodes.size() == 1)
      {
        nodeData.reserve(4);
        pushChild(0);
        pushEmpty();
      }
      else
      {
        nodeData.reserve(nodes.size() * 4);
        for (uint i = 0; i < (uint) nodes.size(); ++i)
        {
          if (nodes[i].count > 0)
          {
            pushEmpty();
            pushEmpty();
            continue;
          }
          pushChild(i + 1);
          pushChild(nodes[i].first);
        }
      }

      // Triangles in leaf order, so a leaf walks a contiguous range and needs no index buffer.
      data.triangles.reserve(indices.size() * 3);
      data.normals.reserve(indices.size() * 3);
      for (uint index : indices)
      {
        const Triangle& tri = triangles[index];
        data.triangles.push_back(Vec4(tri.p0, BitsToFloat(tri.material)));
        data.triangles.push_back(Vec4(tri.p1 - tri.p0, 0.0f));
        data.triangles.push_back(Vec4(tri.p2 - tri.p0, 0.0f));
        data.normals.push_back(Vec4(tri.n0, 0.0f));
        data.normals.push_back(Vec4(tri.n1, 0.0f));
        data.normals.push_back(Vec4(tri.n2, 0.0f));
      }

      for (const SurfaceMaterial& material : scene.materials)
      {
        data.materials.push_back(Vec4(material.albedo, material.passesLight ? 1.0f : 0.0f));
        data.materials.push_back(Vec4(material.emissive, 0.0f));
      }
      if (data.materials.empty())
      {
        SurfaceMaterial fallback;
        data.materials.push_back(Vec4(fallback.albedo, 0.0f));
        data.materials.push_back(Vec4(fallback.emissive, 0.0f));
      }

      for (const SceneLight& light : scene.lights)
      {
        const float kind = light.kind == LightKind::Directional ? 0.0f : (light.kind == LightKind::Point ? 1.0f : 2.0f);
        const Vec3 direction =
            glm::length(light.direction) > 0.0f ? glm::normalize(light.direction) : Vec3(0.0f, -1.0f, 0.0f);
        data.lights.push_back(Vec4(light.position, kind));
        data.lights.push_back(Vec4(direction, light.radius));
        data.lights.push_back(Vec4(light.color * light.intensity, 0.0f));
        data.lights.push_back(Vec4(light.cosInner, light.cosOuter, 0.0f, 0.0f));
      }

      const SkyModel& sky = scene.sky;
      data.hdri           = &sky.hdri;
      data.nodeCount      = (uint) nodes.size();
      data.materialCount  = (uint) (data.materials.size() / 2);
      data.lightCount     = (uint) scene.lights.size();
      data.skyMode        = !sky.enabled ? 0 : (sky.hdri.empty() ? 1 : 2);
      data.skyTop         = sky.top;
      data.skyMiddle      = sky.middle;
      data.skyBottom      = sky.bottom;
      data.skyExponent    = sky.exponent;
      data.hdriSize       = IVec2(glm::max(sky.hdriWidth, 1), glm::max(sky.hdriHeight, 1));
      data.skyRotation    = sky.rotation;

      return m_device->Upload(data, error);
    }

    namespace
    {
      /**
       * Sizes the dispatches from the measured cost of one sample of one item. Both the items and
       * the samples of the next dispatch follow from that rate, and neither may more than double
       * from one dispatch to the next: a chunk that doubled while its samples doubled too made one
       * dispatch four times longer than the last, and an atlas or region heavier than the one before
       * pushed that past the two seconds after which Windows resets the GPU (TDR, "device lost").
       */
      struct DispatchSizer
      {
        double target   = 0.0;
        double rate     = 0.0;
        size_t chunk    = 0;
        int perPass     = 0;
        size_t capacity = 0;

        void Start(double targetSeconds, double knownRate, size_t itemCapacity)
        {
          target   = targetSeconds;
          rate     = knownRate;
          capacity = itemCapacity;
          chunk    = glm::min(InitialChunk, capacity);
          perPass  = SamplesPerPass;
          if (rate > 0.0)
          {
            chunk   = Items(capacity);
            perPass = Samples(chunk, MaxSamplesPerPass);
          }
        }

        /** Items a SamplesPerPass dispatch takes at the rate, at most `limit`. */
        size_t Items(size_t limit) const
        {
          const double items = target / (rate * (double) SamplesPerPass);
          const size_t most  = glm::max(glm::min(limit, capacity), (size_t) 1);
          const size_t least = glm::min(MinChunk, most);
          return glm::clamp((size_t) glm::min(items, (double) most), least, most);
        }

        /** Samples a dispatch over `count` items takes at the rate, at most `limit`. */
        int Samples(size_t count, int limit) const
        {
          const double samples = target / (rate * (double) count);
          return glm::clamp((int) glm::min(samples, (double) MaxSamplesPerPass), 1, limit);
        }

        /** Learns from a dispatch of `count` items and `samples` samples that took `seconds`. */
        void Measured(size_t count, int samples, double seconds)
        {
          if (seconds <= 0.0 || count == 0 || samples <= 0)
          {
            return;
          }
          rate    = seconds / ((double) count * (double) samples);
          perPass = Samples(count, glm::min(perPass * 2, MaxSamplesPerPass));
        }

        /** Items of the next chunk after a chunk of `count` items, and the samples that fit them. */
        void NextChunk(size_t count)
        {
          if (rate > 0.0)
          {
            chunk   = Items(count * 2);
            perPass = Samples(chunk, glm::min(perPass * 2, MaxSamplesPerPass));
          }
        }
      };
    } // namespace

    bool GpuPathTracer::Trace(const std::vector<GpuTexel>& texels,
                              const GpuTraceParams& params,
                              std::vector<Vec4>& out,
                              String& error)
    {
      if (m_device == nullptr)
      {
        error = "GPU tracer is not initialized.";
        return false;
      }

      GpuTraceDevice& device = *m_device;
      out.assign(texels.size(), Vec4(0.0f));
      if (texels.empty())
      {
        return true;
      }

      // Per dispatch buffers, sized once for the largest chunk the timing may grow to.
      const size_t capacity = glm::min(texels.size(), MaxChunk);

      GpuTraceSettings settings;
      settings.bounces           = params.bounces;
      settings.validityRays      = params.validityRays;
      settings.backfaceThreshold = params.backfaceThreshold;
      if (!device.Reserve(capacity, false, error) || !device.Begin(settings, error))
      {
        return false;
      }

      const int samples = glm::max(params.samples, 1);
      DispatchSizer sizer;
      sizer.Start(device.TargetDispatchSeconds(), m_texelRate, capacity);
      std::vector<Vec4> readback;

      for (size_t offset = 0; offset < texels.size();)
      {
        const size_t count = glm::min(sizer.chunk, texels.size() - offset);
        if (!device.WriteItems(texels.data() + offset, count, error))
        {
          return false;
        }

        // Validity first: it also clears the accumulator for this chunk.
        double seconds = 0.0;
        if (!device.Dispatch(GpuKernel::Validity, (uint) count, 0, 0, seconds, error))
        {
          return false;
        }
        m_stats.gpuSeconds += seconds;
        m_stats.longest     = glm::max(m_stats.longest, seconds);
        ++m_stats.dispatches;

        // The seeds follow the sample index, so how the samples are split over dispatches does not
        // change the result.
        for (int base = 0; base < samples;)
        {
          if (params.cancel != nullptr && params.cancel->load())
          {
            error = "Cancelled.";
            return false;
          }

          const int taken = glm::min(sizer.perPass, samples - base);
          if (!device.Dispatch(GpuKernel::Trace, (uint) count, (uint) base, (uint) taken, seconds, error))
          {
            return false;
          }
          m_stats.gpuSeconds += seconds;
          m_stats.longest     = glm::max(m_stats.longest, seconds);
          ++m_stats.dispatches;
          sizer.Measured(count, taken, seconds);
          base += taken;
        }

        readback.resize(count);
        if (!device.ReadAccum(readback.data(), count, error))
        {
          return false;
        }

        const float inverse = 1.0f / (float) samples;
        for (size_t i = 0; i < count; ++i)
        {
          const Vec4& value = readback[i];
          out[offset + i]   = value.w < 0.0f ? Vec4(0.0f) : Vec4(Vec3(value) * inverse, 1.0f);
        }

        offset += count;
        if (params.onProgress)
        {
          params.onProgress(offset);
        }
        sizer.NextChunk(count);
      }

      m_texelRate = sizer.rate;
      return true;
    }

    bool GpuPathTracer::TraceProbes(const std::vector<GpuTexel>& probes,
                                    const GpuTraceParams& params,
                                    uint coefficientCount,
                                    std::vector<float>& out,
                                    String& error)
    {
      if (m_device == nullptr)
      {
        error = "GPU tracer is not initialized.";
        return false;
      }

      GpuTraceDevice& device = *m_device;
      out.assign(probes.size() * GpuProbeShFloats, 0.0f);
      if (probes.empty())
      {
        return true;
      }

      const size_t capacity = glm::min(probes.size(), MaxChunk);

      GpuTraceSettings settings;
      settings.bounces           = params.bounces;
      settings.validityRays      = params.validityRays;
      settings.backfaceThreshold = params.backfaceThreshold;
      settings.coefficientCount  = glm::min(coefficientCount, GpuProbeShFloats / 3);
      if (!device.Reserve(capacity, true, error) || !device.Begin(settings, error))
      {
        return false;
      }

      const int samples = glm::max(params.samples, 1);
      DispatchSizer sizer;
      sizer.Start(device.TargetDispatchSeconds(), m_probeRate, capacity);

      for (size_t offset = 0; offset < probes.size();)
      {
        const size_t count = glm::min(sizer.chunk, probes.size() - offset);
        if (!device.WriteItems(probes.data() + offset, count, error))
        {
          return false;
        }

        // The seeds follow the sample index, not the dispatch, so how the samples are split over
        // dispatches does not change the result.
        for (int base = 0; base < samples;)
        {
          if (params.cancel != nullptr && params.cancel->load())
          {
            error = "Cancelled.";
            return false;
          }

          const int taken = glm::min(sizer.perPass, samples - base);

          // Sample base zero clears the accumulator, so the buffer needs no separate reset.
          double seconds  = 0.0;
          if (!device.Dispatch(GpuKernel::Probe, (uint) count, (uint) base, (uint) taken, seconds, error))
          {
            return false;
          }
          m_stats.gpuSeconds += seconds;
          m_stats.longest     = glm::max(m_stats.longest, seconds);
          ++m_stats.dispatches;
          sizer.Measured(count, taken, seconds);
          base += taken;
        }

        if (!device.ReadSh(out.data() + offset * GpuProbeShFloats, count, error))
        {
          return false;
        }

        offset += count;
        if (params.onProgress)
        {
          params.onProgress(offset);
        }
        sizer.NextChunk(count);
      }

      m_probeRate = sizer.rate;
      return true;
    }

    bool GpuPathTracer::EvaluatePlacement(const std::vector<GpuTexel>& probes,
                                          int rayCount,
                                          std::atomic<bool>* cancel,
                                          std::vector<float>& out,
                                          String& error)
    {
      if (m_device == nullptr)
      {
        error = "GPU tracer is not initialized.";
        return false;
      }

      GpuTraceDevice& device = *m_device;
      out.assign(probes.size() * GpuPlacementFloats, 0.0f);
      if (probes.empty())
      {
        return true;
      }

      const size_t capacity = glm::min(probes.size(), MaxChunk);

      GpuTraceSettings settings;
      settings.validityRays = glm::max(rayCount, 1);
      if (!device.Reserve(capacity, true, error) || !device.Begin(settings, error))
      {
        return false;
      }

      // One test is a single pass over the item, so it is measured as SamplesPerPass samples: the
      // sizer's item count then aims the whole dispatch at the target time.
      DispatchSizer sizer;
      sizer.Start(device.TargetDispatchSeconds(), m_placementRate, capacity);
      std::vector<float> rows;

      for (size_t offset = 0; offset < probes.size();)
      {
        if (cancel != nullptr && cancel->load())
        {
          error = "Cancelled.";
          return false;
        }

        const size_t count = glm::min(sizer.chunk, probes.size() - offset);
        double seconds     = 0.0;
        if (!device.WriteItems(probes.data() + offset, count, error) ||
            !device.Dispatch(GpuKernel::Probe, (uint) count, 0, 0, seconds, error))
        {
          return false;
        }
        m_stats.gpuSeconds += seconds;
        m_stats.longest     = glm::max(m_stats.longest, seconds);
        ++m_stats.dispatches;
        sizer.Measured(count, SamplesPerPass, seconds);

        rows.resize(count * GpuProbeShFloats);
        if (!device.ReadSh(rows.data(), count, error))
        {
          return false;
        }
        for (size_t i = 0; i < count; ++i)
        {
          std::copy_n(&rows[i * GpuProbeShFloats], GpuPlacementFloats, &out[(offset + i) * GpuPlacementFloats]);
        }

        offset += count;
        sizer.NextChunk(count);
      }

      m_placementRate = sizer.rate;
      return true;
    }

    void GpuPathTracer::Release()
    {
      m_device    = nullptr;
      m_texelRate     = 0.0;
      m_probeRate     = 0.0;
      m_placementRate = 0.0;
      m_stats     = GpuTraceStats();
    }

    ////////////////////////////////////////
    // SharedGpuTracer
    ////////////////////////////////////////

    SharedGpuTracer::SharedGpuTracer() {}

    SharedGpuTracer::~SharedGpuTracer()
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_tracer != nullptr && m_context != nullptr && m_context->MakeCurrent())
      {
        // A GL tracer frees its objects, which needs the context current.
        m_tracer = nullptr;
        m_context->ReleaseCurrent();
      }
      m_tracer = nullptr;
    }

    bool SharedGpuTracer::Start(GpuBakeContext* context, const BakeScene& scene, String& error)
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (context == nullptr || !context->MakeCurrent())
      {
        error = "the GPU context could not be made current";
        return false;
      }

      m_context = context;
      m_tracer  = std::make_unique<GpuPathTracer>();
      bool ok   = m_tracer->Init(*context, error) && m_tracer->Upload(scene, error);
      if (!ok)
      {
        m_tracer = nullptr;
      }
      else
      {
        m_deviceName = m_tracer->DeviceName();
      }

      m_context->ReleaseCurrent();
      return ok;
    }

    bool SharedGpuTracer::TraceProbes(const std::vector<GpuTexel>& probes,
                                      const GpuTraceParams& params,
                                      uint coefficientCount,
                                      std::vector<float>& out,
                                      String& error)
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_tracer == nullptr)
      {
        error = "GPU tracer is not started.";
        return false;
      }

      if (!m_context->MakeCurrent())
      {
        error = "the GPU context could not be made current";
        return false;
      }

      const bool ok = m_tracer->TraceProbes(probes, params, coefficientCount, out, error);
      m_context->ReleaseCurrent();
      return ok;
    }

    bool SharedGpuTracer::EvaluatePlacement(const std::vector<GpuTexel>& probes,
                                            int rayCount,
                                            std::atomic<bool>* cancel,
                                            std::vector<float>& out,
                                            String& error)
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_tracer == nullptr)
      {
        error = "GPU tracer is not started.";
        return false;
      }

      if (!m_context->MakeCurrent())
      {
        error = "the GPU context could not be made current";
        return false;
      }

      const bool ok = m_tracer->EvaluatePlacement(probes, rayCount, cancel, out, error);
      m_context->ReleaseCurrent();
      return ok;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
