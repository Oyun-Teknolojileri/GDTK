/*
 /*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "GLBackend.h"

#include "EngineSettings.h"
#include "Framebuffer.h"
#include "GLProgramCache.h"
#include "GlErrorReporter.h"
#include "GpuProgram.h"
#include "Mesh.h"
#include "RHI.h"
#include "Renderer.h"
#include "TKOpenGL.h"
#include "Texture.h"
#include "ToolKit.h"
#include "UniformBuffer.h"
#include "Util.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "DebugNew.h"

#ifdef TK_WEB
// Emscripten's GLES headers do not declare glGetBufferSubData, although the WebGL 2 binding exists
// (emscripten's src/lib/libwebgl2.js), so the readback path declares the entry point it uses. The
// signature is the GLES 3.0 one.
extern "C" void glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, void* data);
#endif

namespace ToolKit
{

  // -----------------------------------------------------------------------
  // GL enum mapping tables
  // -----------------------------------------------------------------------

  static GLenum ToGLGraphicType(GraphicTypes t)
  {
    // clang-format off
    static constexpr GLenum table[] =
    {
      GL_VERTEX_SHADER,           // VertexShader
      GL_FRAGMENT_SHADER,         // FragmentShader
      GL_REPEAT,                  // UVRepeat
      GL_CLAMP_TO_EDGE,           // UVClampToEdge
      0x812D,                     // UVClampToBorder (GL_CLAMP_TO_BORDER)
      GL_NEAREST,                 // SampleNearest
      GL_LINEAR,                  // SampleLinear
      GL_NEAREST_MIPMAP_NEAREST,  // SampleNearestMipmapNearest
      GL_LINEAR_MIPMAP_LINEAR,    // SampleLinearMipmapLinear
      GL_LINEAR_MIPMAP_NEAREST,   // SampleLinearMipmapNearest
      GL_RED,                     // FormatRed
      GL_R8,                      // FormatR8
      GL_RG,                      // FormatRG
      GL_RG8,                     // FormatRG8
      GL_RGB,                     // FormatRGB
      GL_RGB8,                    // FormatRGB8
      GL_RGBA8,                   // FormatRGBA8
      GL_RGBA,                    // FormatRGBA
      GL_R16F,                    // FormatR16F
      GL_R32F,                    // FormatR32F
      GL_RG16F,                   // FormatRG16F
      GL_RG32F,                   // FormatRG32F
      GL_RGB16F,                  // FormatRGB16F
      GL_RGBA16F,                 // FormatRGBA16F
      GL_RGB32F,                  // FormatRGB32F
      GL_RGBA32F,                 // FormatRGBA32F
      0x8F98,                     // FormatR16SNorm (GL_R16_SNORM)
      GL_SRGB8_ALPHA8,            // FormatSRGB8_A8
      GL_DEPTH_COMPONENT24,       // FormatDepth24
      GL_DEPTH24_STENCIL8,        // FormatDepth24Stencil8
      GL_COLOR_ATTACHMENT0,       // ColorAttachment0
      GL_DEPTH_ATTACHMENT,        // DepthAttachment
      GL_FLOAT,                   // TypeFloat
      GL_UNSIGNED_BYTE,           // TypeUnsignedByte
      GL_HALF_FLOAT,              // TypeHalfFloat
      GL_TEXTURE_2D,              // Target2D
      GL_TEXTURE_CUBE_MAP,        // TargetCubeMap
      GL_TEXTURE_2D_ARRAY,        // Target2DArray
      GL_TEXTURE_3D,              // Target3D
      GL_RGBA32UI,                // FormatRGBA32UI
      GL_RGBA_INTEGER,            // FormatRGBAInteger
      GL_UNSIGNED_INT             // TypeUnsignedInt
    };
    // clang-format on
    return table[(int) t];
  }

  /**
   * The GL internal format a block compressed upload uses.
   *
   * The sRGB variant is chosen from the texture's settings, not from the container: the engine
   * decides sRGB-ness per use (Material::MakeSureItsDataTexture flips normal and metallic-roughness
   * maps to a linear format), so the same block data has to be uploadable either way.
   */
  static GLenum ToGLCompressedFormat(CompressedFormat format, bool srgb)
  {
    switch (format)
    {
      case CompressedFormat::BC1:
        return srgb ? GL_COMPRESSED_SRGB_S3TC_DXT1_EXT : GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
      case CompressedFormat::BC3:
        return srgb ? GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
      case CompressedFormat::BC7:
        return srgb ? GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM : GL_COMPRESSED_RGBA_BPTC_UNORM;
      case CompressedFormat::ETC2_RGB:
        return srgb ? GL_COMPRESSED_SRGB8_ETC2 : GL_COMPRESSED_RGB8_ETC2;
      case CompressedFormat::ETC2_RGBA:
        return srgb ? GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC : GL_COMPRESSED_RGBA8_ETC2_EAC;
      case CompressedFormat::ASTC_4x4:
        return srgb ? GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR : GL_COMPRESSED_RGBA_ASTC_4x4_KHR;
      default:
        // BC5 is a two channel normal map target and is not reachable through the texture loader
        // yet; there is no general purpose fallback, so the caller must not ask.
        assert(false && "No GL format for this compressed format.");
        return GL_COMPRESSED_RGBA_BPTC_UNORM;
    }
  }

  static GLbitfield ToGLBitfield(GraphicBitFields f)
  {
    GLbitfield bits = 0;
    if ((int) f & (int) GraphicBitFields::ColorBits)
      bits |= GL_COLOR_BUFFER_BIT;
    if ((int) f & (int) GraphicBitFields::DepthBits)
      bits |= GL_DEPTH_BUFFER_BIT;
    if ((int) f & (int) GraphicBitFields::StencilBits)
      bits |= GL_STENCIL_BUFFER_BIT;
    return bits;
  }

  static GLenum ToGLCompareFunc(CompareFunctions f)
  {
    static constexpr GLenum table[] =
        {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    return table[(int) f];
  }

  static GLenum ToGLDrawType(DrawType t)
  {
    static constexpr GLenum table[] = {GL_POINTS, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES};
    return table[(int) t];
  }

  // GL-specific GPU resource data structs.
  // These are allocated by GLBackend and stored in resource m_gpuData.

  struct GLTextureData : GpuResourceData
  {
    GLuint textureId       = 0;
    bool isRenderbuffer    = false;

    /**
     * Sample count this texture asks for when it is attached, through
     * GL_EXT_multisampled_render_to_texture. Zero means the plain attachment path.
     */
    int multisampleSamples = 0;
  };

  struct GLFramebufferData : GpuResourceData
  {
    GLuint fboId = 0;
  };

  struct GLMeshData : GpuResourceData
  {
    GLuint vaoId       = 0;
    GLuint vboVertexId = 0;
    GLuint vboIndexId  = 0;

    /**
     * The same vertex buffer with only the position attribute enabled, for programs that read nothing
     * else (shadow depth, see GLProgramData::positionOnly). The buffer stores the positions as one
     * packed block ahead of the other attributes, so this layout fetches 12 bytes a vertex instead of a
     * whole interleaved vertex. 0 for a skinned mesh, which keeps the interleaved layout.
     */
    GLuint vaoPositionId = 0;

    /**
     * Buffers of the position only layout when vertices share positions, see WeldPositions. A vertex that a normal or
     * uv seam split is a single one here. 0 when nothing could be welded: the layout then uses the buffers above.
     */
    GLuint vboWeldedVertexId = 0;
    GLuint vboWeldedIndexId  = 0;

    GLenum indexType         = GL_UNSIGNED_INT;
    GLenum positionIndexType = GL_UNSIGNED_INT; //!< Type of the indices the position only layout has.
  };

  struct GLUniformBufferData : GpuResourceData
  {
    GLuint uboId = 0;
  };

  struct GLProgramData : GpuResourceData
  {
    GLuint programId  = 0;

    /** The program's only vertex input is vPosition at location 0; Draw binds the position only layout. */
    bool positionOnly = false;
  };

  /** True when the linked program reads no vertex attribute but vPosition (built ins aside). */
  static bool ReadsPositionOnly(GLuint pid)
  {
    if (glGetAttribLocation(pid, "vPosition") != 0)
    {
      return false;
    }

    // Mesa lists gl_VertexID / gl_InstanceID among the active attributes; they are not vertex buffer
    // inputs, so they do not count.
    GLint attribCount = 0;
    glGetProgramiv(pid, GL_ACTIVE_ATTRIBUTES, &attribCount);
    int vertexInputs = 0;
    for (GLint i = 0; i < attribCount; i++)
    {
      constexpr GLsizei NameLength = 64;
      char name[NameLength]        = {};
      GLsizei length               = 0;
      GLint size                   = 0;
      GLenum type                  = 0;
      glGetActiveAttrib(pid, (GLuint) i, NameLength, &length, &size, &type, name);
      if (std::strncmp(name, "gl_", 3) != 0)
      {
        vertexInputs++;
      }
    }

    return vertexInputs == 1;
  }

  struct GLShaderData : GpuResourceData
  {
    GLuint shaderId = 0;
  };

  // Helper accessors - safe static_cast from base.
  static GLTextureData* GetGLTextureData(Texture* tex) { return static_cast<GLTextureData*>(tex->m_gpuData.get()); }

  static GLFramebufferData* GetGLFramebufferData(Framebuffer* fb)
  {
    return static_cast<GLFramebufferData*>(fb->m_gpuData.get());
  }

  static GLMeshData* GetGLMeshData(const Mesh* mesh) { return static_cast<GLMeshData*>(mesh->m_gpuData.get()); }

  static GLProgramData* GetGLProgramData(GpuProgram* program)
  {
    return static_cast<GLProgramData*>(program->m_gpuData.get());
  }

  static GLuint GetGLProgramId(GpuProgram* program)
  {
    GLProgramData* gl = GetGLProgramData(program);
    return gl ? gl->programId : 0;
  }

  GLBackend::GLBackend() {}

  GLBackend::~GLBackend()
  {
    DestroyPerDrawBuffers();

    if (m_gpuTimerQuery)
    {
      glDeleteQueries(1, &m_gpuTimerQuery);
      m_gpuTimerQuery = 0;
    }
  }

  void GLBackend::InitBackend(const BackendInitParams& params)
  {
    LoadGlFunctions(params.getProcAddress);
    InitGLErrorReport(params.errorCallback);

    // Default states.
    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);

#ifdef GL_TEXTURE_CUBE_MAP_SEAMLESS
    glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
#endif

    ProbeCompressedTextureFormats();
  }

  void GLBackend::ProbeCompressedTextureFormats()
  {
    m_compressedFormats.clear();

    // On the web an extension has to be requested before its enums are valid; a listed extension is
    // not an enabled one (see EnableGlExtension). The calls are no-ops on every other platform.
    EnableGlExtension("EXT_texture_compression_bptc");
    EnableGlExtension("WEBGL_compressed_texture_astc");
    EnableGlExtension("WEBGL_compressed_texture_s3tc");
    EnableGlExtension("WEBGL_compressed_texture_s3tc_srgb");
    EnableGlExtension("WEBGL_compressed_texture_etc");

    const bool astc =
        HasGlExtension("WEBGL_compressed_texture_astc") || HasGlExtension("KHR_texture_compression_astc_ldr");

    // Desktop GL promotes these to core, and a driver that has them that way does not repeat them
    // in the extension list: BPTC (BC7) is core from 4.2, S3TC with its sRGB enums from 4.4. A
    // driver like NVIDIA 4.3 reports EXT_texture_compression_s3tc but neither BPTC's nor S3TC's
    // sRGB extension, so string probing alone finds no BC format on a perfectly capable GPU.
    GLint majorVersion = 0;
    GLint minorVersion = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &majorVersion);
    glGetIntegerv(GL_MINOR_VERSION, &minorVersion);
    const int version = majorVersion * 10 + minorVersion;

    const bool bptc   = version >= 42 || HasGlExtension("EXT_texture_compression_bptc") ||
                        HasGlExtension("ARB_texture_compression_bptc");

    // S3TC only counts when the sRGB enums are usable too: BC blocks uploaded through the linear
    // enums for a texture the material samples as sRGB come out visibly washed out.
    const bool s3tcSrgb =
        HasGlExtension("EXT_texture_compression_s3tc_srgb") || HasGlExtension("WEBGL_compressed_texture_s3tc_srgb");
    const bool s3tc = version >= 44 || s3tcSrgb;

    // ETC2 is core in GL ES 3.0, so a phone has it without any extension string. WebGL 2 is ES 3.0
    // in a browser wrapper, where nothing is usable before it is enabled.
#if defined(TK_WEB)
    const bool etc = HasGlExtension("WEBGL_compressed_texture_etc");
#elif defined(TK_GL_ES_3_0)
    const bool etc = true;
#else
    const bool etc = HasGlExtension("EXT_texture_compression_etc");
#endif

    // Order is the upload preference the texture loader follows: the format with the best quality
    // per byte that the device actually has. Desktop GPUs have BC and rarely ASTC, phones have the
    // opposite, and the list ends up in the right order for both.
#if defined(TK_GL_ES_3_0) && !defined(TK_WEB)
    if (astc)
    {
      m_compressedFormats.push_back(CompressedFormat::ASTC_4x4);
    }
    if (etc)
    {
      m_compressedFormats.push_back(CompressedFormat::ETC2_RGBA);
      m_compressedFormats.push_back(CompressedFormat::ETC2_RGB);
    }
