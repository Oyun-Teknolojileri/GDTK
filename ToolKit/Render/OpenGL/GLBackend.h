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

    void SubmitPerDrawData(const void* data, size_t size) override;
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

    /**
     * Block formats this driver accepts, in preference order. Filled by InitBackend and only read
     * afterwards, so a loading thread can ask without touching the GL context.
     */
    std::vector<CompressedFormat> m_compressedFormats;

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

   private:
    /** Creates the per draw ring with the given size. Leaves the ring off when the driver refuses. */
    void CreatePerDrawRing(uint64 size);

    /** Unmaps and deletes the ring buffer and drops every fence. */
    void DestroyPerDrawRing();

    /** Marks the end of the frame's per draw data with a fence and retires the frames past the limit. */
    void FencePerDrawFrame();

    /** Reserves an aligned slot for one per draw block and returns its offset in the ring buffer. */
    uint64 AllocatePerDrawSlot(uint64 size);

    /**
     * Per draw uniform ring, used where the driver has buffer storage (desktop GL 4.4 or
     * ARB_buffer_storage). Every draw's PerDrawData block is copied into a buffer that stays mapped
     * and bound with glBindBufferRange, where the fallback orphans a 1 KB buffer with glBufferData on
     * every draw. Orphaning made the driver allocate fresh storage for each draw: on Mesa the ring took
     * about 19 ms a frame off the driver threads in a scene of 11k draws.
     *
     * Positions are counted in bytes written since the buffer was created, so a wrap needs no special
     * case: a slot may be reused once everything written a full ring earlier is no longer read.
     */
    struct PerDrawFrameFence
    {
      void* fence = nullptr; //!< GLsync of the commands that read the frame's blocks.
      uint64 end  = 0;       //!< Ring position right after the frame's last block.
    };

    uint m_perDrawRingBuffer      = 0;
    uint8* m_perDrawRingData      = nullptr; //!< Persistent, coherent mapping. Null when off.
    uint64 m_perDrawRingSize      = 0;
    uint64 m_perDrawRingLimit     = 256ull * 1024ull * 1024ull; //!< Largest size it grows to.
    uint64 m_perDrawRingAlignment = 1;
    uint64 m_perDrawRingHead      = 0;              //!< Position of the next block.
    uint64 m_perDrawRingFree      = 0;              //!< Blocks before this position are no longer read.
    std::vector<PerDrawFrameFence> m_perDrawFrames; //!< Oldest first.
  };

} // namespace ToolKit
