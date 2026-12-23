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

    /** Deletes every per draw uniform buffer of every frame set. */
    void DestroyPerDrawBuffers();

    /**
     * Writes a per draw block into the current set's ring and binds it, see PerDrawRing.
     * @param data The block.
     * @param size Bytes of the block the draw reads.
     * @param blockSize Bytes the binding has to span, the largest block of the programs that may read it.
     * @return False when the driver did not take the write. Nothing is bound then.
     */
    bool WriteToPerDrawRing(const void* data, size_t size, size_t blockSize);

    /**
     * Block formats this driver accepts, in preference order. Filled by InitBackend and only read
     * afterwards, so a loading thread can ask without touching the GL context.
     */
    std::vector<CompressedFormat> m_compressedFormats;

    /**
     * Per draw uniform blocks. Each draw of a frame takes the next buffer of the frame's set, so a
     * buffer is written only after the gpu has had PerDrawBufferSets - 1 frames to finish reading it,
     * and the upload is a plain glBufferSubData into an idle buffer. Orphaning one shared buffer with
     * glBufferData made the driver allocate fresh storage on every draw. The sets grow to the most
     * draws a frame has made and are reused from then on.
     *
     * Each set is fenced when its frame ends and BeginFrame waits for that fence before the set is
     * written again. Without it a cpu running more than PerDrawBufferSets frames ahead (nothing
     * presents, or the gpu is idle) writes buffers the gpu still reads, and the driver copies the
     * upload aside instead of writing it.
     *
     * There are two sizes. PerDrawUboLayout is all most draws read; a depth only program uploads its
     * geometry head alone, a shadow map draw the head and the matrices of its instances, and the rest of
     * the buffer keeps whatever an earlier draw wrote, which the draw never reads. An instanced draw of a
     * shading program has its matrices behind the whole layout. Few draws of a frame are of that kind, so
     * they have a pool of their own instead of making every buffer larger.
     */
    static constexpr int PerDrawBufferSets = 3;

    struct PerDrawPool
    {
      std::vector<uint> buffers[PerDrawBufferSets];
      size_t next = 0; //!< Buffer of the current set that the next draw takes.
    };

    PerDrawPool m_perDrawPool;
    PerDrawPool m_perDrawInstancePool; //!< For blocks larger than PerDrawUboLayout.

    /**
     * OpenGL ES takes the blocks from here instead of the pools: one after the other in large buffers, written
     * through an unsynchronized map. The fences above already keep a set apart from the gpu, and a Mali driver spends
     * a system call on every glBufferSubData, 7 ms of the main thread for the 510 draws of the city scene on the
     * reference phone. WebGL 2 cannot map a buffer, and on the desktop a map makes a threaded driver wait for itself,
     * so both stay with the pools.
     */
    struct PerDrawRing
    {
      std::vector<uint> buffers; //!< Each PerDrawRingSize bytes. Grows to what a frame has needed.
      size_t buffer = 0;         //!< Index of the buffer the next draw writes to.
      size_t offset = 0;         //!< Where in that buffer.
    };

    /** The Mali driver of the reference phone maps a buffer of 1 MB slower, a third of the gain is lost with it. */
    static constexpr size_t PerDrawRingSize = 4 * 1024 * 1024;

    PerDrawRing m_perDrawRings[PerDrawBufferSets];
    int m_uniformOffsetAlignment             = 0;     //!< GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, 0 until it is asked for.
    bool m_perDrawRingUsed                   = false; //!< This frame wrote to its ring, so it needs a fence.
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
