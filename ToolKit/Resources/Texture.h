/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "IGraphicsBackend.h"
#include "Resource.h"
#include "ResourceManager.h"
#include "Types.h"

namespace ToolKit
{

  struct TextureSettings
  {
    GraphicTypes Target         = GraphicTypes::Target2D;
    GraphicTypes WarpS          = GraphicTypes::UVRepeat;
    GraphicTypes WarpT          = GraphicTypes::UVRepeat;
    GraphicTypes WarpR          = GraphicTypes::UVRepeat;
    GraphicTypes MinFilter      = GraphicTypes::SampleNearest;
    GraphicTypes MagFilter      = GraphicTypes::SampleNearest;
    GraphicTypes InternalFormat = GraphicTypes::FormatRGBA16F;
    GraphicTypes Format         = GraphicTypes::FormatRGBA;
    GraphicTypes Type           = GraphicTypes::TypeFloat;
    MsaaSampleCount msaaCount   = MsaaSampleCount::x0; //!< MSAA Render target is created if this is grater than x0.
    int Layers                  = 0;     //!< Number of layers that this texture have if this is a texture array.
    int Depth                   = 0;     //!< Number of slices when Target is Target3D.
    bool GenerateMipMap         = false; //!< Generates mipmaps for the texture automatically.
    bool SwizzleAlphaToOne      = false; //!< Sets the alpha channel to 1.0 when sampled from the texture.

    /**
     * Compares the settings field by field, not byte for byte. Trailing padding is never assigned, so a byte
     * comparison can report two copies that agree in every field as different - and a render target that
     * reconstructs itself on that comparison replaces its gpu texture under a handle already handed out.
     */
    bool operator==(const TextureSettings& other) const
    {
      return Target == other.Target && WarpS == other.WarpS && WarpT == other.WarpT && WarpR == other.WarpR &&
             MinFilter == other.MinFilter && MagFilter == other.MagFilter && InternalFormat == other.InternalFormat &&
             Format == other.Format && Type == other.Type && msaaCount == other.msaaCount && Layers == other.Layers &&
             Depth == other.Depth && GenerateMipMap == other.GenerateMipMap &&
             SwizzleAlphaToOne == other.SwizzleAlphaToOne;
    }

    bool operator!=(const TextureSettings& other) const { return !(*this == other); }
  };

  // Texture
  //////////////////////////////////////////

  class TK_API Texture : public Resource
  {
   public:
    TKDeclareClass(Texture, Resource);

    Texture();
    Texture(const String& file);
    virtual ~Texture();
    virtual void NativeConstruct(StringView label);
    virtual void NativeConstruct(int widht, int height, const TextureSettings& settings, StringView label = "");

    void Load() override;
    void Init(bool flushClientSideArray = false) override;
    void UnInit() override;

    /** Returns texture settings struct. */
    const TextureSettings& Settings();

    /** Sets the settings for the texture. Does not cause a re init. */
    void Settings(const TextureSettings& settings);

    /**
     * Applies current m_settings to the GPU resource (filter, wrap modes), or the passed ones after
     * storing them.
     *
     * Public, because a texture that is already initialized can still need its sampler state
     * restated: a pass that samples packed data - the normal and the linear depth in one target, for
     * instance - has to know whether the fetch is a texel or a blend of four, and it cannot ask the
     * producer to have got it right.
     */
    void ApplyTextureSettings(const TextureSettings& settings);

    /** Calculates the required number of mip levels. Mip levels not necessarily exist. */
    int CalculateMipmapLevels();

    /** Generate mip maps for the texture. */
    void GenerateMipMaps();

    /** Returns if the texture is multi sampled. */
    bool IsMultiSampled();

    /** Returns resolved texture if multi sampled and resolved texture exists, otherwise nullptr. */
    TexturePtr GetResolvedTexture();

   protected:
    /** Removes image data. */
    virtual void Clear();

    /**
     * Decodes a KTX2 container into either block compressed levels or, when the backend can not
     * upload any compressed format, plain RGBA8 in m_image.
     */
    void LoadKtx2(const ubyte* data, size_t size);

    /**
     * Bytes the GPU resource occupies, before the per-target multipliers UnInit applies (MSAA
     * samples, array layers, cube faces).
     */
    uint64 GetGpuDataSize() const;

   public:
    GpuResourceDataPtr m_gpuData;
    int m_width                         = 0;
    int m_height                        = 0;
    uint8* m_image                      = nullptr;
    float* m_imagef                     = nullptr;

    /** Block format of m_compressedLevels. None means the pixels live in m_image. */
    CompressedFormat m_compressedFormat = CompressedFormat::None;

    /** GPU ready mip levels of a block compressed texture, largest first. A CPU side mirror of m_image. */
    std::vector<TextureLevel> m_compressedLevels;

    /** Number of channels (r, g, b, a) for loaded images. */
    int m_numChannels = 0;

    /** Debug label which appears in the gpu debuggers. */
    String m_label;

    /** If an msaa texture is created, resolved single sample texture is assigned to this texture. */
    TexturePtr m_resolvedTexture;

   protected:
    TextureSettings m_settings;
  };

  // DepthTexture
  //////////////////////////////////////////

  class TK_API DepthTexture : public Texture
  {
   public:
    TKDeclareClass(DepthTexture, Texture);

   public:
    DepthTexture();
    ~DepthTexture() override;

    void Load() override;
    void Init(int width, int height, bool stencil, MsaaSampleCount multiSample = MsaaSampleCount::x0);
    void UnInit() override;

    /** Returns depth buffer format in use. */
    GraphicTypes GetDepthFormat();

   protected:
    /** UnInit the texture. */
    void Clear() override;

    /** Returns unit data size for the current format. */
    int GetFormatSize();

