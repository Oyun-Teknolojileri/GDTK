/*
 /*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "RenderState.h"
#include "Types.h"

#include <memory>
#include <vector>

namespace ToolKit
{
  class UniformBuffer;
  class Mesh;
} // namespace ToolKit

namespace ToolKit
{

  /** Base class for backend-specific GPU resource data. */
  struct GpuResourceData
  {
    virtual ~GpuResourceData() = default;
  };

  using GpuResourceDataPtr = std::shared_ptr<GpuResourceData>;

  /** Single UBO or texture sampler binding entry passed to CreateGpuProgram.
   *  Vulkan backend may extend this with a 'set' field later. */
  struct ShaderResourceBinding
  {
    enum class Type
    {
      UniformBuffer,
      Texture
    } type = Type::UniformBuffer;
    const char* name;                //!< Shader-side uniform block name or sampler name.
    int slot;                        //!< Binding slot / texture unit.
    UniformBuffer* buffer = nullptr; //!< Valid only for UniformBuffer.
  };

  struct PassDesc
  {
    FramebufferPtr target;
    GraphicBitFields clearBits   = GraphicBitFields::None;
    GraphicBitFields discardBits = GraphicBitFields::None;
    Vec4 clearColor              = Vec4(0.0f);
    bool loadColor               = false;
    bool loadDepth               = false;
  };

  struct DrawDesc
  {
    const Mesh* mesh          = nullptr;
    VertexLayout vertexLayout = VertexLayout::Mesh;
    bool indexed              = true;
    uint elementCount         = 0;
    uint instanceCount        = 1;
    DrawType type             = DrawType::Triangle;
  };

  class TK_API IGraphicsBackend
  {
   public:
    virtual ~IGraphicsBackend() = default;

    struct BackendInitParams
    {
      void* getProcAddress = nullptr; //!< GL: SDL_GL_GetProcAddress. VK: unused.
      void* windowHandle   = nullptr; //!< VK: SDL_Window* (opaque, used by swapchain for extent queries). GL: unused.
      GpuErrorCallback errorCallback;

      //!< VK: instance-level extension names the platform requires (VK_KHR_surface + platform surface ext).
      //!< Filled by the editor via SDL_Vulkan_GetInstanceExtensions so ToolKit stays SDL-free.
      std::vector<const char*> vkInstanceExtensions;

      //!< VK: given a VkInstance (as void*), returns the platform VkSurfaceKHR (as uint64_t). 0 on failure.
      //!< Implemented in the editor via SDL_Vulkan_CreateSurface.
      std::function<uint64(void*)> vkCreateSurface;
    };

    virtual void InitBackend(const BackendInitParams& params)                                               = 0;

    virtual void BeginFrame()                                                                               = 0;
    virtual void EndFrame()                                                                                 = 0;
    virtual void Present()                                                                                  = 0;

    virtual void StartPass(const PassDesc& desc)                                                            = 0;
    virtual void FinishPass()                                                                               = 0;

    virtual void SetViewport(uint x, uint y, uint w, uint h)                                                = 0;
    /** Scissor rectangle in window coordinates, origin at the bottom left of the current target (GL convention). */
    virtual void SetScissor(uint x, uint y, uint w, uint h)                                                 = 0;

    virtual void ClearBuffer(GraphicBitFields fields, const Vec4& color)                                    = 0;
    virtual void ClearColorBuffer(const Vec4& color)                                                        = 0;

    virtual void BindPipeline(const GpuProgramPtr& program, const RenderState* state)                       = 0;

    /**
     * Takes the per draw blocks of all draws of a list at once. BindPerDrawData then picks the block of each draw.
     * Every block starts at a multiple of GetPerDrawDataAlignment. The data must stay valid until the last draw of the
     * list is made.
     */
    virtual void UploadPerDrawData(const void* data, size_t size)                                           = 0;
    /** Selects the block of the next draw in the last upload. Comes after BindPipeline, which names the program. */
    virtual void BindPerDrawData(size_t offset, size_t size)                                                = 0;
    /** Bytes the offset of a per draw block has to be a multiple of. */
    virtual size_t GetPerDrawDataAlignment()                                                                = 0;
    virtual void BindTexture(ubyte slot, TexturePtr tex)                                                    = 0;
    virtual void BindUniformBuffer(const String& name, UniformBuffer* ub)                                   = 0;
    /** Slot-based UBO bind, used by PassRequirements::customUbos. The pre-existing
     *  name-based overload stays for callers that know the block name. */
    virtual void BindUniformBuffer(UniformBuffer* ub, int slot)                                             = 0;

    virtual void Draw(const DrawDesc& desc)                                                                 = 0;

    virtual void ResolveFramebuffer(FramebufferPtr src, FramebufferPtr dst, const IntArray& attachments)    = 0;
    virtual void CopyFramebuffer(FramebufferPtr src, FramebufferPtr dst, GraphicBitFields fields)           = 0;
    virtual void BlitToScreen(FramebufferPtr src)                                                           = 0;
    virtual void StartTimerQuery()                                                                          = 0;
    virtual void EndTimerQuery()                                                                            = 0;
    virtual void GetElapsedTime(float& cpu, float& gpu)                                                     = 0;

    virtual void CreateTexture(Texture* tex)                                                                = 0;
    virtual void DestroyTexture(Texture* tex)                                                               = 0;
    virtual void ApplyTextureSettings(Texture* tex)                                                         = 0;
    virtual void GenerateMipmaps(Texture* tex)                                                              = 0;

    /**
     * The block compressed formats this backend can upload, in preference order.
     *
     * The default is empty, and that means "no compressed textures here": the KTX2 loader then
     * transcodes to RGBA8 and the ordinary CreateTexture path uploads it. The null backend and the
     * Vulkan backend (which has no compressed upload yet) rely on that default, and it is what makes
     * compressed assets safe on a device or a build that cannot take them.
     *
     * The answer is cached when the backend starts, so it is safe to call from a loading thread and
     * it never touches the GPU.
     */
    virtual const std::vector<CompressedFormat>& GetSupportedCompressedFormats() const
    {
      static const std::vector<CompressedFormat> none;
      return none;
    }
    virtual void UpdateTextureRegion(Texture* tex, const void* data)                                        = 0;
    virtual void SetTextureMaxMipLevel(Texture* tex, int maxLevel)                                          = 0;
    virtual void AllocateCubemapMipStorage(Texture* tex)                                                    = 0;
    virtual void CopyCubemapFaceFromFramebuffer(Texture* cubemap,
                                                int face,
                                                int mip,
                                                int width,
                                                int height,
                                                Framebuffer* readFb,
                                                Framebuffer* writeFb)                                       = 0;

    virtual void CreateMesh(Mesh* mesh)                                                                     = 0;
    virtual void DestroyMesh(Mesh* mesh)                                                                    = 0;

    virtual void CreateUniformBuffer(UniformBuffer* ub, uint64 size)                                        = 0;
    virtual void DestroyUniformBuffer(UniformBuffer* ub)                                                    = 0;
    virtual void UpdateUniformBuffer(UniformBuffer* ub, const void* data, uint64 size)                      = 0;

    virtual GpuResourceDataPtr CreateShader(Shader* shader, const String& source)                           = 0;
    virtual void DestroyShader(GpuResourceData* shaderData)                                                 = 0;

    virtual void CreateGpuProgram(GpuProgram* program,
                                  const struct ShaderResourceBinding* bindings,
                                  int bindingCount)                                                         = 0;
    virtual void DestroyGpuProgram(GpuProgram* program)                                                     = 0;
    /**
     * States whether the backend can persist a linked program and restore it on a later start.
     * Only the Android GL backend answers true: compiling the engine's programs is the slowest part
     * of a device start, while the desktop boot is not dominated by it and WebGL has no program
     * binaries at all.
     */
    virtual bool SupportsProgramBinary() const { return false; }

    /**
     * Tries to build the program from a cached binary, before any shader is compiled.
     * @param program carries the shaders, whose sources identify the cache entry.
     * @return True when the program is usable, in which case CreateGpuProgram only applies the
     * program state (sampler slots, uniform block bindings) and skips the compile and the link.
     */
    virtual bool LoadProgramBinary(GpuProgram* program, uint64 sourceHash)
    {
      (void) program;
      (void) sourceHash;
      return false;
    }

    /** Stores a freshly linked program so the next start can load it. No-op when unsupported. */
    virtual void SaveProgramBinary(GpuProgram* program, uint64 sourceHash)
    {
      (void) program;
      (void) sourceHash;
    }
    virtual int GetUniformLocation(GpuProgram* program, const char* name)                                   = 0;

    virtual void CreateFramebuffer(Framebuffer* fb)                                                         = 0;
    virtual void DestroyFramebuffer(Framebuffer* fb)                                                        = 0;
    virtual void AttachColorTarget(Framebuffer* fb,
                                   RenderTargetPtr rt,
                                   int attachment,
                                   int mip,
                                   int layer,
                                   int face)                                                                = 0;
    virtual void DetachColorTarget(Framebuffer* fb, int attachment)                                         = 0;
    virtual void AttachDepthTarget(Framebuffer* fb, DepthTexturePtr dt)                                     = 0;
    virtual void DetachDepthTarget(Framebuffer* fb)                                                         = 0;

    virtual void SetUniform4f(int location, const Vec4& value)                                              = 0;

    virtual String GetBackendRendererString()                                                               = 0;

    virtual int GetMaxArrayTextureLayers()                                                                  = 0;

    /**
     * Texture units a bind can address: the range of unit numbers, not how many one shader samples.
     *
     * On GL this is GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS (at least 32 on GL ES 3.0 / WebGL 2). The
     * renderer drops every bind at or above it, because glActiveTexture past the range is an error
     * that leaves the previous unit selected and silently moves the next bind onto it. It is not the
     * per stage sampler count (GetMaxFragmentSamplers): a fragment shader on a 16 sampler device may
     * read units 16 and 17 as long as it declares at most 16 samplers, which the forward shader does.
     */
    virtual int GetMaxTextureUnits()                                                                        = 0;

    /**
     * Samplers one fragment shader may declare (GL_MAX_TEXTURE_IMAGE_UNITS on GL, 16 on many GL ES and
     * WebGL devices). A program over it fails to link; the renderer logs it at startup so the budget
     * of the target can be read on the device.
     */
    virtual int GetMaxFragmentSamplers()                                                                    = 0;

    /** Largest width or height a 2D texture (or a 2D array layer) may have on this device. */
    virtual int GetMaxTextureSize()                                                                         = 0;

    virtual void SetSrgbAutoEncoding(bool enable)                                                           = 0;

    virtual void Finish()                                                                                   = 0;

    virtual void SetDefaultClearColor(const Vec4& color)                                                    = 0;

    virtual bool ValidateBackbufferSrgbEncoding()                                                           = 0;

    /** Turns the scissor test on or off. Off means the whole current target is drawn. */
    virtual void EnableScissorTest(bool enable)                                                             = 0;

    virtual void ReadPixels(int x, int y, int w, int h, GraphicTypes format, GraphicTypes type, void* data) = 0;

    /**
     * Reads pixels from a framebuffer that is not the active pass's target.
     *
     * A read on a later frame has no pass to take its target from: the depth grid's is a render target the path
     * owns, so the framebuffer travels with the request rather than being looked up from the pass state. The
     * pixels land in @p data before the call returns, i.e. this is the blocking form and the caller is
     * responsible for calling it at a point where the wait is short.
     */
    virtual void ReadPixels(Framebuffer* target,
                            int x,
                            int y,
                            int w,
                            int h,
                            GraphicTypes format,
                            GraphicTypes type,
                            void* data)                                            = 0;

    /**
     * Whether BeginReadPixels can hand pixels back a frame later without blocking.
     *
     * A backend that answers false is not broken: it simply has no way to collect the pixels on the GPU and hand
     * them over afterwards, so a caller that wants the pixels on a later frame does the blocking read with ReadPixels
     * at that point instead. Asking first is what keeps that decision in one place - otherwise every caller has
     * to know which platform it is on, and a backend whose asynchronous form silently returns null turns the
     * feature off without anything saying so.
     */
    virtual bool SupportsAsyncReadPixels() const                                         = 0;

    /**
     * Starts a read of the active pass's target that does not stop the caller, and returns a handle to poll.
     *
     * The pixels go into a buffer the backend owns rather than into client memory, so the call returns while
     * the transfer is still in flight. A blocking read costs whatever the GPU still had queued when it was
     * issued - the whole frame, when the read sits at the end of one - and a caller that only needs the data a
     * frame later (the depth grid, which compares it against the camera the frame was drawn with) has no reason
     * to pay that. A backend that answers false to SupportsAsyncReadPixels may do the read here and hand the
     * pixels over on the first poll; callers must not be able to tell the difference, only the cost.
     *
     * @param x,y,w,h is the rectangle to read, in the target's pixels.
     * @param format,type are the pixel layout, as in ReadPixels.
     * @return An opaque handle for EndReadPixels, or null when the read could not be started - in which case
     * nothing was read and the caller must not treat the destination as filled.
     */
    virtual void* BeginReadPixels(int x, int y, int w, int h, GraphicTypes format, GraphicTypes type) = 0;

    /**
     * Polls a read started with BeginReadPixels.
     * @param handle is the handle BeginReadPixels returned.
     * @param data receives the pixels once they have arrived. Pass null to discard the read.
     * @return True when the pixels were copied and the handle released, false while the transfer is still in
     * flight - in which case the handle stays valid and the caller polls again on a later frame.
     */
    virtual bool EndReadPixels(void* handle, void* data) = 0;

    /**
     * Copies the depth attachment of @p src into @p dst, scaled to the destination's size. This is how a
     * frame's depth is brought down to a small target that can be read back. A backend that cannot do it
     * leaves @p dst untouched, so a caller has to treat an empty destination as "no depth available".
     */
    virtual void BlitDepth(Framebuffer* src, Framebuffer* dst) {}

    /**
     * True when multisampled colour targets are plain textures the driver multisamples in tile memory,
     * resolved implicitly on writeback. A resolve then copies the image with a draw, because a blit from
     * such a target reads nothing back.
     */
    virtual bool UsesMultisampledRenderToTexture() const { return false; }

    virtual void UpdateTextureSubRegion(Texture* tex, int x, int y, int w, int h, const void* data)         = 0;

    virtual void PushDebugGroup(StringView name)                                                            = 0;

    /**
     * Per pass gpu timing. When enabled every PushDebugGroup / PopDebugGroup pair also brackets a
     * pair of timestamp queries, and ResolveGpuScopes() reports the elapsed time of the pairs that
     * have answered into Stats, keyed by the group name. Backends without timestamp queries answer
     * false and do nothing.
     */
    virtual bool SetGpuScopeTiming(bool)                                                                    { return false; }

    /** Reads the timestamps that became available and reports them; call once a frame. */
    virtual void ResolveGpuScopes()                                                                         {}
    virtual void PopDebugGroup()                                                                            = 0;

    /**
     * Tags a GPU resource with its client-side m_label so it shows up named in graphics debuggers
     * (RenderDoc, Nsight, PIX). Each backend inspects its own native handle:
     *   - GL:     glObjectLabel on textureId / fboId (KHR_debug, core in 4.3 / GLES 3.2).
     *   - Vulkan: vkSetDebugUtilsObjectNameEXT on VkImage / VkFramebuffer.
     * No-op when the label is empty, the native handle is 0, or the debug extension is unavailable.
     * Safe to call multiple times; the latest label wins.
     */
    virtual void SetDebugLabel(Texture* tex)                                                                = 0;
    virtual void SetDebugLabel(Framebuffer* fb)                                                             = 0;

    virtual bool SupportsFloatTextureLinearFilter()                                                         = 0;

    /** Whether the pipeline's rasterizer can clamp depth instead of clipping (used by ortho
     *  directional shadow passes to avoid the pancake hack). GL: GL_EXT_depth_clamp extension.
     *  VK: VkPhysicalDeviceFeatures::depthClamp (also requested at device-create time). */
    virtual bool IsDepthClampSupported()                                                                    = 0;

    virtual void* GetNativeTextureHandle(Texture* tex)                                                      = 0;
  };

} // namespace ToolKit
