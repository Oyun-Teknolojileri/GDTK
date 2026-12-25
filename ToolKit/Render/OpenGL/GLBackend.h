/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "IGraphicsBackend.h"
#include "UniformBuffer.h"

namespace ToolKit
{

  class TK_API GLBackend : public IGraphicsBackend
  {
   public:
    GLBackend();
    ~GLBackend() override;

    void InitBackend(const BackendInitParams& params) override;
    void BeginFrame() override;
    void EndFrame() override;
    void Present() override;

    void StartPass(const PassDesc& desc) override;
    void FinishPass() override;

    void SetViewport(uint x, uint y, uint w, uint h) override;
    void SetScissor(uint x, uint y, uint w, uint h) override;

    void ClearBuffer(GraphicBitFields fields, const Vec4& color) override;
    void ClearColorBuffer(const Vec4& color) override;

    void BindPipeline(const GpuProgramPtr& program, const RenderState* state) override;

    void UploadPerDrawData(const void* data, size_t size) override;
    void BindPerDrawData(size_t offset, size_t size) override;
    size_t GetPerDrawDataAlignment() override;
    void BindTexture(ubyte slot, TexturePtr tex) override;
    void BindUniformBuffer(const String& name, UniformBuffer* ub) override;
    void BindUniformBuffer(UniformBuffer* ub, int slot) override;

    void Draw(const DrawDesc& desc) override;

    void ResolveFramebuffer(FramebufferPtr src, FramebufferPtr dst, const IntArray& attachments) override;
    void CopyFramebuffer(FramebufferPtr src, FramebufferPtr dst, GraphicBitFields fields) override;
    void BlitToScreen(FramebufferPtr src) override;

    void StartTimerQuery() override;
    void EndTimerQuery() override;
    void GetElapsedTime(float& cpu, float& gpu) override;

    // Mesh resource management
    void CreateMesh(Mesh* mesh) override;
    void DestroyMesh(Mesh* mesh) override;

    // UniformBuffer resource management
    void CreateUniformBuffer(UniformBuffer* ub, uint64 size) override;
    void DestroyUniformBuffer(UniformBuffer* ub) override;
    void UpdateUniformBuffer(UniformBuffer* ub, const void* data, uint64 size) override;

    // Shader resource management
    GpuResourceDataPtr CreateShader(Shader* shader, const String& source) override;
    void DestroyShader(GpuResourceData* shaderData) override;

    // GpuProgram resource management
    void CreateGpuProgram(GpuProgram* program, const struct ShaderResourceBinding* bindings, int bindingCount) override;
    void DestroyGpuProgram(GpuProgram* program) override;

    // Program binary cache. Only the Android build answers true; see GLProgramCache.h.
    bool SupportsProgramBinary() const override;
    bool LoadProgramBinary(GpuProgram* program, uint64 sourceHash) override;
    void SaveProgramBinary(GpuProgram* program, uint64 sourceHash) override;
    int GetUniformLocation(GpuProgram* program, const char* name) override;

    // Texture resource management
    void CreateTexture(Texture* tex) override;
    void DestroyTexture(Texture* tex) override;
    void ApplyTextureSettings(Texture* tex) override;
    void GenerateMipmaps(Texture* tex) override;

    const std::vector<CompressedFormat>& GetSupportedCompressedFormats() const override;
    void UpdateTextureRegion(Texture* tex, const void* data) override;
    void SetTextureMaxMipLevel(Texture* tex, int maxLevel) override;
    void AllocateCubemapMipStorage(Texture* tex) override;
    void CopyCubemapFaceFromFramebuffer(Texture* cubemap,
                                        int face,
                                        int mip,
                                        int width,
                                        int height,
                                        Framebuffer* readFb,
                                        Framebuffer* writeFb) override;

    // Framebuffer resource management
    void CreateFramebuffer(Framebuffer* fb) override;
    void DestroyFramebuffer(Framebuffer* fb) override;
    void AttachColorTarget(Framebuffer* fb, RenderTargetPtr rt, int attachment, int mip, int layer, int face) override;
    void DetachColorTarget(Framebuffer* fb, int attachment) override;
    void AttachDepthTarget(Framebuffer* fb, DepthTexturePtr dt) override;
    void DetachDepthTarget(Framebuffer* fb) override;

    // Cache management (Internal use by RHI)
    void BindFramebuffer(uint target, uint id);
    void BindTextureDirect(uint target, uint id, uint slot);
    void BindVAO(uint vao);

    void InvalidateFboCache(uint id);

    // Phase 7a: Custom uniforms and renderer utility
    void SetUniform4f(int location, const Vec4& value) override;
    String GetBackendRendererString() override;
    int GetMaxArrayTextureLayers() override;
    int GetMaxTextureUnits() override;
    int GetMaxFragmentSamplers() override;
    int GetMaxTextureSize() override;
    void SetSrgbAutoEncoding(bool enable) override;
    void Finish() override;
    void SetDefaultClearColor(const Vec4& color) override;
    bool ValidateBackbufferSrgbEncoding() override;
    void EnableScissorTest(bool enable) override;
    void ReadPixels(int x, int y, int w, int h, GraphicTypes format, GraphicTypes type, void* data) override;
    void ReadPixels(Framebuffer* target,
                    int x,
                    int y,
                    int w,
                    int h,
                    GraphicTypes format,
                    GraphicTypes type,
                    void* data) override;

    bool SupportsAsyncReadPixels() const override;
    void* BeginReadPixels(int x, int y, int w, int h, GraphicTypes format, GraphicTypes type) override;
    bool EndReadPixels(void* handle, void* data) override;
    void BlitDepth(Framebuffer* src, Framebuffer* dst) override;