#else
    if (astc)
    {
      m_compressedFormats.push_back(CompressedFormat::ASTC_4x4);
    }
    if (bptc)
    {
      m_compressedFormats.push_back(CompressedFormat::BC7);
    }
    if (s3tc)
    {
      m_compressedFormats.push_back(CompressedFormat::BC3);
      m_compressedFormats.push_back(CompressedFormat::BC1);
    }
    if (etc)
    {
      m_compressedFormats.push_back(CompressedFormat::ETC2_RGBA);
      m_compressedFormats.push_back(CompressedFormat::ETC2_RGB);
    }
#endif

    String supported;
    auto nameOf = [](CompressedFormat format) -> const char*
    {
      switch (format)
      {
        case CompressedFormat::BC1:
          return "BC1";
        case CompressedFormat::BC3:
          return "BC3";
        case CompressedFormat::BC5:
          return "BC5";
        case CompressedFormat::BC7:
          return "BC7";
        case CompressedFormat::ETC2_RGB:
          return "ETC2_RGB";
        case CompressedFormat::ETC2_RGBA:
          return "ETC2_RGBA";
        case CompressedFormat::ASTC_4x4:
          return "ASTC_4x4";
        default:
          return "None";
      }
    };

    for (CompressedFormat format : m_compressedFormats)
    {
      supported += nameOf(format);
      supported += " ";
    }

    TK_LOG("Compressed texture formats: %s",
           m_compressedFormats.empty() ? "none, KTX2 decodes to RGBA8" : supported.c_str());
  }

  const std::vector<CompressedFormat>& GLBackend::GetSupportedCompressedFormats() const { return m_compressedFormats; }

  void GLBackend::BeginFrame()
  {
    m_firstBind = true;

    // Fence the blocks the frame that ended wrote, then wait until the gpu is done with the set this
    // frame writes. Only a cpu more than PerDrawBufferSets frames ahead of the gpu waits here.
    if (m_perDrawBuffer != 0)
    {
      m_perDrawFences[m_perDrawSet] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }

    m_perDrawSet    = (m_perDrawSet + 1) % PerDrawBufferSets;
    m_perDrawBuffer = 0;
    for (PerDrawPool& pool : m_perDrawPools)
    {
      pool.next = 0;
    }

    if (GLsync fence = (GLsync) m_perDrawFences[m_perDrawSet])
    {
#if !defined(TK_WEB)
      // WebGL 2 cannot block here (MAX_CLIENT_WAIT_TIMEOUT_WEBGL is 0 in the browsers), and does not need
      // to: requestAnimationFrame already keeps the page from running frames ahead of the gpu.
      glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
#endif
      glDeleteSync(fence);
      m_perDrawFences[m_perDrawSet] = nullptr;
    }
  }

  void GLBackend::EndFrame() {}

  void GLBackend::Present() {}

  void GLBackend::StartPass(const PassDesc& desc)
  {
    m_activePassDesc = desc;

    if (desc.target != nullptr)
    {
      BindFramebuffer(GL_FRAMEBUFFER, GetGLFramebufferData(desc.target.get())->fboId);
      SetDrawBuffers(desc.target.get());
    }
    else
    {
      BindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    if (desc.clearBits != GraphicBitFields::None)
    {
      ClearBuffer(desc.clearBits, desc.clearColor);
    }
  }

  void GLBackend::FinishPass()
  {
    GraphicBitFields bits = m_activePassDesc.discardBits;

    if (m_activePassDesc.target == nullptr || bits == GraphicBitFields::None)
    {
      return;
    }

    FramebufferPtr fb = m_activePassDesc.target;

    BindFramebuffer(GL_DRAW_FRAMEBUFFER, GetGLFramebufferData(fb.get())->fboId);

    GLenum attachments[3];
    int count = 0;

    if (fb->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0))
    {
      if ((int) bits & (int) GraphicBitFields::ColorBits)
      {
        attachments[count++] = GL_COLOR_ATTACHMENT0;
      }
    }

    if (DepthTexturePtr dt = fb->GetDepthTexture())
    {
      if ((int) bits & (int) GraphicBitFields::DepthBits)
      {
        bool hasStencil      = ((int) bits & (int) GraphicBitFields::StencilBits) && dt->m_stencil;
        attachments[count++] = hasStencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
      }
      else if (((int) bits & (int) GraphicBitFields::StencilBits) && dt->m_stencil)
      {
        attachments[count++] = GL_STENCIL_ATTACHMENT;
      }
    }

    if (count == 0)
    {
      return;
    }

#ifdef TK_GL_ES_3_0
    glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, count, attachments);
#else
    if (glInvalidateFramebufferEXT != nullptr)
    {
      glInvalidateFramebufferEXT(GL_DRAW_FRAMEBUFFER, count, attachments);
    }