   public:
    /** States if the depth texture is constructed with stencil. */
    bool m_stencil = false;
  };

  // DataTexture
  //////////////////////////////////////////

  class TK_API DataTexture : public Texture
  {
   public:
    TKDeclareClass(DataTexture, Texture);

   public:
    void Load() override;
    void Init(void* data);
    void Map(void* data);
    void UnInit() override;
  };

  // CubeMap
  //////////////////////////////////////////

  /**
   * This class serve as a texture loader for 6 images from the disk, or consumes a runtime generated Cube Map render
   * target to represent the results fo render to cube map operations.
   */
  class TK_API CubeMap : public Texture
  {
   public:
    TKDeclareClass(CubeMap, Texture);

   public:
    CubeMap();
    CubeMap(const String& file);
    virtual ~CubeMap();

    /**
     * Takes the ownership of a render target. Simply to use the render to cube map results as cube map.
     * @param cubeMapTarget is the cube map render target to be consumed. It can be safely destroyed after consumed.
     */
    void Consume(RenderTargetPtr cubeMapTarget);

    /**
     * Loads 6 images for each face of the cube map. First file name must have postfix px, and the rest must have nx,
     * py, ny, pz, nz for each corresponding face.
     * Before calling this function, make sure the file name is set. For example: SetFile("examplepx.png").
     */
    void Load() override;

    /**
     * Creates the required gpu buffer for RGBA UByte cube map images.
     */
    void Init(bool flushClientSideArray = false) override;

    /** Releases allocated resources. */
    void UnInit() override;

    /** Size of a texture that will hold the cube map in equirectengular projection. */
    UVec2 GetEquiRectengularMapSize() { return UVec2(m_width * 4, m_height * 2); }

    /**
     * Skip the 0'th level to preserve the image and allocate storage for rest of the mip levels.
     * Usually used to read mip levels from the disk for Irradiance cache maps.
     */
    void AllocateMipMapStorage();

   protected:
    /** Free the image data for each face. */
    void Clear() override;

   public:
    /** 6 images for each face of the cube map. */
    std::vector<uint8*> m_images;
    /** If this cube map is consumed from a render target, this will hold the render target. */
    RenderTargetPtr m_consumedRT;
  };

  // Hdri
  //////////////////////////////////////////

  class TK_API Hdri : public Texture
  {
   public:
    TKDeclareClass(Hdri, Texture);

   public:
    Hdri();
    explicit Hdri(const String& file);
    virtual ~Hdri();

    void Load() override;
    void Init(bool flushClientSideArray = false) override;
    void UnInit() override;

    /** Try to load or generate irradiance caches. Cubemap has to be loaded. */
    void LoadOrGenerateIrradianceCaches();

    /** Loads baked irradiance caches. Make sure this called from render thread. Use render task. */
    void LoadIrradianceCaches(class Renderer* renderer);

    /**
     * Generates irradiance caches for the m_cubemap.
     * By default, equirectengular image is converted to cubemap bot no irradiance cache is generated.
     * However to use this image in an environment component, irradiance caches must be generated.
     * Make sure this called from render thread. Use render task.
     */
    void GenerateIrradianceCaches(class Renderer* renderer);

    /**
     * Builds the pre-filtered specular chain and nothing else.
     *
     * A local environment volume is a reflection source: the forward shader samples its specular
     * cubemap and never its irradiance one, so capturing a probe has no reason to pay for the
     * diffuse convolution. The sky needs both, which is why the two halves are split.
     * Make sure this called from render thread. Use render task.
     */
    void GenerateSpecularEnvCache(class Renderer* renderer);

    /** Returns the environment map baked file name without mip level post fix. */
    String GenerateBakedEnvironmentFileBaseName();
    /** Returns diffuse irradiance file name for the given hdri image. */
    String ToDiffuseIrradianceFileName(const String& file);
    /** Returns specular irradiance file name for the given hdri image. */
    String ToSpecularIrradianceFileName(const String& file);

    /** Checks the cache files, if they exist, assign them to cache file fields. */
    void TrySettingCacheFiles(const String& baseName);

   public:
    /** If set to true, upon initialize, generates irradiance caches for the m_cubemap. */
    bool m_generateIrradianceCaches = false;

    /** Indicates there is a task to initiate the hdri. */
    bool m_waitingForInit           = false;

    CubeMapPtr m_cubemap            = nullptr;
    CubeMapPtr m_specularEnvMap     = nullptr;
    CubeMapPtr m_diffuseEnvMap      = nullptr;

    String _diffuseBakeFile;  //!< If not null, init will try to look up baked environment maps.
    String _specularBakeFile; //!< If not null, init will try to look up baked environment maps.
  };

  // RenderTarget
  //////////////////////////////////////////

  class TK_API RenderTarget : public Texture
  {
   public:
    TKDeclareClass(RenderTarget, Texture);

   public:
    RenderTarget();
    virtual ~RenderTarget();

    void Load() override;
    void Init(bool flushClientSideArray = false) override;
    void Reconstruct(int width, int height, const TextureSettings& settings);
    void ReconstructIfNeeded(int width, int height, const TextureSettings* settings = nullptr);
  };

  // TextureManager
  //////////////////////////////////////////

  class TK_API TextureManager : public ResourceManager
  {
   public:
    TextureManager();
    virtual ~TextureManager();

    void Init() override;
    bool CanStore(ClassMeta* Class) override;
    String GetDefaultResource(ClassMeta*) override;
    TexturePtr GetDefaultAOTexture() const;
    TexturePtr GetBlackTexture() const;

   private:
    TexturePtr m_defaultAOTexture;
    TexturePtr m_blackTexture;
  };

} // namespace ToolKit