    bool UsesMultisampledRenderToTexture() const override;
    void UpdateTextureSubRegion(Texture* tex, int x, int y, int w, int h, const void* data) override;
    void PushDebugGroup(StringView name) override;
    bool SetGpuScopeTiming(bool enable) override;
    void ResolveGpuScopes() override;
    void PopDebugGroup() override;
    void SetDebugLabel(Texture* tex) override;
    void SetDebugLabel(Framebuffer* fb) override;
    bool SupportsFloatTextureLinearFilter() override;
    bool IsDepthClampSupported() override;
    void* GetNativeTextureHandle(Texture* tex) override;

   private:
    void StoreFboBindings();
    void RestoreFboBindings();
    void SetDrawBuffers(Framebuffer* fb);
    void CheckFramebufferComplete(Framebuffer* fb);

    /** Queries the driver once, at context creation, for the block formats it can upload. */
    void ProbeCompressedTextureFormats();

    /** Deletes every per draw uniform buffer of every frame set. */
    void DestroyPerDrawBuffers();

    /**
     * Block formats this driver accepts, in preference order. Filled by InitBackend and only read
     * afterwards, so a loading thread can ask without touching the GL context.
     */
    std::vector<CompressedFormat> m_compressedFormats;

    /**
     * Uniform buffers of the per draw blocks. The blocks of a draw list go up with one glBufferSubData, and each draw
     * binds its range of the buffer. An upload for every draw enters the kernel every time on a Mali driver, which was
     * a fifth of the render thread's time in a scene of 550 draws. Mapping a range for every draw is worse on PowerVR.
     *
     * Each list of a frame takes the next buffer of the frame's set, so a buffer is written only after the gpu has had
     * PerDrawBufferSets - 1 frames to finish reading it. Each set is fenced when its frame ends and BeginFrame waits
     * for that fence before the set is written again. Without it a cpu running more than PerDrawBufferSets frames ahead
     * (nothing presents, or the gpu is idle) writes buffers the gpu still reads, and the driver copies the upload aside
     * instead of writing it.
     *
     * The buffers come in sizes that double, one pool for each, so a list of a single draw does not take the room of a
     * long one. The pools grow to the most lists a frame has made and are reused from then on.
     */
    static constexpr int PerDrawBufferSets     = 3;
    static constexpr size_t MinPerDrawPoolSize = 4096; //!< Buffer size of the first pool, in bytes.

    struct PerDrawPool
    {
      std::vector<uint> buffers[PerDrawBufferSets];
      size_t next = 0; //!< Buffer of the current set that the next list takes.
    };

    std::vector<PerDrawPool> m_perDrawPools;      //!< Buffers of pool i have MinPerDrawPoolSize << i bytes.
    uint m_perDrawBuffer                     = 0; //!< Buffer of the last upload.
    int m_perDrawAlignment                   = 0; //!< Offset alignment of the device, 0 until it is asked for.
    void* m_perDrawFences[PerDrawBufferSets] = {};
    int m_perDrawSet                         = 0;

    RenderState m_lastAppliedState;
    bool m_firstBind = true;
    PassDesc m_activePassDesc;

    // Program cache - avoids glUseProgram no-ops and glGetIntegerv(GL_CURRENT_PROGRAM) roundtrips.
    uint m_currentProgramId      = 0;
    GpuProgram* m_currentProgram = nullptr;

    // Framebuffer cache
    uint m_currentReadFboId      = (uint) -1;
    uint m_currentDrawFboId      = (uint) -1;
    IntArray m_storedReadFboStack;
    IntArray m_storedDrawFboStack;

    // Texture unit budget
    /** Bindable texture units (combined range), queried once at first use. -1 means "not asked yet". */
    int m_maxTextureUnits     = -1;

    /** Samplers one fragment shader may declare, queried once at first use. -1 means "not asked yet". */
    int m_maxFragmentSamplers = -1;

    /** Largest 2D texture dimension, queried once at first use. -1 means "not asked yet". */
    int m_maxTextureSize = -1;

    /** One shot, so a program over the unit budget names itself once instead of every draw. */
    bool m_loggedTextureUnitOverflow = false;

    // VAO cache
    uint m_currentVAO        = (uint) -1;

    // Timer query
    uint m_gpuTimerQuery     = 0;
    float m_cpuTime          = 1.0f;
    float m_gpuTime          = 1.0f;
    /** One debug group's timestamp pair, waiting for the gpu to answer. */
    struct GpuScopeRecord
    {
      String name;
      uint beginQuery = 0;
      uint endQuery   = 0;
      uint frame      = 0;
      /** Opened inside another timed scope, so its time is already part of the outer one. */
      bool nested     = false;
    };

    /** Pairs recorded this frame, and pairs from earlier frames still waiting to be read back. */
    std::vector<GpuScopeRecord> m_scopeInFlight;
    std::vector<GpuScopeRecord> m_scopeRecorded;
    struct OpenGpuScope
    {
      uint beginQuery = 0;
    };
    std::vector<OpenGpuScope> m_scopeOpen;
    std::vector<uint> m_scopeQueryPool;
    bool m_scopeTiming = false;

    /** Frames since the timing was enabled, so a scope whose answer never comes can be retired. */
    uint m_scopeFrame = 0;

    bool m_timerQueryActive  = false;
    bool m_timerQueryWaiting = false;

    /**
     * How deep the render path is nested in StartTimerQuery / EndTimerQuery. A frame opens the timer
     * more than once - the game renderer wraps the scene path, which opens its own - and only the
     * outermost pair may measure, or each inner pair overwrites the cpu time the outer one started
     * with.
     */
    uint m_timerQueryDepth   = 0;

    /** Frames spent waiting for a result that never arrives, to give up instead of stalling forever. */
    uint m_timerQueryWaited  = 0;
  };

} // namespace ToolKit