#endif

    m_activePassDesc.discardBits = GraphicBitFields::None;
  }

  void GLBackend::StoreFboBindings()
  {
    m_storedReadFboStack.push_back(m_currentReadFboId);
    m_storedDrawFboStack.push_back(m_currentDrawFboId);
  }

  void GLBackend::RestoreFboBindings()
  {
    if (!m_storedReadFboStack.empty())
    {
      BindFramebuffer(GL_READ_FRAMEBUFFER, m_storedReadFboStack.back());
      m_storedReadFboStack.pop_back();
    }

    if (!m_storedDrawFboStack.empty())
    {
      BindFramebuffer(GL_DRAW_FRAMEBUFFER, m_storedDrawFboStack.back());
      m_storedDrawFboStack.pop_back();
    }
  }

  void GLBackend::SetViewport(uint x, uint y, uint w, uint h) { glViewport(x, y, w, h); }

  void GLBackend::SetScissor(uint x, uint y, uint w, uint h) { glScissor(x, y, w, h); }

  void GLBackend::ClearBuffer(GraphicBitFields fields, const Vec4& color)
  {
    // OpenGL clears are affected by masks and scissor test.
    // Force them to safe defaults to ensure the clear operation
    // succeeds regardless of current pipeline state.
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
    glDisable(GL_SCISSOR_TEST);

    glClearColor(color.x, color.y, color.z, color.w);
    glClear(ToGLBitfield(fields));

    // Invalidate state cache to force re-application of masks and scissor on next draw.
    m_firstBind = true;
  }

  void GLBackend::ClearColorBuffer(const Vec4& color)
  {
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(color.x, color.y, color.z, color.w);
    glClear(GL_COLOR_BUFFER_BIT);
    m_firstBind = true;
  }

  void GLBackend::BindPipeline(const GpuProgramPtr& program, const RenderState* state)
  {
    if (program)
    {
      GLuint pid = GetGLProgramId(program.get());
      if (pid != m_currentProgramId)
      {
        glUseProgram(pid);
        m_currentProgramId = pid;
      }
      m_currentProgram = program.get();
    }

    if (state == nullptr)
    {
      return;
    }

    // Culling
    if (m_firstBind || m_lastAppliedState.cullMode != state->cullMode)
    {
      if (state->cullMode == CullingType::TwoSided)
      {
        glDisable(GL_CULL_FACE);
      }
      else
      {
        glEnable(GL_CULL_FACE);
        glCullFace(state->cullMode == CullingType::Front ? GL_FRONT : GL_BACK);
      }
      m_lastAppliedState.cullMode = state->cullMode;
    }

    // Depth Test
    if (m_firstBind || m_lastAppliedState.depthTestEnabled != state->depthTestEnabled)
    {
      if (state->depthTestEnabled)
      {
        glEnable(GL_DEPTH_TEST);
      }
      else
      {
        glDisable(GL_DEPTH_TEST);
      }
      m_lastAppliedState.depthTestEnabled = state->depthTestEnabled;
    }

    if (state->depthTestEnabled && (m_firstBind || m_lastAppliedState.depthFunction != state->depthFunction))
    {
      glDepthFunc(ToGLCompareFunc(state->depthFunction));
      m_lastAppliedState.depthFunction = state->depthFunction;
    }

    // Depth Write
    if (m_firstBind || m_lastAppliedState.depthWriteEnabled != state->depthWriteEnabled)
    {
      glDepthMask(state->depthWriteEnabled ? GL_TRUE : GL_FALSE);
      m_lastAppliedState.depthWriteEnabled = state->depthWriteEnabled;
    }

    // Depth Clamp
    if (m_firstBind || m_lastAppliedState.depthClampEnabled != state->depthClampEnabled)
    {
      if (TK_GL_EXT_depth_clamp)
      {
        if (state->depthClampEnabled)
        {
          glEnable(GL_DEPTH_CLAMP_EXT);
        }
        else
        {
          glDisable(GL_DEPTH_CLAMP_EXT);
        }
      }
      m_lastAppliedState.depthClampEnabled = state->depthClampEnabled;
    }

    // Blending
    if (m_firstBind || m_lastAppliedState.blendFunction != state->blendFunction)
    {
      if (state->blendFunction == BlendFunction::NONE)
      {
        glDisable(GL_BLEND);
      }
      else
      {
        glEnable(GL_BLEND);
        switch (state->blendFunction)
        {
          case BlendFunction::SRC_ALPHA_ONE_MINUS_SRC_ALPHA:
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            break;
          case BlendFunction::ONE_TO_ONE:
            glBlendFunc(GL_ONE, GL_ONE);
            glBlendEquation(GL_FUNC_ADD);
            break;
          default:
            glDisable(GL_BLEND);
            break;
        }
      }
      m_lastAppliedState.blendFunction = state->blendFunction;
    }

    // Stencil
    if (m_firstBind || m_lastAppliedState.stencilOperation != state->stencilOperation)
    {
      switch (state->stencilOperation)
      {
        case StencilOperation::None:
          glDisable(GL_STENCIL_TEST);
          glStencilMask(0x00);
          break;
        case StencilOperation::AllowAllPixels:
          glEnable(GL_STENCIL_TEST);
          glStencilMask(0xFF);
          glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
          glStencilFunc(GL_ALWAYS, 0xFF, 0xFF);
          break;
        case StencilOperation::AllowPixelsPassingStencil:
          glEnable(GL_STENCIL_TEST);
          glStencilFunc(GL_EQUAL, 0xFF, 0xFF);
          glStencilMask(0x00);
          break;
        case StencilOperation::AllowPixelsFailingStencil:
          glEnable(GL_STENCIL_TEST);
          glStencilFunc(GL_NOTEQUAL, 0xFF, 0xFF);
          glStencilMask(0x00);
          break;
      }
      m_lastAppliedState.stencilOperation = state->stencilOperation;
    }

    // Color Mask
    if (m_firstBind || m_lastAppliedState.colorMaskEnabled != state->colorMaskEnabled)
    {
      GLboolean m = state->colorMaskEnabled ? GL_TRUE : GL_FALSE;
      glColorMask(m, m, m, m);
      m_lastAppliedState.colorMaskEnabled = state->colorMaskEnabled;
    }

    m_firstBind = false;
  }

  void GLBackend::UploadPerDrawData(const void* data, size_t size)
  {
    if (data == nullptr || size == 0)
    {
      return;
    }

    // A draw binds the whole block its program declares although it may upload less (the instances it has out of the
    // most it can have), so the range of the last draw reaches past the data.
    constexpr size_t largestBlock = sizeof(PerDrawUboLayout) + MaxInstanceDataSize;

    size_t poolIndex              = 0;
    size_t bufferSize             = MinPerDrawPoolSize;
    while (bufferSize < size + largestBlock)
    {
      bufferSize *= 2;
      poolIndex++;
    }

    if (poolIndex >= m_perDrawPools.size())
    {
      m_perDrawPools.resize(poolIndex + 1);
    }

    PerDrawPool& pool      = m_perDrawPools[poolIndex];
    std::vector<uint>& set = pool.buffers[m_perDrawSet];
    if (pool.next == set.size())
    {
      GLuint buffer = 0;
      glGenBuffers(1, &buffer);
      glBindBuffer(GL_UNIFORM_BUFFER, buffer);
      glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr) bufferSize, nullptr, GL_DYNAMIC_DRAW);
      set.push_back(buffer);
    }

    m_perDrawBuffer = set[pool.next++];
    glBindBuffer(GL_UNIFORM_BUFFER, m_perDrawBuffer);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr) size, data);
  }

  void GLBackend::BindPerDrawData(size_t offset, size_t size)
  {
    assert(m_perDrawBuffer != 0 && "BindPerDrawData without an upload.");

    // GL ES and WebGL do not draw with a range smaller than the block of the program.
    const size_t blockSize = m_currentProgram != nullptr ? m_currentProgram->GetPerDrawBlockSize() : size;
    assert(size <= blockSize && "Per draw block larger than its program declares.");

    glBindBufferRange(GL_UNIFORM_BUFFER,
                      (GLuint) ReservedUniformBufferSlots::PerDrawData,
                      m_perDrawBuffer,
                      (GLintptr) offset,
                      (GLsizeiptr) blockSize);
  }

  size_t GLBackend::GetPerDrawDataAlignment()
  {
    if (m_perDrawAlignment == 0)
    {
      glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &m_perDrawAlignment);
      m_perDrawAlignment = glm::max(m_perDrawAlignment, (int) sizeof(Vec4));
    }
    return (size_t) m_perDrawAlignment;
  }

  void GLBackend::DestroyPerDrawBuffers()
  {
    for (void*& fence : m_perDrawFences)
    {
      if (fence != nullptr)
      {
        glDeleteSync((GLsync) fence);
        fence = nullptr;
      }
    }

    for (PerDrawPool& pool : m_perDrawPools)
    {
      for (std::vector<uint>& set : pool.buffers)
      {
        if (!set.empty())
        {
          glDeleteBuffers((GLsizei) set.size(), set.data());
          set.clear();
        }
      }
    }
  }

  void GLBackend::BindTexture(ubyte slot, TexturePtr tex)
  {
    if (tex != nullptr)
    {
      GLTextureData* gl = GetGLTextureData(tex.get());
      if (gl)
        BindTextureDirect(ToGLGraphicType(tex->Settings().Target), gl->textureId, slot);
    }
    else
    {
      BindTextureDirect(GL_TEXTURE_2D, 0, slot);
    }
  }

  void GLBackend::BindUniformBuffer(const String& name, UniformBuffer* ub)
  {
    // Phase 1 stub. GL backend currently binds UBOs by slot (see UniformBuffer::m_slot) inside
    // existing per-frame / per-draw flush paths; named binding is introduced for the Vulkan
    // shadow-state path and is intentionally a no-op here until the shared resource model lands.
    (void) name;
    (void) ub;
  }

  void GLBackend::BindUniformBuffer(UniformBuffer* ub, int slot)
  {
    // GL backend currently picks up UBO updates per-frame in FlushUBO / per-draw in
    // BindPerDrawData using UniformBuffer::m_slot. The slot argument here is checked
    // against the UBO's own slot for caller-side consistency; the actual bind still
    // happens lazily when the program is drawn, so we don't need to issue a glBindBuffer
    // right now. Recording the slot/buffer pair keeps the next flush path happy.
    assert(ub != nullptr);
    assert(ub->m_slot == slot && "GLBackend: BindUniformBuffer slot must match UBO::m_slot");
    // No-op: GL keeps the UBO bound to its slot from the most recent Map(); the descriptor
    // set isn't a thing here, so there's nothing to push.
    (void) slot;
  }

  void GLBackend::Draw(const DrawDesc& desc)
  {
    if (desc.mesh == nullptr)
    {
      return;
    }

    GLMeshData* meshGl = GetGLMeshData(desc.mesh);
    assert(meshGl != nullptr && "Mesh has no GPU data. Was CreateMesh called?");
    if (meshGl == nullptr || meshGl->vaoId == 0)
    {
      return;
    }

    const GLProgramData* programGl = m_currentProgram != nullptr ? GetGLProgramData(m_currentProgram) : nullptr;
    GLenum indexType               = meshGl->indexType;
    if (meshGl->vaoPositionId != 0 && programGl != nullptr && programGl->positionOnly)
    {
      BindVAO(meshGl->vaoPositionId);
      indexType = meshGl->positionIndexType;
    }
    else
    {
      BindVAO(meshGl->vaoId);
    }

    // instanceCount above one is an instanced draw. The per instance data comes from a
    // texture fetched in the vertex shader, so the vertex input is untouched.
    if (desc.instanceCount > 1)
    {
      if (desc.indexed)
      {
        glDrawElementsInstanced(ToGLDrawType(desc.type), desc.elementCount, indexType, nullptr, desc.instanceCount);
      }
      else
      {
        glDrawArraysInstanced(ToGLDrawType(desc.type), 0, desc.elementCount, desc.instanceCount);
      }
    }
    else if (desc.indexed)
    {
      glDrawElements(ToGLDrawType(desc.type), desc.elementCount, indexType, nullptr);
    }
    else
    {
      glDrawArrays(ToGLDrawType(desc.type), 0, desc.elementCount);
    }
  }

  // -----------------------------------------------------------------------
  // Mesh resource management
  // -----------------------------------------------------------------------

  namespace
  {
    /** Uploads the indices to the bound element buffer, in 16 bits if they fit, and returns their type. */
    GLenum UploadIndices(const uint* indices, size_t indexCount, size_t vertexCount)
    {
      // The highest 16 bit index restarts the primitive in WebGL 2, so no vertex may have it.
      if (vertexCount > std::numeric_limits<uint16_t>::max())
      {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(uint) * indexCount, indices, GL_STATIC_DRAW);
        return GL_UNSIGNED_INT;
      }

      const std::vector<uint16_t> narrow(indices, indices + indexCount);
      glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(uint16_t) * indexCount, narrow.data(), GL_STATIC_DRAW);
      return GL_UNSIGNED_SHORT;
    }

    /**
     * Merges the vertices that have the same position to the bit. The triangles stay the ones they are, in their order.
     * @param positions are the packed positions of the mesh.
     * @param welded receives every position once, in the order the indices first use them.
     * @param weldedIndices receives the indices into it.
     */
    void WeldPositions(const Vec3* positions,
                       size_t vertexCount,
                       const UIntArray& indices,
                       Vec3Array& welded,
                       UIntArray& weldedIndices)
    {
      constexpr uint none = std::numeric_limits<uint>::max();

      // Open addressing table of welded vertices, at most half full.
      size_t tableSize    = 1;
      while (tableSize < vertexCount * 2)
      {
        tableSize *= 2;
      }

      UIntArray table(tableSize, none);
      UIntArray remap(vertexCount, none);

      welded.clear();
      weldedIndices.resize(indices.size());
      for (size_t i = 0; i < indices.size(); i++)
      {
        uint& target = remap[indices[i]];
        if (target == none)
        {
          const Vec3& position = positions[indices[i]];

          uint bits[3];
          std::memcpy(bits, &position, sizeof(bits));
          size_t slot = (bits[0] * 73856093u) ^ (bits[1] * 19349663u) ^ (bits[2] * 83492791u);
          slot        = (slot ^ (slot >> 15)) & (tableSize - 1);

          while (table[slot] != none && std::memcmp(&welded[table[slot]], &position, sizeof(Vec3)) != 0)
          {
            slot = (slot + 1) & (tableSize - 1);
          }

          if (table[slot] == none)
          {
            table[slot] = (uint) welded.size();
            welded.push_back(position);
          }
          target = table[slot];
        }
        weldedIndices[i] = target;
      }
    }
  } // namespace

  void GLBackend::CreateMesh(Mesh* mesh)
  {
    // Destroy existing GPU resources (re-upload path).
    DestroyMesh(mesh);

    auto glData            = std::make_shared<GLMeshData>();

    const void* vertexData = mesh->GetClientVertexData();
    size_t vertexCount     = mesh->GetClientVertexCount();

    if (vertexData != nullptr && vertexCount > 0)
    {
      // --- Vertex buffer ---
      glGenVertexArrays(1, &glData->vaoId);
      BindVAO(glData->vaoId);

      const GLsizei stride = (GLsizei) mesh->GetVertexSize();
      const bool skinned   = mesh->m_vertexLayout == VertexLayout::SkinMesh;
      Vec3Array packedPositions; // Of a mesh with a position only layout.

      glGenBuffers(1, &glData->vboVertexId);
      glBindBuffer(GL_ARRAY_BUFFER, glData->vboVertexId);

      // A skinned mesh stays interleaved: its depth programs read the bone pair as well.
      if (skinned)
      {
        glBufferData(GL_ARRAY_BUFFER, stride * vertexCount, vertexData, GL_STATIC_DRAW);

        GLuint offset = 0;
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(SkinVertex), (void*) (uintptr_t) offset);
        offset += 3 * sizeof(float);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(SkinVertex), (void*) (uintptr_t) offset);
        offset += 3 * sizeof(float);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(SkinVertex), (void*) (uintptr_t) offset);
        offset += 2 * sizeof(float);
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(SkinVertex), (void*) (uintptr_t) offset);
        offset += 4 * sizeof(float);
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(SkinVertex), (void*) (uintptr_t) offset);
        offset += 4 * sizeof(float);
        glEnableVertexAttribArray(5);
        glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(SkinVertex), (void*) (uintptr_t) offset);
      }
      else
      {
        // Positions first, as one packed block, then the remaining attributes interleaved. Same size
        // as the interleaved buffer; a program that reads only the position fetches the first block.
        constexpr GLsizei PositionSize = sizeof(Vec3);
        const GLsizei restStride       = stride - PositionSize;
        const size_t restBase          = PositionSize * vertexCount;

        std::vector<char> packed(stride * vertexCount);
        const char* source = static_cast<const char*>(vertexData);
        for (size_t i = 0; i < vertexCount; i++)
        {
          std::memcpy(&packed[PositionSize * i], source + stride * i, PositionSize);
          std::memcpy(&packed[restBase + restStride * i], source + stride * i + PositionSize, restStride);
        }
        glBufferData(GL_ARRAY_BUFFER, packed.size(), packed.data(), GL_STATIC_DRAW);

        packedPositions.resize(vertexCount);
        std::memcpy(packedPositions.data(), packed.data(), restBase);

        const auto restOffset = [&](size_t vertexOffset) -> void*
        { return (void*) (uintptr_t) (restBase + vertexOffset - PositionSize); };

        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, PositionSize, nullptr);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, restStride, restOffset(offsetof(Vertex, norm)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, restStride, restOffset(offsetof(Vertex, tex)));
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, restStride, restOffset(offsetof(Vertex, tan)));

        // The lightmap uv at 6. Locations 4 and 5 stay the skinning pair, unused here; a disabled
        // attribute reads its constant default, which the vertex shader never looks at for a mesh that
        // is not skinned.
        if (mesh->m_vertexLayout == VertexLayout::LightmapMesh)
        {
          // LightmapVertex is not standard layout (it derives from Vertex), so its uv offset is the base size.
          static_assert(sizeof(LightmapVertex) == sizeof(Vertex) + sizeof(Vec2), "lightmapUV follows the Vertex base");
          glEnableVertexAttribArray(6);
          glVertexAttribPointer(6, 2, GL_FLOAT, GL_FALSE, restStride, restOffset(sizeof(Vertex)));
        }

        glGenVertexArrays(1, &glData->vaoPositionId);
        BindVAO(glData->vaoPositionId);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, PositionSize, nullptr);
        BindVAO(glData->vaoId);
      }

      // --- Index buffer ---
      if (!mesh->m_clientSideIndices.empty())
      {
        glGenBuffers(1, &glData->vboIndexId);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, glData->vboIndexId);
        const UIntArray& indices  = mesh->m_clientSideIndices;
        glData->indexType         = UploadIndices(indices.data(), indices.size(), vertexCount);
        glData->positionIndexType = glData->indexType;
        mesh->m_indexCount        = (uint) indices.size();

        // The element buffer binding is VAO state.
        if (glData->vaoPositionId != 0)
        {
          BindVAO(glData->vaoPositionId);

          Vec3Array welded;
          UIntArray weldedIndices;
          WeldPositions(packedPositions.data(), vertexCount, indices, welded, weldedIndices);

          if (welded.size() < vertexCount)
          {
            glGenBuffers(1, &glData->vboWeldedVertexId);
            glBindBuffer(GL_ARRAY_BUFFER, glData->vboWeldedVertexId);
            glBufferData(GL_ARRAY_BUFFER, sizeof(Vec3) * welded.size(), welded.data(), GL_STATIC_DRAW);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vec3), nullptr);

            glGenBuffers(1, &glData->vboWeldedIndexId);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, glData->vboWeldedIndexId);
            glData->positionIndexType = UploadIndices(weldedIndices.data(), weldedIndices.size(), welded.size());
          }
          else
          {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, glData->vboIndexId);
          }
          BindVAO(glData->vaoId);
        }
      }

      mesh->m_vertexCount = (uint) vertexCount;
    }
    else
    {
      mesh->m_vertexCount = 0;
      mesh->m_indexCount  = 0;
    }

    mesh->m_gpuData = std::move(glData);
  }

  void GLBackend::DestroyMesh(Mesh* mesh)
  {
    GLMeshData* gl = mesh ? GetGLMeshData(mesh) : nullptr;
    if (gl == nullptr)
    {
      return;
    }

    if (gl->vboVertexId || gl->vboIndexId)
    {
      // Zeros are ignored.
      GLuint buffers[4] = {gl->vboIndexId, gl->vboVertexId, gl->vboWeldedVertexId, gl->vboWeldedIndexId};
      glDeleteBuffers(4, buffers);
    }

    if (gl->vaoId)
    {
      glDeleteVertexArrays(1, &gl->vaoId);
      BindVAO(0);
    }

    if (gl->vaoPositionId)
    {
      glDeleteVertexArrays(1, &gl->vaoPositionId);
      BindVAO(0);
    }

    mesh->m_gpuData.reset();
  }

  // -----------------------------------------------------------------------
  // UniformBuffer resource management
  // -----------------------------------------------------------------------

  void GLBackend::CreateUniformBuffer(UniformBuffer* ub, uint64 size)
  {
    ub->m_size  = size;
    auto glData = std::make_shared<GLUniformBufferData>();
    glGenBuffers(1, &glData->uboId);
    glBindBuffer(GL_UNIFORM_BUFFER, glData->uboId);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr) size, nullptr, GL_DYNAMIC_DRAW);
    ub->m_gpuData = std::move(glData);
  }

  void GLBackend::DestroyUniformBuffer(UniformBuffer* ub)
  {
    if (auto* gl = static_cast<GLUniformBufferData*>(ub->m_gpuData.get()))
    {
      glDeleteBuffers(1, &gl->uboId);
    }
    ub->m_gpuData.reset();
  }

  void GLBackend::UpdateUniformBuffer(UniformBuffer* ub, const void* data, uint64 size)
  {
    // The per draw blocks go up through UploadPerDrawData.
    if (ub->m_slot == ReservedUniformBufferSlots::PerDrawData)
    {
      return;
    }

    auto* gl = static_cast<GLUniformBufferData*>(ub->m_gpuData.get());
    glBindBuffer(GL_UNIFORM_BUFFER, gl->uboId);
    // Orphan the old allocation and upload into a fresh one to avoid implicit sync.
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr) size, data, GL_DYNAMIC_DRAW);
    // Also rebind to the buffer's UBO slot so Map() works as "upload + slot bind". Pass-specific
    // UBOs (pass-specific slot) need this because CreateGpuProgram only writes their block binding - the
    // runtime per-program slot bind is owned by the pass via Map(). Global UBOs already get
    // their slot bind in CreateGpuProgram; the extra glBindBufferBase here is harmless
    // (idempotent) and keeps the code path uniform.
    if (ub->m_slot != InvalidHandle)
    {
      glBindBufferBase(GL_UNIFORM_BUFFER, (GLuint) ub->m_slot, gl->uboId);
    }
  }

  // -----------------------------------------------------------------------
  // Shader resource management
  // -----------------------------------------------------------------------

  GpuResourceDataPtr GLBackend::CreateShader(Shader* shader, const String& source)
  {
    GLenum type = 0;
    if (shader->m_shaderType == ShaderType::VertexShader)
    {
      type = ToGLGraphicType(GraphicTypes::VertexShader);
    }
    else if (shader->m_shaderType == ShaderType::FragmentShader)
    {
      type = ToGLGraphicType(GraphicTypes::FragmentShader);
    }
    else
    {
      TK_ERR("Include shader can't be compiled: %s", shader->GetFile().c_str());
      return nullptr;
    }

    GLuint handle = glCreateShader(type);
    if (handle == 0)
    {
      return nullptr;
    }

    String src      = source;
    const char* str = nullptr;
    size_t loc      = src.find("#version");
    if (loc != String::npos)
    {
      src = src.substr(loc);
    }
    str = src.c_str();

    glShaderSource(handle, 1, &str, nullptr);
    glCompileShader(handle);

    GLint compiled;
    glGetShaderiv(handle, GL_COMPILE_STATUS, &compiled);
    if (!compiled)
    {
      GLint infoLen = 0;
      glGetShaderiv(handle, GL_INFO_LOG_LENGTH, &infoLen);
      if (infoLen > 1)
      {
        char* log = new char[infoLen];
        glGetShaderInfoLog(handle, infoLen, nullptr, log);

        // The info log is data, not a format string: a driver message that happens to contain a percent
        // sign would otherwise be read as a conversion and print garbage, or nothing at all.
        TK_ERR("Shader compile failed: %s\n%s", shader->GetFile().c_str(), log);
        SafeDelArray(log);
      }
      else
      {
        // Silence here is indistinguishable from a shader that was never reached: some drivers report a
        // failure without writing a single character into the info log.
        TK_ERR("Shader compile failed with an empty info log: %s", shader->GetFile().c_str());
      }
      glDeleteShader(handle);
      return nullptr;
    }

    auto data      = std::make_shared<GLShaderData>();
    data->shaderId = handle;
    return data;
  }

  void GLBackend::DestroyShader(GpuResourceData* shaderData)
  {
    if (auto* gl = static_cast<GLShaderData*>(shaderData))
    {
      if (gl->shaderId)
      {
        glDeleteShader(gl->shaderId);
        gl->shaderId = 0;
      }
    }
  }

  // -----------------------------------------------------------------------
  // GpuProgram resource management
  // -----------------------------------------------------------------------

  namespace
  {
    // A linked program can be read back and restored with GL_OES_get_program_binary, which glad's
    // generated header does not declare, so the two entry points are resolved through the loader the
    // host gave us. Both are absent on a driver without the extension and on every desktop build.
    constexpr GLenum TKGL_PROGRAM_BINARY_LENGTH_OES = 0x8741; // GL_PROGRAM_BINARY_LENGTH

    typedef void (*TKGLProgramBinaryFn)(GLuint, GLenum, const void*, GLsizei);
    typedef void (*TKGLGetProgramBinaryFn)(GLuint, GLsizei, GLsizei*, GLenum*, void*);

    struct TKProgramBinaryApi
    {
      TKGLProgramBinaryFn ProgramBinary       = nullptr;
      TKGLGetProgramBinaryFn GetProgramBinary = nullptr;
      bool Queried                            = false;
    };

    TKProgramBinaryApi& GetProgramBinaryApi()
    {
      static TKProgramBinaryApi api;
      if (!api.Queried)
      {
        api.Queried          = true;
        api.ProgramBinary    = (TKGLProgramBinaryFn) TKGetGlProcAddress("glProgramBinaryOES");
        api.GetProgramBinary = (TKGLGetProgramBinaryFn) TKGetGlProcAddress("glGetProgramBinaryOES");
      }
      return api;
    }
  } // namespace

  bool GLBackend::SupportsProgramBinary() const
  {
#ifdef TK_ANDROID
    const TKProgramBinaryApi& api = GetProgramBinaryApi();
    const bool supported          = api.ProgramBinary != nullptr && api.GetProgramBinary != nullptr;

    static bool reported          = false;
    if (!reported)
    {
      reported = true;
      TK_LOG("GLProgramCache: program binaries %s on this device.", supported ? "available" : "unavailable");
    }

    return supported;
#else
    return false;
#endif
  }

  bool GLBackend::LoadProgramBinary(GpuProgram* program, uint64 sourceHash)
  {
#ifdef TK_ANDROID
    if (!SupportsProgramBinary() || program == nullptr || program->m_shaders.size() != 2)
    {
      return false;
    }

    unsigned int format = 0;
    std::vector<unsigned char> binary;
    if (!ReadProgramBinary(sourceHash, format, binary))
    {
      return false;
    }

    GLuint pid = glCreateProgram();
    GetProgramBinaryApi().ProgramBinary(pid, (GLenum) format, binary.data(), (GLsizei) binary.size());

    GLint linked = 0;
    glGetProgramiv(pid, GL_LINK_STATUS, &linked);
    if (!linked)
    {
      // A binary the driver refuses is not fatal: drop it and let this run compile normally.
      glDeleteProgram(pid);
      return false;
    }

    auto glData                = std::make_shared<GLProgramData>();
    glData->programId          = pid;
    program->m_gpuData         = std::move(glData);
    program->m_loadedFromCache = true;
    return true;
#else
    (void) program;
    return false;
#endif
  }

  void GLBackend::SaveProgramBinary(GpuProgram* program, uint64 sourceHash)
  {
#ifdef TK_ANDROID
    if (!SupportsProgramBinary() || program == nullptr || program->m_shaders.size() != 2)
    {
      return;
    }

    const GLuint pid = GetGLProgramId(program);
    if (pid == 0)
    {
      ReportProgramCacheEvent("save skipped: no program id");
      return;
    }

    GLint binarySize = 0;
    glGetProgramiv(pid, TKGL_PROGRAM_BINARY_LENGTH_OES, &binarySize);
    if (binarySize <= 0)
    {
      char line[96];
      snprintf(line, sizeof(line), "save skipped: binary length %d", binarySize);
      ReportProgramCacheEvent(line);
      return;
    }

    std::vector<unsigned char> binary((size_t) binarySize);
    GLenum format   = 0;
    GLsizei written = 0;
    GetProgramBinaryApi().GetProgramBinary(pid, binarySize, &written, &format, binary.data());
    if (written <= 0)
    {
      ReportProgramCacheEvent("save skipped: driver returned no bytes");
      return;
    }

    WriteProgramBinary(sourceHash, (unsigned int) format, binary.data(), (size_t) written);
#else
    (void) program;
#endif
  }

  void GLBackend::CreateGpuProgram(GpuProgram* program, const ShaderResourceBinding* bindings, int bindingCount)
  {
    GLuint pid = 0;

    if (program->m_loadedFromCache)
    {
      // LoadProgramBinary already created the program and stored its GL data: the compile, the
      // attach and the link are exactly what the cache exists to skip.
      pid = GetGLProgramId(program);
    }
    else
    {
      const ShaderPtr& vs = program->m_shaders[0];
      const ShaderPtr& fs = program->m_shaders[1];

      auto glData         = std::make_shared<GLProgramData>();
      glData->programId   = glCreateProgram();
      pid                 = glData->programId;
      glAttachShader(pid, static_cast<GLShaderData*>(vs->m_gpuData.get())->shaderId);
      glAttachShader(pid, static_cast<GLShaderData*>(fs->m_gpuData.get())->shaderId);
      glLinkProgram(pid);

      GLint linked = 0;
      glGetProgramiv(pid, GL_LINK_STATUS, &linked);
      if (!linked)
      {
        GLint infoLen = 0;
        glGetProgramiv(pid, GL_INFO_LOG_LENGTH, &infoLen);
        if (infoLen > 1)
        {
          char* log = new char[infoLen];
          glGetProgramInfoLog(pid, infoLen, nullptr, log);
          TK_ERR("Linking failed.\nVertex: %s\nFragment: %s\n%s", vs->GetFile().c_str(), fs->GetFile().c_str(), log);
          SafeDelArray(log);
        }
        else
        {
          TK_ERR("Linking failed with an empty info log.\nVertex: %s\nFragment: %s",
                 vs->GetFile().c_str(),
                 fs->GetFile().c_str());
        }
        glDeleteProgram(pid);
        return;
      }

      program->m_gpuData = std::move(glData);
    }

    // A cached binary skips the link above, so the vertex inputs are read here, on both paths.
    if (GLProgramData* data = GetGLProgramData(program))
    {
      data->positionOnly = ReadsPositionOnly(pid);
    }

    // Bind newly created program to set up samplers / UBO bindings.
    // No save/restore: we track current program internally, so just update the cache.
    glUseProgram(pid);
    m_currentProgramId = pid;
    m_currentProgram   = program;

    // Explicit resource binding: set sampler slots and UBO block bindings from the
    // shader declaration list so no hardcoded names or slots are needed.
    for (int i = 0; i < bindingCount; ++i)
    {
      const ShaderResourceBinding& b = bindings[i];

      if (b.type == ShaderResourceBinding::Type::Texture)
      {
        GLint loc = glGetUniformLocation(pid, b.name);
        if (loc != -1)
        {
          glUniform1i(loc, b.slot);
        }
        else
        {
          program->ReleaseMaterialSampler(b.name);
        }
      }
      else // UniformBuffer
      {
        int loc = glGetUniformBlockIndex(pid, b.name);
        if (loc == GL_INVALID_INDEX)
          continue;

        glUniformBlockBinding(pid, (GLuint) loc, b.slot);

#ifndef NDEBUG
        // The draws of this program upload no more than this; a block that reads further would see
        // what another draw left in the buffer.
        if (b.slot == (int) ReservedUniformBufferSlots::PerDrawData)
        {
          GLint blockSize = 0;
          glGetActiveUniformBlockiv(pid, (GLuint) loc, GL_UNIFORM_BLOCK_DATA_SIZE, &blockSize);
          assert((size_t) blockSize <= program->GetPerDrawBlockSize() && "Per draw block outgrows the upload.");
        }
#endif

        if (b.buffer && b.buffer->m_gpuData)
        {
          GLuint uboId = static_cast<GLUniformBufferData*>(b.buffer->m_gpuData.get())->uboId;
          glBindBufferBase(GL_UNIFORM_BUFFER, b.slot, uboId);
        }
      }
    }
  }

  void GLBackend::DestroyGpuProgram(GpuProgram* program)
  {
    if (GLProgramData* gl = GetGLProgramData(program))
    {
      if (gl->programId == m_currentProgramId)
      {
        m_currentProgramId = 0;
        m_currentProgram   = nullptr;
      }
      glDeleteProgram(gl->programId);
    }
    program->m_gpuData.reset();
  }

  int GLBackend::GetUniformLocation(GpuProgram* program, const char* name)
  {
    return glGetUniformLocation(GetGLProgramId(program), name);
  }

  // -----------------------------------------------------------------------
  // Texture resource management
  // -----------------------------------------------------------------------

  void GLBackend::CreateTexture(Texture* tex)
  {
    if (tex == nullptr)
    {
      return;
    }

    auto glData              = std::make_shared<GLTextureData>();
    const TextureSettings& s = tex->Settings();

    // DepthTexture. A single sample depth attachment is a real texture, because a pass may want to
    // read it: the light occlusion grid reduces the frame's depth to one value per block, and a
    // renderbuffer has no texture object for a sampler to fetch from. A renderbuffer name bound as a
    // texture resolves to nothing, so the shader reads zeroes and the whole feature looks broken
    // while every call in the path succeeds.
    if (DepthTexture* dt = tex->As<DepthTexture>())
    {
      const GLenum internalFormat = ToGLGraphicType(dt->GetDepthFormat());

      // Multisampled depth stays a renderbuffer, the one case where it is not readable in place. Neither
      // GL ES 3.0 nor WebGL 2 has a multisample sampler, so an MSAA depth attachment has no texture
      // behind it to fetch from in any case, and the frame's depth is resolved into a single sample
      // texture by a depth blit before anything reads it.
      if (s.msaaCount > MsaaSampleCount::x0)
      {
        glGenRenderbuffers(1, &glData->textureId);
        glBindRenderbuffer(GL_RENDERBUFFER, glData->textureId);
        // A framebuffer whose colour side is multisampled in place has to take its depth the same way:
        // mixed sample counts are GL_FRAMEBUFFER_INCOMPLETE_MULTISAMPLE.
        if (UsesMultisampledRenderToTexture() && tk_glRenderbufferStorageMultisampleEXT != nullptr)
        {
          glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER,
                                              (int) s.msaaCount,
                                              internalFormat,
                                              tex->m_width,
                                              tex->m_height);
        }
        else
        {
          glRenderbufferStorageMultisample(GL_RENDERBUFFER,
                                           (int) s.msaaCount,
                                           internalFormat,
                                           tex->m_width,
                                           tex->m_height);
        }
        glData->isRenderbuffer = true;
      }
      else
      {
        // The pixel format of a depth texture is not the internal format: GL_DEPTH_COMPONENT24 is
        // only accepted where a texture is allocated. A stencil carrying attachment has to be
        // allocated as the paired depth stencil format instead.
        const GLenum format = dt->m_stencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT;
        const GLenum type   = dt->m_stencil ? GL_UNSIGNED_INT_24_8 : GL_UNSIGNED_INT;

        glGenTextures(1, &glData->textureId);
        BindTextureDirect(GL_TEXTURE_2D, glData->textureId, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, (GLint) internalFormat, tex->m_width, tex->m_height, 0, format, type, nullptr);

        // A depth attachment is fetched, never filtered, and the default mipmap minification filter
        // would leave the texture incomplete.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
      }

      tex->m_gpuData = std::move(glData);
      SetDebugLabel(tex);
      return;
    }

    // RenderTarget MSAA - a renderbuffer, unless this engine is built to multisample a plain texture in
    // place through GL_EXT_multisampled_render_to_texture (or is told to pretend it can, which is how the
    // path is captured on a desktop driver that does not have the extension).
    const bool renderToTextureMsaa =
        s.msaaCount > MsaaSampleCount::x0 && s.Target == GraphicTypes::Target2D && UsesMultisampledRenderToTexture();

    if (s.msaaCount > MsaaSampleCount::x0 && s.Target == GraphicTypes::Target2D && !renderToTextureMsaa)
    {
      glGenRenderbuffers(1, &glData->textureId);
      glBindRenderbuffer(GL_RENDERBUFFER, glData->textureId);
      glRenderbufferStorageMultisample(GL_RENDERBUFFER,
                                       (int) s.msaaCount,
                                       ToGLGraphicType(s.InternalFormat),
                                       tex->m_width,
                                       tex->m_height);
      glData->isRenderbuffer = true;
      tex->m_gpuData         = std::move(glData);
      SetDebugLabel(tex);
      return;
    }

    if (renderToTextureMsaa)
    {
      glData->multisampleSamples = (int) s.msaaCount;

      TK_LOG("MSAA: %dx%d at %d samples on the render-to-texture path.",
             tex->m_width,
             tex->m_height,
             (int) s.msaaCount);
    }

    // All other textures - regular GL texture
    glGenTextures(1, &glData->textureId);
    BindTextureDirect(ToGLGraphicType(s.Target), glData->textureId, 0);

    if (s.Target == GraphicTypes::Target2D)
    {
      if (!tex->m_compressedLevels.empty())
      {
        // Block compressed upload: one call per mip level, with the level's own dimensions. The
        // buffer already holds whole 4x4 blocks, which is what glCompressedTexImage2D derives from
        // the width/height it is given, so a texture whose size is not a multiple of four uploads
        // correctly at its source size.
        const GLenum internalFormat =
            ToGLCompressedFormat(tex->m_compressedFormat, s.InternalFormat == GraphicTypes::FormatSRGB8_A8);

        for (size_t level = 0; level < tex->m_compressedLevels.size(); ++level)
        {
          const TextureLevel& src = tex->m_compressedLevels[level];
          glCompressedTexImage2D(GL_TEXTURE_2D,
                                 (GLint) level,
                                 (GLint) internalFormat,
                                 src.Width,
                                 src.Height,
                                 0,
                                 (GLsizei) src.Data.size(),
                                 src.Data.data());
        }

        tex->m_gpuData = std::move(glData);
        SetDebugLabel(tex);
        return;
      }

      // Texture or RenderTarget (non-MSAA 2D)
      void* data = tex->m_imagef ? (void*) tex->m_imagef : (void*) tex->m_image;
      glTexImage2D(GL_TEXTURE_2D,
                   0,
                   (GLint) ToGLGraphicType(s.InternalFormat),
                   tex->m_width,
                   tex->m_height,
                   0,
                   ToGLGraphicType(s.Format),
                   ToGLGraphicType(s.Type),
                   data);
    }
    else if (s.Target == GraphicTypes::TargetCubeMap)
    {
      // CubeMap - check if it has 6 loaded images
      if (CubeMap* cm = tex->As<CubeMap>())
      {
        const auto& images = cm->m_images;
        if (images.size() == 6)
        {
          uint sides[6] = {GL_TEXTURE_CUBE_MAP_POSITIVE_X,
                           GL_TEXTURE_CUBE_MAP_NEGATIVE_X,
                           GL_TEXTURE_CUBE_MAP_POSITIVE_Y,
                           GL_TEXTURE_CUBE_MAP_NEGATIVE_Y,
                           GL_TEXTURE_CUBE_MAP_POSITIVE_Z,
                           GL_TEXTURE_CUBE_MAP_NEGATIVE_Z};
          for (int i = 0; i < 6; i++)
          {
            glTexImage2D(sides[i], 0, GL_RGBA, tex->m_width, tex->m_width, 0, GL_RGBA, GL_UNSIGNED_BYTE, images[i]);
          }
        }
        else
        {
          // RenderTarget cube map - allocate empty faces
          for (uint i = 0; i < 6; i++)
          {
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i,
                         0,
                         (GLint) ToGLGraphicType(s.InternalFormat),
                         tex->m_width,
                         tex->m_height,
                         0,
                         ToGLGraphicType(s.Format),
                         ToGLGraphicType(s.Type),
                         nullptr);
          }
        }
      }
      else
      {
        // Generic cubemap (e.g. RenderTarget with TargetCubeMap)
        for (uint i = 0; i < 6; i++)
        {
          glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i,
                       0,
                       (GLint) ToGLGraphicType(s.InternalFormat),
                       tex->m_width,
                       tex->m_height,
                       0,
                       ToGLGraphicType(s.Format),
                       ToGLGraphicType(s.Type),
                       nullptr);
        }
      }
    }
    else if (s.Target == GraphicTypes::Target2DArray)
    {
      assert(s.Layers > 0 && "Layer count must be at least 1");
      glTexImage3D(GL_TEXTURE_2D_ARRAY,
                   0,
                   (GLint) ToGLGraphicType(s.InternalFormat),
                   tex->m_width,
                   tex->m_height,
                   s.Layers,
                   0,
                   ToGLGraphicType(s.Format),
                   ToGLGraphicType(s.Type),
                   nullptr);

      // A DataTexture hands one contiguous block, layer 0 first. A render target passes null and
      // keeps the empty allocation the call above just made.
      void* data = tex->m_imagef ? (void*) tex->m_imagef : (void*) tex->m_image;
      if (data != nullptr)
      {
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY,
                        0,
                        0,
                        0,
                        0,
                        tex->m_width,
                        tex->m_height,
                        s.Layers,
                        ToGLGraphicType(s.Format),
                        ToGLGraphicType(s.Type),
                        data);
      }
    }
    else if (s.Target == GraphicTypes::Target3D)
    {
      assert(s.Depth > 0 && "Depth must be at least 1");
      glTexImage3D(GL_TEXTURE_3D,
                   0,
                   (GLint) ToGLGraphicType(s.InternalFormat),
                   tex->m_width,
                   tex->m_height,
                   s.Depth,
                   0,
                   ToGLGraphicType(s.Format),
                   ToGLGraphicType(s.Type),
                   nullptr);

      // One contiguous volume, z slice major: the same layout the probe pool stores.
      void* data = tex->m_imagef ? (void*) tex->m_imagef : (void*) tex->m_image;
      if (data != nullptr)
      {
        glTexSubImage3D(GL_TEXTURE_3D,
                        0,
                        0,
                        0,
                        0,
                        tex->m_width,
                        tex->m_height,
                        s.Depth,
                        ToGLGraphicType(s.Format),
                        ToGLGraphicType(s.Type),
                        data);
      }
    }

    tex->m_gpuData = std::move(glData);
    SetDebugLabel(tex);
  }

  void GLBackend::DestroyTexture(Texture* tex)
  {
    GLTextureData* gl = tex ? GetGLTextureData(tex) : nullptr;
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }

    if (gl->isRenderbuffer)
    {
      glDeleteRenderbuffers(1, &gl->textureId);
    }
    else
    {
      glDeleteTextures(1, &gl->textureId);
    }

    tex->m_gpuData.reset();
  }

  void GLBackend::ApplyTextureSettings(Texture* tex)
  {
    if (tex == nullptr)
    {
      return;
    }

    const TextureSettings& s = tex->Settings();
    GLenum target            = ToGLGraphicType(s.Target);

    GLTextureData* gl        = GetGLTextureData(tex);
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }
    BindTextureDirect(target, gl->textureId, 0);

    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, (GLint) ToGLGraphicType(s.MinFilter));
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, (GLint) ToGLGraphicType(s.MagFilter));
    glTexParameteri(target, GL_TEXTURE_WRAP_S, (GLint) ToGLGraphicType(s.WarpS));
    glTexParameteri(target, GL_TEXTURE_WRAP_T, (GLint) ToGLGraphicType(s.WarpT));

    if (s.SwizzleAlphaToOne)
    {
      // TEXTURE_SWIZZLE_A is core in GL ES 3.0 but WebGL does not expose it: texParameteri
      // answers "INVALID_ENUM: invalid parameter name" for every texture that sets it. Nothing in
      // the engine asks for the swizzle today (SwizzleAlphaToOne defaults to false and no asset or
      // code path turns it on), so the web build leaves the alpha channel as stored instead.
#ifndef TK_WEB
      glTexParameteri(target, GL_TEXTURE_SWIZZLE_A, GL_ONE);
#endif
    }

    if (s.Target == GraphicTypes::TargetCubeMap || s.Target == GraphicTypes::Target3D)
    {
      glTexParameteri(target, GL_TEXTURE_WRAP_R, (GLint) ToGLGraphicType(s.WarpR));
    }

    // Anisotropic filtering for 2D textures
    if (s.Target == GraphicTypes::Target2D && TK_GL_EXT_texture_filter_anisotropic == 1)
    {
      float maxAniso = 1.0f;
      glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maxAniso);

      EngineSettings& engSettings = GetEngineSettings();
      int anisoVal                = engSettings.m_graphics->GetAnisotropicTextureFilteringVal().GetValue<int>();
      float aniso                 = glm::min(maxAniso, glm::max(1.0f, float(anisoVal)));
      glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, aniso);
    }
  }

  void GLBackend::GenerateMipmaps(Texture* tex)
  {
    GLTextureData* gl = tex ? GetGLTextureData(tex) : nullptr;
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }

    BindTextureDirect(ToGLGraphicType(tex->Settings().Target), gl->textureId, 0);
    glGenerateMipmap(ToGLGraphicType(tex->Settings().Target));
  }

  void GLBackend::UpdateTextureRegion(Texture* tex, const void* data)
  {
    GLTextureData* gl = tex ? GetGLTextureData(tex) : nullptr;
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }

    const TextureSettings& s = tex->Settings();
    BindTextureDirect(ToGLGraphicType(s.Target), gl->textureId, 0);

    if (s.Target == GraphicTypes::Target3D)
    {
      glTexSubImage3D(GL_TEXTURE_3D,
                      0,
                      0,
                      0,
                      0,
                      tex->m_width,
                      tex->m_height,
                      s.Depth,
                      ToGLGraphicType(s.Format),
                      ToGLGraphicType(s.Type),
                      data);
      return;
    }

    if (s.Target == GraphicTypes::Target2DArray)
    {
      glTexSubImage3D(GL_TEXTURE_2D_ARRAY,
                      0,
                      0,
                      0,
                      0,
                      tex->m_width,
                      tex->m_height,
                      s.Layers,
                      ToGLGraphicType(s.Format),
                      ToGLGraphicType(s.Type),
                      data);
      return;
    }

    glTexSubImage2D(ToGLGraphicType(s.Target),
                    0,
                    0,
                    0,
                    tex->m_width,
                    tex->m_height,
                    ToGLGraphicType(s.Format),
                    ToGLGraphicType(s.Type),
                    data);
  }

  void GLBackend::SetTextureMaxMipLevel(Texture* tex, int maxLevel)
  {
    GLTextureData* gl = tex ? GetGLTextureData(tex) : nullptr;
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }

    GLenum target = ToGLGraphicType(tex->Settings().Target);
    BindTextureDirect(target, gl->textureId, 0);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, maxLevel);
  }

  void GLBackend::AllocateCubemapMipStorage(Texture* tex)
  {
    GLTextureData* gl = tex ? GetGLTextureData(tex) : nullptr;
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }

    const TextureSettings& s = tex->Settings();
    BindTextureDirect(GL_TEXTURE_CUBE_MAP, gl->textureId, 0);

    const int numMipLevels = tex->CalculateMipmapLevels();
    for (int mip = 1; mip < numMipLevels; mip++)
    {
      int mipW = glm::max(1, tex->m_width >> mip);
      int mipH = glm::max(1, tex->m_height >> mip);

      for (int face = 0; face < 6; face++)
      {
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face,
                     mip,
                     (GLint) ToGLGraphicType(s.InternalFormat),
                     mipW,
                     mipH,
                     0,
                     ToGLGraphicType(s.Format),
                     ToGLGraphicType(s.Type),
                     nullptr);
      }
    }
  }

  void GLBackend::CopyCubemapFaceFromFramebuffer(Texture* cubemap,
                                                 int face,
                                                 int mip,
                                                 int width,
                                                 int height,
                                                 Framebuffer* readFb,
                                                 Framebuffer* writeFb)
  {
    StoreFboBindings();

    GLTextureData* gl = cubemap ? GetGLTextureData(cubemap) : nullptr;
    if (gl == nullptr || gl->textureId == 0)
    {
      RestoreFboBindings();
      return;
    }

    if (readFb)
    {
      BindFramebuffer(GL_READ_FRAMEBUFFER, GetGLFramebufferData(readFb)->fboId);
    }
    if (writeFb)
    {
      BindFramebuffer(GL_DRAW_FRAMEBUFFER, GetGLFramebufferData(writeFb)->fboId);
    }

    BindTextureDirect(GL_TEXTURE_CUBE_MAP, gl->textureId, 0);
    glCopyTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, mip, 0, 0, 0, 0, width, height);

    RestoreFboBindings();
  }

  // -----------------------------------------------------------------------
  // Framebuffer resource management
  // -----------------------------------------------------------------------

  void GLBackend::CreateFramebuffer(Framebuffer* fb)
  {
    if (fb == nullptr)
    {
      return;
    }

    auto glData = std::make_shared<GLFramebufferData>();
    glGenFramebuffers(1, &glData->fboId);
    BindFramebuffer(GL_FRAMEBUFFER, glData->fboId);
    fb->m_gpuData = std::move(glData);
    SetDebugLabel(fb);
  }

  void GLBackend::DestroyFramebuffer(Framebuffer* fb)
  {
    GLFramebufferData* gl = fb ? GetGLFramebufferData(fb) : nullptr;
    if (gl == nullptr || gl->fboId == 0)
    {
      return;
    }

    InvalidateFboCache(gl->fboId);
    GLuint id = gl->fboId;
    glDeleteFramebuffers(1, &id);
    fb->m_gpuData.reset();
  }

  void GLBackend::AttachColorTarget(Framebuffer* fb, RenderTargetPtr rt, int attachment, int mip, int layer, int face)
  {
    if (fb == nullptr || rt == nullptr)
    {
      return;
    }

    BindFramebuffer(GL_FRAMEBUFFER, GetGLFramebufferData(fb)->fboId);
    GLenum glAttachment = GL_COLOR_ATTACHMENT0 + attachment;
    GLuint texId        = GetGLTextureData(rt.get())->textureId;

    if (rt->Settings().msaaCount > MsaaSampleCount::x0)
    {
      GLTextureData* glTextureData = GetGLTextureData(rt.get());
      if (glTextureData != nullptr && glTextureData->multisampleSamples > 0)
      {
        // The texture itself holds one sample per pixel, so a framebuffer without samples can draw into it too.
        if (tk_glFramebufferTexture2DMultisampleEXT != nullptr && fb->IsMultiSampled())
        {
          glFramebufferTexture2DMultisampleEXT(GL_FRAMEBUFFER,
                                               glAttachment,
                                               GL_TEXTURE_2D,
                                               texId,
                                               mip,
                                               glTextureData->multisampleSamples);
        }
        else
        {
          // Or simulated: a desktop driver without the extension still gets the plain attachment, so the
          // engine side of the path can be captured and compared against the renderbuffer one.
          glFramebufferTexture2D(GL_FRAMEBUFFER, glAttachment, GL_TEXTURE_2D, texId, mip);
        }
      }
      else
      {
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, glAttachment, GL_RENDERBUFFER, texId);
      }
    }
    else if (face >= 0)
    {
      glFramebufferTexture2D(GL_FRAMEBUFFER, glAttachment, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, texId, mip);
    }
    else if (layer >= 0)
    {
      glFramebufferTextureLayer(GL_FRAMEBUFFER, glAttachment, texId, mip, layer);
    }
    else
    {
      glFramebufferTexture2D(GL_FRAMEBUFFER, glAttachment, GL_TEXTURE_2D, texId, mip);
    }

    SetDrawBuffers(fb);
    CheckFramebufferComplete(fb);
  }

  void GLBackend::DetachColorTarget(Framebuffer* fb, int attachment)
  {
    if (fb == nullptr || GetGLFramebufferData(fb)->fboId == 0)
    {
      return;
    }

    BindFramebuffer(GL_FRAMEBUFFER, GetGLFramebufferData(fb)->fboId);
    GLenum glAttachment = GL_COLOR_ATTACHMENT0 + attachment;
    glFramebufferTexture2D(GL_FRAMEBUFFER, glAttachment, GL_TEXTURE_2D, 0, 0);
    SetDrawBuffers(fb);
  }

  void GLBackend::AttachDepthTarget(Framebuffer* fb, DepthTexturePtr dt)
  {
    if (fb == nullptr || dt == nullptr)
    {
      return;
    }

    BindFramebuffer(GL_FRAMEBUFFER, GetGLFramebufferData(fb)->fboId);
    GLenum attachment = dt->m_stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
    GLTextureData* gl = GetGLTextureData(dt.get());
    if (gl != nullptr && !gl->isRenderbuffer)
    {
      glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, gl->textureId, 0);
    }
    else
    {
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachment, GL_RENDERBUFFER, gl != nullptr ? gl->textureId : 0);
    }

    CheckFramebufferComplete(fb);
  }

  void GLBackend::DetachDepthTarget(Framebuffer* fb)
  {
    if (fb == nullptr || GetGLFramebufferData(fb)->fboId == 0)
    {
      return;
    }

    BindFramebuffer(GL_FRAMEBUFFER, GetGLFramebufferData(fb)->fboId);
    // Detach both possible depth attachment types, in both kinds of attachment object.
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
  }

  void GLBackend::SetDrawBuffers(Framebuffer* fb)
  {
    if (fb == nullptr || GetGLFramebufferData(fb)->fboId == 0)
    {
      return;
    }

    BindFramebuffer(GL_FRAMEBUFFER, GetGLFramebufferData(fb)->fboId);

    GLenum colorAttachments[8] = {GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE};
    int maxAttachment          = -1;

    for (int i = 0; i < Framebuffer::m_maxColorAttachmentCount; i++)
    {
      RenderTargetPtr rt = fb->GetColorAttachment((Framebuffer::Attachment) i);
      if (rt != nullptr && rt->m_gpuData != nullptr)
      {
        colorAttachments[i] = GL_COLOR_ATTACHMENT0 + i;
        maxAttachment       = i;
      }
    }

    if (maxAttachment >= 0)
    {
      glDrawBuffers(maxAttachment + 1, colorAttachments);
    }
    else
    {
      glDrawBuffers(0, nullptr);
    }
  }

  void GLBackend::CheckFramebufferComplete(Framebuffer* fb)
  {
    if (fb == nullptr || GetGLFramebufferData(fb)->fboId == 0)
    {
      return;
    }

    BindFramebuffer(GL_FRAMEBUFFER, GetGLFramebufferData(fb)->fboId);
    GLenum check = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    assert(check == GL_FRAMEBUFFER_COMPLETE && "Framebuffer incomplete");
  }

  void GLBackend::ResolveFramebuffer(FramebufferPtr src, FramebufferPtr dst, const IntArray& attachments)
  {
    const int srcWidth  = src->GetSettings().width;
    const int srcHeight = src->GetSettings().height;
    const int dstWidth  = dst->GetSettings().width;
    const int dstHeight = dst->GetSettings().height;

    for (int atc : attachments)
    {
      using Attachment      = Framebuffer::Attachment;
      Attachment atcEnum    = (Attachment) ((int) Attachment::ColorAttachment0 + atc);

      RenderTargetPtr srcRt = src->GetColorAttachment(atcEnum);
      assert(srcRt && "Trying to resolve a non existing attachment.");

      RenderTargetPtr targetRt = dst->GetColorAttachment(atcEnum);
      if (targetRt == nullptr)
      {
        TextureSettings settings = srcRt->Settings();
        settings.msaaCount       = MsaaSampleCount::x0;
        targetRt                 = MakeNewPtr<RenderTarget>();
        targetRt->ReconstructIfNeeded(srcRt->m_width, srcRt->m_height, &settings);
        dst->SetColorAttachment(atcEnum, targetRt);
      }

      srcRt->m_resolvedTexture = targetRt;

      // Bind after SetColorAttachment, which may have changed framebuffer bindings.
      BindFramebuffer(GL_READ_FRAMEBUFFER, GetGLFramebufferData(src.get())->fboId);
      BindFramebuffer(GL_DRAW_FRAMEBUFFER, GetGLFramebufferData(dst.get())->fboId);

      GLenum attachment = GL_COLOR_ATTACHMENT0 + atc;
      glReadBuffer(attachment);
      glDrawBuffers(1, &attachment);
      glBlitFramebuffer(0, 0, srcWidth, srcHeight, 0, 0, dstWidth, dstHeight, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    // Restore target framebuffer's original draw buffer configuration.
    SetDrawBuffers(dst.get());
  }

  void GLBackend::CopyFramebuffer(FramebufferPtr src, FramebufferPtr dst, GraphicBitFields fields)
  {
    StoreFboBindings();

    uint width  = 0;
    uint height = 0;
    uint srcId  = 0;

    if (src)
    {
      const FramebufferSettings& fbs = src->GetSettings();
      width                          = fbs.width;
      height                         = fbs.height;
      srcId                          = GetGLFramebufferData(src.get())->fboId;
    }

    BindFramebuffer(GL_READ_FRAMEBUFFER, srcId);

    uint destId = 0;
    if (dst)
    {
      dst->ReconstructIfNeeded(width, height);
      destId = GetGLFramebufferData(dst.get())->fboId;
    }
    BindFramebuffer(GL_DRAW_FRAMEBUFFER, destId);

    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, ToGLBitfield(fields), GL_NEAREST);

    RestoreFboBindings();
  }

  void GLBackend::BlitToScreen(FramebufferPtr src) {}

  namespace
  {
    /**
     * True when this driver can time a frame on the gpu.
     *
     * GL ES has no core timer query: GL_TIME_ELAPSED and the entry points that take it belong to
     * GL_EXT_disjoint_timer_query, so a phone needs the extension plus its five functions. Desktop
     * GL resolves the same enum through glad, where it is core 3.3 - the only platform that ever ran
     * this path, and it stays the only one. Probed once, since every frame asks.
     */
    bool IsGpuTimerQuerySupported()
    {
      static int supported = -1;
      if (supported >= 0)
      {
        return supported == 1;
      }

#if defined(TK_ANDROID)
      supported =
          (TK_GL_EXT_disjoint_timer_query != 0 && tk_glGenQueriesEXT != nullptr && tk_glDeleteQueriesEXT != nullptr &&
           tk_glBeginQueryEXT != nullptr && tk_glEndQueryEXT != nullptr && tk_glGetQueryObjectuivEXT != nullptr)
              ? 1
              : 0;
#elif defined(GL_TIME_ELAPSED_EXT)
      supported = (TK_PLATFORM == PLATFORM::TKWindows) ? 1 : 0;
#else
      supported = 0;
#endif
      return supported == 1;
    }
  } // namespace

  void GLBackend::StartTimerQuery()
  {
    // A frame opens the timer more than once - the game renderer wraps the scene path, which opens a
    // pair of its own - and only the outermost pair may measure. Without this the inner pair
    // overwrote the cpu time the outer one had just started from, and the stat came out negative on
    // every frame that nested.
    if (m_timerQueryDepth++ > 0)
    {
      return;
    }

    m_cpuTime = GetElapsedMilliSeconds();

    // The per pass timestamps and this elapsed query interfere on the reference driver: with both open the
    // elapsed result comes back as a fraction of the frame - 1.2 ms for a frame that takes 19. The passes are
    // the measurement while they are on, and their sum is the frame's gpu time, so this reports nothing
    // rather than a wrong number.
    if (m_scopeTiming)
    {
      m_timerQueryWaiting = false;
      m_gpuTime           = Stats::NoRenderTimeMs;
      return;
    }

    // One query is in flight at a time: the previous frame's result is polled below before the next
    // one starts, so a device that answers late reports the frame before last instead of stalling.
    if (!IsGpuTimerQuerySupported() || m_timerQueryActive || m_timerQueryWaiting)
    {
      return;
    }

    if (!m_gpuTimerQuery)
    {
#if defined(TK_ANDROID)
      tk_glGenQueriesEXT(1, &m_gpuTimerQuery);
#else
      glGenQueries(1, &m_gpuTimerQuery);
#endif
    }

#if defined(TK_ANDROID)
    tk_glBeginQueryEXT(GL_TIME_ELAPSED_EXT, m_gpuTimerQuery);
#else
    glBeginQuery(GL_TIME_ELAPSED_EXT, m_gpuTimerQuery);
#endif
    m_timerQueryActive = true;
  }

  void GLBackend::EndTimerQuery()
  {
    if (m_timerQueryDepth == 0)
    {
      return;
    }

    if (--m_timerQueryDepth > 0)
    {
      return;
    }

    m_cpuTime = GetElapsedMilliSeconds() - m_cpuTime;

    if (m_timerQueryActive)
    {
#if defined(TK_ANDROID)
      tk_glEndQueryEXT(GL_TIME_ELAPSED_EXT);
#else
      glEndQuery(GL_TIME_ELAPSED_EXT);
#endif
      m_timerQueryActive  = false;
      m_timerQueryWaiting = true;
    }

    if (!m_timerQueryWaiting)
    {
      return;
    }

    // A disjoint event - a clock change, a power collapse - invalidates the counter. The driver
    // reports it as a flag to read back rather than as an error, and a value taken across one is
    // meaningless.
    GLint disjoint = 0;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    if (disjoint)
    {
      m_timerQueryWaiting = false;
      return;
    }

    GLuint available = 0;
#if defined(TK_ANDROID)
    tk_glGetQueryObjectuivEXT(m_gpuTimerQuery, GL_QUERY_RESULT_AVAILABLE, &available);
#else
    glGetQueryObjectuiv(m_gpuTimerQuery, GL_QUERY_RESULT_AVAILABLE, &available);
#endif

    if (!available)
    {
      // A driver that never answers would keep the query pending for the rest of the run, because a
      // pending query is what blocks the next one from starting. After a few frames the slot is
      // released instead, so the timer either recovers or stays at its last good value.
      if (++m_timerQueryWaited > 4)
      {
        m_timerQueryWaiting = false;
        m_timerQueryWaited  = 0;
      }
      return;
    }

    m_timerQueryWaited = 0;

    GLuint elapsedNs   = 0;
#if defined(TK_ANDROID)
    tk_glGetQueryObjectuivEXT(m_gpuTimerQuery, GL_QUERY_RESULT, &elapsedNs);
#else
    glGetQueryObjectuiv(m_gpuTimerQuery, GL_QUERY_RESULT, &elapsedNs);
#endif

    // A result of all ones - what Mali returns while the counter has no value yet - is not a frame
    // duration, and neither is zero. Keeping the previous number is closer to the truth than
    // reporting four seconds.
    if (elapsedNs == 0u || elapsedNs == 0xFFFFFFFFu)
    {
      m_timerQueryWaiting = false;
      return;
    }

    // Nanoseconds to milliseconds. The floor of one keeps the FPS derived from it finite before the
    // first result arrives.
    m_gpuTime           = glm::max(Stats::NoRenderTimeMs, (float) elapsedNs / 1000000.0f);
    m_timerQueryWaiting = false;
  }

  void GLBackend::GetElapsedTime(float& cpu, float& gpu)
  {
    cpu = m_cpuTime;
    gpu = m_gpuTime;
  }

  void GLBackend::InvalidateFboCache(uint id)
  {
    if (m_currentReadFboId == id)
    {
      m_currentReadFboId = (uint) -1;
    }
    if (m_currentDrawFboId == id)
    {
      m_currentDrawFboId = (uint) -1;
    }
  }

  void GLBackend::BindFramebuffer(uint target, uint id)
  {
    if (target == GL_FRAMEBUFFER)
    {
      if (m_currentReadFboId != id || m_currentDrawFboId != id)
      {
        glBindFramebuffer(GL_FRAMEBUFFER, id);
        m_currentReadFboId = id;
        m_currentDrawFboId = id;
      }
      return;
    }

    if (target == GL_READ_FRAMEBUFFER && m_currentReadFboId != id)
    {
      glBindFramebuffer(GL_READ_FRAMEBUFFER, id);
      m_currentReadFboId = id;
    }

    if (target == GL_DRAW_FRAMEBUFFER && m_currentDrawFboId != id)
    {
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, id);
      m_currentDrawFboId = id;
    }
  }

  void GLBackend::BindTextureDirect(uint target, uint id, uint slot)
  {
    // Past the device's unit count glActiveTexture is an error and the previous unit stays selected,
    // so the bind that follows would land on a texture the shader is already sampling. Dropping the
    // bind keeps the rest of the draw intact; the warning names the slot once so the budget is
    // visible instead of silently corrupting a neighbour.
    if (slot >= (uint) GetMaxTextureUnits())
    {
      if (!m_loggedTextureUnitOverflow)
      {
        m_loggedTextureUnitOverflow = true;
        GetLogger()->Log(LogType::Warning,
                         "Texture slot %u exceeds the %d units this device exposes; the bind is dropped. "
                         "Trim the forward shader's sampler count or raise the target's unit budget.",
                         slot,
                         GetMaxTextureUnits());
      }
      return;
    }

    // Always bind. This used to skip the call when the slot already held the same texture, and that
    // cache could not be trusted: the binding is global GL state, so anything that touches it
    // without going through here - a path that binds a unit directly, the driver itself, a capture
    // tool - leaves the cache claiming a texture is bound while the unit holds another one. The
    // symptom is the worst kind: the pass samples the wrong texture and reads zeroes, with no error
    // anywhere. It cost a debugging session on SSAO, which read a depth of zero on the phone while
    // the same build on the desktop read the real one. One glBindTexture per texture per draw is a
    // driver call in the tens of nanoseconds; correctness is worth more.
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(target, id);
  }

  void GLBackend::BindVAO(uint vao)
  {
    if (m_currentVAO != vao)
    {
      glBindVertexArray(vao);
      m_currentVAO = vao;
    }
  }

  void GLBackend::SetUniform4f(int location, const Vec4& value)
  {
    glUniform4f(location, value.x, value.y, value.z, value.w);
  }

  String GLBackend::GetBackendRendererString()
  {
    const char* renderer = (const char*) glGetString(GL_RENDERER);
    return renderer ? String(renderer) : String("Unknown");
  }

  int GLBackend::GetMaxArrayTextureLayers()
  {
    GLint maxLayers = 0;
    glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &maxLayers);
    return (int) maxLayers;
  }

  int GLBackend::GetMaxTextureUnits()
  {
    if (m_maxTextureUnits < 0)
    {
      // The range glActiveTexture accepts. GL_MAX_TEXTURE_IMAGE_UNITS is the per stage sampler count,
      // which is 16 on many WebGL devices; using it here dropped the forward shader's units 16 and 17
      // (the probe L1 pool and the lightmap) on exactly those devices, while the shader declares 15.
      GLint units = 0;
      glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
      m_maxTextureUnits = units > 0 ? (int) units : 1;
    }
    return m_maxTextureUnits;
  }

  int GLBackend::GetMaxFragmentSamplers()
  {
    if (m_maxFragmentSamplers < 0)
    {
      GLint samplers = 0;
      glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &samplers);
      m_maxFragmentSamplers = samplers > 0 ? (int) samplers : 1;
    }
    return m_maxFragmentSamplers;
  }

  int GLBackend::GetMaxTextureSize()
  {
    if (m_maxTextureSize < 0)
    {
      GLint size = 0;
      glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
      m_maxTextureSize = size > 0 ? (int) size : RHIConstants::MaxTextureSize;
    }
    return m_maxTextureSize;
  }

  void GLBackend::SetSrgbAutoEncoding(bool enable)
  {
#ifdef GL_FRAMEBUFFER_SRGB
    const int glSrgbFlag = GL_FRAMEBUFFER_SRGB;
#elif defined(GL_FRAMEBUFFER_SRGB_EXT)
    const int glSrgbFlag = GL_FRAMEBUFFER_SRGB_EXT;
#else
    const int glSrgbFlag = 0;
#endif

    if constexpr (glSrgbFlag)
    {
      if (enable)
      {
        glEnable(glSrgbFlag);
      }
      else
      {
        glDisable(glSrgbFlag);
      }
    }
  }

  void GLBackend::Finish() { glFinish(); }

  void GLBackend::SetDefaultClearColor(const Vec4& color) { glClearColor(color.x, color.y, color.z, color.w); }

  bool GLBackend::ValidateBackbufferSrgbEncoding()
  {
    BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glViewport(0, 0, (GLsizei) 100, (GLsizei) 100);

    const float testLinear = 0.5f;
    glClearColor(testLinear, testLinear, testLinear, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();

    ubyte rgba[4] = {0, 0, 0, 0};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

    ubyte expected = 188;
    int tolerance  = 2;
    bool matchR    = std::abs((int) rgba[0] - (int) expected) <= tolerance;
    bool matchG    = std::abs((int) rgba[1] - (int) expected) <= tolerance;
    bool matchB    = std::abs((int) rgba[2] - (int) expected) <= tolerance;

    return matchR && matchG && matchB;
  }

  void GLBackend::EnableScissorTest(bool enable)
  {
    if (enable)
    {
      glEnable(GL_SCISSOR_TEST);
    }
    else
    {
      glDisable(GL_SCISSOR_TEST);
    }
  }

  void GLBackend::ReadPixels(int x, int y, int w, int h, GraphicTypes format, GraphicTypes type, void* data)
  {
    // glReadPixels takes its pixels from the READ framebuffer, not necessarily the one the caller set up:
    // passes without a target fall back to the window, the binding is cached, and a read of a render
    // target could quietly return the back buffer - all zeroes - instead. The pass described here is the
    // one the caller bound, so the read is pointed at it explicitly.
    ReadPixels(m_activePassDesc.target.get(), x, y, w, h, format, type, data);
  }

  void GLBackend::ReadPixels(Framebuffer* target,
                             int x,
                             int y,
                             int w,
                             int h,
                             GraphicTypes format,
                             GraphicTypes type,
                             void* data)
  {
    if (target != nullptr)
    {
      BindFramebuffer(GL_READ_FRAMEBUFFER, GetGLFramebufferData(target)->fboId);
    }
    else
    {
      BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }

    // The pixel format of a read is not the internal format a texture is allocated with:
    // GL_DEPTH_COMPONENT24 is not a pixel format at all, and asking for it makes the entire call a
    // GL_INVALID_ENUM that leaves the destination buffer untouched. What comes back then is whatever
    // the caller had, which reads as a depth map of zeroes.
    GLenum readFormat = ToGLGraphicType(format);
    if (format == GraphicTypes::FormatDepth24 || format == GraphicTypes::FormatDepth24Stencil8)
    {
      readFormat = GL_DEPTH_COMPONENT;
    }

    glReadPixels(x, y, w, h, readFormat, ToGLGraphicType(type), data);
  }

  namespace
  {
    /** One read in flight: the buffer object holding the pixels, and the fence that says they landed. */
    struct AsyncRead
    {
      GLuint pbo   = 0;
      GLsync fence = nullptr;
      size_t bytes = 0;
    };

    /** Bytes per pixel of a read, from the pixel format and the channel type it asks for. */
    size_t PixelByteSize(GraphicTypes format, GraphicTypes type)
    {
      size_t channels = 4;
      switch (format)
      {
        case GraphicTypes::FormatRed:
        case GraphicTypes::FormatDepth24:
          channels = 1;
          break;
        case GraphicTypes::FormatRG:
          channels = 2;
          break;
        case GraphicTypes::FormatRGB:
          channels = 3;
          break;
        default:
          channels = 4;
          break;
      }

      // A depth read is asked for as floats or as unsigned bytes, never as half floats, so the type switch only
      // has to cover what the formats here can be paired with.
      size_t perChannel = 1;
      switch (type)
      {
        case GraphicTypes::TypeHalfFloat:
          perChannel = 2;
          break;
        case GraphicTypes::TypeFloat:
          perChannel = 4;
          break;
        default:
          perChannel = 1;
          break;
      }

      return channels * perChannel;
    }
  } // namespace

  bool GLBackend::SupportsAsyncReadPixels() const
  {
    // Both GL paths carry the pair. WebGL 2 has no buffer mapping - glMapBufferRange is not exposed, and
    // emscripten's emulation of it rejects GL_MAP_READ_BIT - but it does have sync objects and
    // getBufferSubData, which is all a read that lands a frame later needs: the fence says when the
    // transfer is done and the copy out of the pack buffer then runs on data that is already there.
    // EndReadPixels takes the mapping path on the desktop and the copy path on the web.
    return true;
  }

  void* GLBackend::BeginReadPixels(int x, int y, int w, int h, GraphicTypes format, GraphicTypes type)
  {
    if (!SupportsAsyncReadPixels() || w <= 0 || h <= 0)
    {
      return nullptr;
    }

    GLenum readFormat = ToGLGraphicType(format);
    if (format == GraphicTypes::FormatDepth24 || format == GraphicTypes::FormatDepth24Stencil8)
    {
      readFormat = GL_DEPTH_COMPONENT;
    }

    const size_t bytes = (size_t) w * (size_t) h * PixelByteSize(format, type);
    if (bytes == 0)
    {
      return nullptr;
    }

    // The read framebuffer rule is the same as the blocking path above: the target is the one the caller bound,
    // not necessarily the window.
    if (m_activePassDesc.target != nullptr)
    {
      BindFramebuffer(GL_READ_FRAMEBUFFER, GetGLFramebufferData(m_activePassDesc.target.get())->fboId);
    }
    else
    {
      BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }

    AsyncRead* read = new AsyncRead();
    read->bytes     = bytes;

    glGenBuffers(1, &read->pbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, read->pbo);
    glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr) bytes, nullptr, GL_STREAM_READ);

    // The null data pointer is the whole trick: with a buffer bound as the pack target the pixels are written
    // by the GPU into the buffer object, and the call returns without waiting for them. With a client pointer
    // there is nowhere for them to go but memory the CPU is about to touch, which is what forces the wait.
    glReadPixels(x, y, w, h, readFormat, ToGLGraphicType(type), nullptr);

    read->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

    // Submit the read and its fence now instead of leaving them in the command buffer until this frame's
    // next draw: the transfer then runs while the rest of the frame is drawn, which is the point of
    // starting it here. The zero timeout poll in EndReadPixels would flush them too, but only at the
    // moment it runs, which is a frame too late to overlap anything.
    glFlush();

    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

    if (read->fence == nullptr)
    {
      // Without a fence there is no way to tell when the pixels are there, so the read is given up rather than
      // handed to the caller as if it were pollable.
      TK_ERR("GLBackend::BeginReadPixels - the fence could not be created, the read is dropped.");
      glDeleteBuffers(1, &read->pbo);
      SafeDel(read);
      return nullptr;
    }

    return read;
  }

  bool GLBackend::EndReadPixels(void* handle, void* data)
  {
    AsyncRead* read = static_cast<AsyncRead*>(handle);
    if (read == nullptr)
    {
      return true;
    }

    if (data != nullptr)
    {
      // A zero timeout is the point of the whole path: waiting here would be exactly the stall the asynchronous
      // read exists to avoid. Still in flight is a legitimate answer, not an error.
      const GLenum state = glClientWaitSync(read->fence, GL_SYNC_FLUSH_COMMANDS_BIT, 0);
      if (state == GL_TIMEOUT_EXPIRED || state == GL_WAIT_FAILED)
      {
        return false;
      }

      glBindBuffer(GL_PIXEL_PACK_BUFFER, read->pbo);
#ifdef TK_WEB
      // WebGL 2 has no buffer mapping, so the pixels are copied out of the pack buffer instead of mapped. The
      // fence above has already said the transfer landed, so this copies data that is in the buffer and does
      // not wait for the GPU. The entry point is missing from emscripten's GLES headers (the binding itself
      // exists), hence the declaration at the top of this file.
      glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr) read->bytes, data);
#else
      void* mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr) read->bytes, GL_MAP_READ_BIT);
      if (mapped != nullptr)
      {
        memcpy(data, mapped, read->bytes);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
      }
      else
      {
        TK_ERR("GLBackend::EndReadPixels - the finished read could not be mapped, the pixels are lost.");
      }
#endif
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }

    glDeleteSync(read->fence);
    glDeleteBuffers(1, &read->pbo);
    SafeDel(read);
    return true;
  }

  bool GLBackend::UsesMultisampledRenderToTexture() const
  {
    // The extension where the driver has it; TK_MSRT forces the path anyway so a desktop capture can show the
    // engine side of it. Read once: the two never agree within a process.
    static const bool enabled = []() -> bool
    {
      const char* forced = std::getenv("TK_MSRT");
      if (forced != nullptr && forced[0] == '1')
      {
        return true;
      }

      return tk_glFramebufferTexture2DMultisampleEXT != nullptr;
    }();

    return enabled;
  }

  void GLBackend::BlitDepth(Framebuffer* src, Framebuffer* dst)
  {
    // The destination only has to carry a depth attachment, and the engine default one is a renderbuffer
    // with no texture behind it, so a texture is not required there.
    if (src == nullptr || dst == nullptr || src->GetDepthTexture() == nullptr)
    {
      return;
    }

    const FramebufferSettings& srcSet = src->GetSettings();
    const FramebufferSettings& dstSet = dst->GetSettings();

    // A multisampled source is resolved, not scaled: GL ES 3.0 allows such a blit only when the two
    // rectangles are the same size, and it is what the occlusion grid uses this for - the frame's depth
    // is copied into a single sample texture of the same size. A depth blit is also restricted to
    // matching depth formats, which the caller sets up.
    const bool srcMultiSampled        = src->IsMultiSampled();
    if (srcMultiSampled && (srcSet.width != dstSet.width || srcSet.height != dstSet.height))
    {
      TK_ERR("BlitDepth: a multisampled depth can only be resolved one to one. Source %dx%d, destination %dx%d.",
             srcSet.width,
             srcSet.height,
             dstSet.width,
             dstSet.height);
      return;
    }

    // The destination is usually a depth only framebuffer, whose draw buffer state still names a color
    // attachment it does not have. Setting the draw buffers explicitly keeps a blit into it independent
    // of that state. This binds the framebuffer as a whole, so it comes before the read binding.
    SetDrawBuffers(dst);
    BindFramebuffer(GL_READ_FRAMEBUFFER, GetGLFramebufferData(src)->fboId);
    BindFramebuffer(GL_DRAW_FRAMEBUFFER, GetGLFramebufferData(dst)->fboId);

    // Depth only, nearest: filter modes are not a choice for depth, and an average would land in the
    // middle of the geometry instead of on the occluder.
    glBlitFramebuffer(0,
                      0,
                      srcSet.width,
                      srcSet.height,
                      0,
                      0,
                      dstSet.width,
                      dstSet.height,
                      GL_DEPTH_BUFFER_BIT,
                      GL_NEAREST);

    // Both bindings still hold the framebuffers the blit used - the read one is the source, not the
    // destination - so the cache is set to what is actually bound.
    m_currentReadFboId = GetGLFramebufferData(src)->fboId;
    m_currentDrawFboId = GetGLFramebufferData(dst)->fboId;
  }

  void GLBackend::UpdateTextureSubRegion(Texture* tex, int x, int y, int w, int h, const void* data)
  {
    GLTextureData* gl = tex ? GetGLTextureData(tex) : nullptr;
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }

    const TextureSettings& s = tex->Settings();
    BindTextureDirect(ToGLGraphicType(s.Target), gl->textureId, 0);
    glTexSubImage2D(ToGLGraphicType(s.Target), 0, x, y, w, h, ToGLGraphicType(s.Format), ToGLGraphicType(s.Type), data);
  }

  namespace
  {
    /**
     * Timestamp queries for the per pass gpu times.
     *
     * One call path for both platforms: TKOpenGL loads the entry points by name and falls back from the
     * EXT spelling to the core one, so the same pointers are the phone's glQueryCounterEXT and the
     * desktop's glQueryCounter. A backend that could not load them reports no support instead of
     * measuring nothing.
     */
    bool HasTimestampQueries() { return tk_glQueryCounterEXT != nullptr && tk_glGetQueryObjectui64vEXT != nullptr; }

    void GenScopeQueries(int count, GLuint* ids)
    {
#if defined(TK_ANDROID)
      tk_glGenQueriesEXT(count, ids);
#else
      glGenQueries(count, ids);
#endif
    }

    void WriteTimestamp(GLuint id) { tk_glQueryCounterEXT(id, GL_TIMESTAMP_EXT); }

    bool IsTimestampAvailable(GLuint id)
    {
      // The core call, not the EXT one: GL_QUERY_RESULT_AVAILABLE is the same enum in both, and the
      // core entry point is the one every platform has - the EXT spelling is null on a desktop
      // context that does not list EXT_disjoint_timer_query, which is exactly where the timestamp
      // itself still resolves.
      GLuint available = 0;
      glGetQueryObjectuiv(id, GL_QUERY_RESULT_AVAILABLE, &available);
      return available != 0;
    }

    uint64 ReadTimestamp(GLuint id)
    {
      GLuint64 value = 0;
      tk_glGetQueryObjectui64vEXT(id, GL_QUERY_RESULT_EXT, &value);
      return (uint64) value;
    }

    /** Two query ids for a scope, taken from the pool or generated when it has fewer than two. */
    void AcquireScopeQueries(std::vector<uint>& pool, uint& begin, uint& end)
    {
      if (pool.size() >= 2)
      {
        end = pool.back();
        pool.pop_back();
        begin = pool.back();
        pool.pop_back();
        return;
      }

      GLuint ids[2] = {0, 0};
      GenScopeQueries(2, ids);
      begin = ids[0];
      end   = ids[1];
    }
  } // namespace

  bool GLBackend::SetGpuScopeTiming(bool enable)
  {
    m_scopeTiming = enable && HasTimestampQueries();
    return m_scopeTiming;
  }

  void GLBackend::PushDebugGroup(StringView name)
  {
    if (glPushGroupMarkerEXT != nullptr)
    {
      glPushGroupMarkerEXT(-1, name.data());
    }

    if (!m_scopeTiming)
    {
      return;
    }

    uint begin = 0, end = 0;
    AcquireScopeQueries(m_scopeQueryPool, begin, end);

    // A timestamp, not an interval: GL ES allows one GL_TIME_ELAPSED query at a time and the passes
    // nest, while any number of timestamp counters can be in flight at once.
    WriteTimestamp(begin);
    m_scopeRecorded.push_back({String(name), begin, end, m_scopeFrame, !m_scopeOpen.empty()});
    m_scopeOpen.push_back({begin});
  }

  void GLBackend::PopDebugGroup()
  {
    if (glPopGroupMarkerEXT != nullptr)
    {
      glPopGroupMarkerEXT();
    }

    if (!m_scopeTiming || m_scopeOpen.empty())
    {
      return;
    }

    const uint beginQuery = m_scopeOpen.back().beginQuery;
    m_scopeOpen.pop_back();

    for (auto it = m_scopeRecorded.rbegin(); it != m_scopeRecorded.rend(); ++it)
    {
      if (it->beginQuery == beginQuery)
      {
        WriteTimestamp(it->endQuery);
        break;
      }
    }
  }

  void GLBackend::ResolveGpuScopes()
  {
    if (!m_scopeTiming)
    {
      return;
    }

    // This frame's pairs join the ones still waiting; the pairs read now were written a frame or more
    // ago, so the read never waits on work that has only just been submitted.
    m_scopeInFlight.insert(m_scopeInFlight.end(), m_scopeRecorded.begin(), m_scopeRecorded.end());
    m_scopeRecorded.clear();
    m_scopeFrame++;

    // A device answers a timestamp within a few frames. Anything older than that is not coming, and
    // holding its queries would only starve the pool.
    constexpr uint maxAgeInFrames = 120;

    for (size_t i = 0; i < m_scopeInFlight.size();)
    {
      GpuScopeRecord& record = m_scopeInFlight[i];

      if (!IsTimestampAvailable(record.endQuery))
      {
        if (m_scopeFrame - record.frame > maxAgeInFrames)
        {
          m_scopeQueryPool.push_back(record.beginQuery);
          m_scopeQueryPool.push_back(record.endQuery);
          m_scopeInFlight.erase(m_scopeInFlight.begin() + i);
          continue;
        }

        ++i;
        continue;
      }

      const uint64 beginTime = ReadTimestamp(record.beginQuery);
      const uint64 endTime   = ReadTimestamp(record.endQuery);

      if (endTime > beginTime)
      {
        Stats::SetPassGpuMs(record.name, (float) ((endTime - beginTime) / 1000000.0), record.nested, record.frame);
      }

      m_scopeQueryPool.push_back(record.beginQuery);
      m_scopeQueryPool.push_back(record.endQuery);
      m_scopeInFlight.erase(m_scopeInFlight.begin() + i);
    }
  }

  void GLBackend::SetDebugLabel(Texture* tex)
  {
    if (!HasObjectLabel() || tex == nullptr || tex->m_label.empty())
    {
      return;
    }
    GLTextureData* gl = GetGLTextureData(tex);
    if (gl == nullptr || gl->textureId == 0)
    {
      return;
    }
    const GLenum identifier = gl->isRenderbuffer ? GL_RENDERBUFFER : GL_TEXTURE;
    SetObjectLabel(identifier, gl->textureId, (GLsizei) tex->m_label.size(), tex->m_label.data());
  }

  void GLBackend::SetDebugLabel(Framebuffer* fb)
  {
    if (!HasObjectLabel() || fb == nullptr || fb->m_label.empty())
    {
      return;
    }
    GLFramebufferData* gl = GetGLFramebufferData(fb);
    if (gl == nullptr || gl->fboId == 0)
    {
      return;
    }
    SetObjectLabel(GL_FRAMEBUFFER, gl->fboId, (GLsizei) fb->m_label.size(), fb->m_label.data());
  }

  bool GLBackend::SupportsFloatTextureLinearFilter() { return TK_GL_OES_texture_float_linear != 0; }

  bool GLBackend::IsDepthClampSupported() { return TK_GL_EXT_depth_clamp != 0; }

  void* GLBackend::GetNativeTextureHandle(Texture* tex)
  {
    GLTextureData* gl = tex ? GetGLTextureData(tex) : nullptr;
    return gl ? (void*) (intptr_t) gl->textureId : nullptr;
  }

} // namespace ToolKit
