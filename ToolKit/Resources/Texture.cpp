/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Texture.h"

#include "DirectionComponent.h"
#include "EngineSettings.h"
#include "FileManager.h"
#include "FullQuadPass.h"
#include "IGraphicsBackend.h"
#include "Image.h"
#include "Ktx2Texture.h"
#include "Logger.h"
#include "Material.h"
#include "RenderSystem.h"
#include "Renderer.h"
#include "Shader.h"
#include "Stats.h"
#include "ToolKit.h"

#include <glm/gtc/packing.hpp>

#include <cstdlib>
#include <cstring>

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    /**
     * Picks the first format the backend offers that can hold the texture's channels.
     *
     * BC1 and ETC2_RGB have no alpha, so an alpha carrying texture skips them. The backend's list is
     * already in preference order, which is why this does not rank anything itself.
     */
    CompressedFormat ChooseCompressedFormat(const std::vector<CompressedFormat>& supported, bool hasAlpha)
    {
      for (CompressedFormat format : supported)
      {
        switch (format)
        {
          case CompressedFormat::BC1:
          case CompressedFormat::ETC2_RGB:
            if (!hasAlpha)
            {
              return format;
            }
            break;
          case CompressedFormat::BC3:
          case CompressedFormat::BC7:
          case CompressedFormat::ETC2_RGBA:
          case CompressedFormat::ASTC_4x4:
            return format;
          default:
            // BC5 carries two channels; it is a normal map target, never a general one.
            break;
        }
      }

      return CompressedFormat::None;
    }
  } // namespace

  // Texture
  //////////////////////////////////////////

  TKDefineClass(Texture, Resource);

  Texture::Texture()
  {
    m_settings = {
        GraphicTypes::Target2D,
        GraphicTypes::UVRepeat,
        GraphicTypes::UVRepeat,
        GraphicTypes::UVRepeat,
        GraphicTypes::SampleLinearMipmapLinear,
        GraphicTypes::SampleLinear,
        GraphicTypes::FormatSRGB8_A8,
        GraphicTypes::FormatRGBA,
        GraphicTypes::TypeUnsignedByte,
        MsaaSampleCount::x0,
        -1,  // Layers
        0,   // Depth (3D only)
        true // GenerateMipMap
    };
  }

  Texture::Texture(const String& file) : Texture() { SetFile(file); }

  void Texture::NativeConstruct(StringView label)
  {
    Super::NativeConstruct();
    m_label.assign(label.data(), label.size());
  }

  void Texture::NativeConstruct(int width, int height, const TextureSettings& settings, StringView label)
  {
    Super::NativeConstruct();

    m_width    = width;
    m_height   = height;
    m_settings = settings;
    m_label.assign(label.data(), label.size());
  }

  Texture::~Texture()
  {
    UnInit();
    Clear();
  }

  void Texture::Load()
  {
    if (m_loaded)
    {
      return;
    }

    // A reload (Material::MakeSureItsDataTexture asks for one when the settings change) must not
    // stack a second copy of the pixels on top of the first.
    Clear();

    if (m_settings.Type == GraphicTypes::TypeFloat || m_settings.Type == GraphicTypes::TypeHalfFloat)
    {
      if ((m_imagef = GetFileManager()->GetHdriFile(GetFile(), &m_width, &m_height, &m_numChannels, 4)))
      {
        m_loaded = true;
      }
      return;
    }

    std::vector<ubyte> file;
    if (!GetFileManager()->ReadFileBuffer(GetFile(), file))
    {
      return;
    }

    // KTX2 before stb_image: the container is not an image format stb knows, and going through one
    // byte reader keeps the pak and the loose-file paths on the same code.
    if (IsKtx2Data(file.data(), file.size()))
    {
      LoadKtx2(file.data(), file.size());
      return;
    }

    if ((m_image = ImageLoadFromMemory(file.data(), (int) file.size(), &m_width, &m_height, &m_numChannels, 4)))
    {
      m_loaded = true;
    }
  }

  void Texture::LoadKtx2(const ubyte* data, size_t size)
  {
    Ktx2Info info;
    if (!Ktx2ReadInfo(data, size, info))
    {
      return;
    }

    m_width                 = info.Width;
    m_height                = info.Height;
    m_numChannels           = info.HasAlpha ? 4 : 3;

    // The backend answers with what it can upload. An empty list means plain RGBA8, which is what
    // the null backend of the tools answers, and Vulkan until it grows a compressed upload path.
    CompressedFormat format = CompressedFormat::None;
    if (IGraphicsBackend* backend = GetBackend_noexcep())
    {
      format = ChooseCompressedFormat(backend->GetSupportedCompressedFormats(), info.HasAlpha);
    }

    if (format != CompressedFormat::None && Ktx2Transcode(data, size, format, m_compressedLevels))
    {
      m_compressedFormat = format;
      m_loaded           = true;

      // One line per container, next to the "Shader in compile" spam: without it there is no way to
      // tell a texture that came out of the pak as compressed data from one that quietly fell back.
      TK_LOG("KTX2 '%s': %dx%d, %d level(s), format %d.",
             GetFile().c_str(),
             m_width,
             m_height,
             (int) m_compressedLevels.size(),
             (int) format);
      return;
    }

    std::vector<TextureLevel> decoded;
    if (!Ktx2DecodeRgba8(data, size, decoded) || decoded.empty())
    {
      return;
    }

    // Only the base level: for a plain texture the GL side regenerates the chain exactly as it does
    // for a PNG, so the other levels would be thrown away anyway.
    const TextureLevel& base = decoded.front();
    m_image                  = (uint8*) std::malloc(base.Data.size());
    if (m_image == nullptr)
    {
      TK_ERR("KTX2: out of memory while decoding '%s'.", GetFile().c_str());
      return;
    }

    std::memcpy(m_image, base.Data.data(), base.Data.size());
    m_loaded = true;
  }

  void Texture::Init(bool flushClientSideArray)
  {
    if (m_initiated)
    {
      return;
    }

    // Sanity checks
    if ((m_image == nullptr && m_imagef == nullptr && m_compressedLevels.empty()))
    {
      assert(0 && "No texture data.");
      return;
    }

    if (m_width <= 0 || m_height <= 0)
    {
      assert(0 && "Zero texture size.");
      return;
    }

    assert(m_gpuData == nullptr && "Texture already initialized.");

    IGraphicsBackend* backend = GetRenderSystem()->GetBackend();
    assert(backend && "Graphics backend not available during Texture::Init");

    backend->CreateTexture(this);
    backend->ApplyTextureSettings(this);
    Stats::AddVRAMUsageInBytes(GetGpuDataSize());

    // A block compressed upload already carries the mip chain the encoder wrote. Generating one on
    // the GPU is unnecessary there, and glGenerateMipmap on these formats is driver dependent.
    if (m_settings.GenerateMipMap && m_compressedLevels.empty())
    {
      backend->GenerateMipmaps(this);
    }

    if (flushClientSideArray)
    {
      Clear();
    }

    m_initiated = true;
  }

  void Texture::UnInit()
  {
    if (m_gpuData == nullptr || !m_initiated)
    {
      return;
    }

    uint64 pixelCount = (uint64) m_width * (uint64) m_height;

    // A texture can outlive the engine when an application static or global keeps a reference
    // to it. In that case the backend is already gone and there is nothing left to destroy.
    if (IGraphicsBackend* backend = GetBackend_noexcep())
    {
      backend->DestroyTexture(this);
    }

    // VRAM accounting
    const uint64 gpuBytes = GetGpuDataSize();
    if (m_settings.Target == GraphicTypes::Target2D)
    {
      int msaaScale = m_settings.msaaCount > MsaaSampleCount::x0 ? (int) m_settings.msaaCount : 1;
      Stats::RemoveVRAMUsageInBytes(gpuBytes * msaaScale);
    }
    else if (m_settings.Target == GraphicTypes::Target2DArray)
    {
      assert(m_settings.Layers > 0 && "Layer count must be greater than 0");
      Stats::RemoveVRAMUsageInBytes(gpuBytes * m_settings.Layers);
    }
    else if (m_settings.Target == GraphicTypes::Target3D)
    {
      assert(m_settings.Depth > 0 && "Depth must be greater than 0");
      Stats::RemoveVRAMUsageInBytes(gpuBytes * m_settings.Depth);
    }
    else if (m_settings.Target == GraphicTypes::TargetCubeMap)
    {
      Stats::RemoveVRAMUsageInBytes(gpuBytes * 6);
    }

    m_initiated = false;
  }

  const TextureSettings& Texture::Settings() { return m_settings; }

  void Texture::Settings(const TextureSettings& settings) { m_settings = settings; }

  int Texture::CalculateMipmapLevels()
  {
    int maxDimension = glm::max(m_width, m_height);
    int mipLevels    = glm::log2(maxDimension) + 1;

    return mipLevels;
  }

  void Texture::GenerateMipMaps()
  {
    if (IGraphicsBackend* backend = GetRenderSystem()->GetBackend())
    {
      backend->GenerateMipmaps(this);
    }
  }

  bool Texture::IsMultiSampled() { return m_settings.msaaCount > MsaaSampleCount::x0; }

  TexturePtr Texture::GetResolvedTexture()
  {
    return m_resolvedTexture != nullptr && IsMultiSampled() ? m_resolvedTexture : nullptr;
  }

  void Texture::Clear()
  {
    ImageFree(m_image);
    ImageFree(m_imagef);

    m_image  = nullptr;
    m_imagef = nullptr;

    m_compressedLevels.clear();
    m_compressedFormat = CompressedFormat::None;
  }

  uint64 Texture::GetGpuDataSize() const
  {
    if (!m_compressedLevels.empty())
    {
      uint64 size = 0;
      for (const TextureLevel& level : m_compressedLevels)
      {
        size += level.Data.size();
      }
      return size;
    }

    return (uint64) m_width * (uint64) m_height * (uint64) BytesOfFormat(m_settings.InternalFormat);
  }

  void Texture::ApplyTextureSettings(const TextureSettings& settings)
  {
    // Settings struct updated - re-apply via backend if already on GPU
    m_settings = settings;
    if (m_initiated)
    {
      if (IGraphicsBackend* backend = GetRenderSystem()->GetBackend())
      {
        backend->ApplyTextureSettings(this);
      }
    }
  }

  // DepthTexture
  //////////////////////////////////////////

  TKDefineClass(DepthTexture, Texture);

  DepthTexture::DepthTexture()
  {
    m_settings.MinFilter = GraphicTypes::SampleNearest;
    m_settings.MagFilter = GraphicTypes::SampleNearest;
    m_settings.WarpS     = GraphicTypes::UVClampToEdge;
    m_settings.WarpT     = GraphicTypes::UVClampToEdge;
  }

  DepthTexture::~DepthTexture()
  {
    UnInit();
    Clear();
  }

  void DepthTexture::Load() {}

  void DepthTexture::Clear() { UnInit(); }

  int DepthTexture::GetFormatSize()
  {
    int internalFormatSize = m_stencil ? 4 : 3;

    int sizeMultiplier     = 1;
    if (m_settings.msaaCount > MsaaSampleCount::x0)
    {
      sizeMultiplier = (int) m_settings.msaaCount;
    }

    return internalFormatSize * sizeMultiplier;
  }

  void DepthTexture::Init(int width, int height, bool stencil, MsaaSampleCount multiSample)
  {
    if (m_initiated)
    {
      return;
    }

    m_initiated          = true;
    m_width              = width;
    m_height             = height;
    m_stencil            = stencil;
    m_settings.msaaCount = multiSample;

    if constexpr (GraphicSettings::disableMSAA)
    {
      m_settings.msaaCount = MsaaSampleCount::x0;
    }

    IGraphicsBackend* backend = GetRenderSystem()->GetBackend();
    assert(backend && "Graphics backend not available during DepthTexture::Init");
    backend->CreateTexture(this);

    Stats::AddVRAMUsageInBytes((uint64) (m_width * m_height) * GetFormatSize());
  }

  void DepthTexture::UnInit()
  {
    if (m_gpuData == nullptr || !m_initiated)
    {
      return;
    }

    Stats::RemoveVRAMUsageInBytes((uint64) (m_width * m_height) * GetFormatSize());

    if (IGraphicsBackend* backend = GetBackend_noexcep())
    {
      backend->DestroyTexture(this);
    }

    m_initiated = false;
    m_stencil   = false;
  }

  GraphicTypes DepthTexture::GetDepthFormat()
  {
    return m_stencil ? GraphicTypes::FormatDepth24Stencil8 : GraphicTypes::FormatDepth24;
  }

  // DataTexture
  //////////////////////////////////////////

  TKDefineClass(DataTexture, Texture);

  void DataTexture::Load() {}

  void DataTexture::Init(void* data)
  {
    if (m_initiated)
    {
      return;
    }

    assert(m_gpuData == nullptr && "Texture already initialized.");

    IGraphicsBackend* backend = GetRenderSystem()->GetBackend();
    assert(backend && "Graphics backend not available during DataTexture::Init");

    // Temporarily store data pointer in m_image so CreateTexture can upload it
    m_image = static_cast<uint8*>(data);
    backend->CreateTexture(this);
    backend->ApplyTextureSettings(this);
    m_image         = nullptr; // DataTexture doesn't own the data

    // DataTexture doesn't own the data after this; the GPU does. Array targets account for every
    // layer, matching what Texture::UnInit subtracts for the same texture.
    uint64 gpuBytes = (uint64) (m_width * m_height) * BytesOfFormat(m_settings.InternalFormat);
    if (m_settings.Target == GraphicTypes::Target2DArray && m_settings.Layers > 0)
    {
      gpuBytes *= (uint64) m_settings.Layers;
    }
    else if (m_settings.Target == GraphicTypes::Target3D && m_settings.Depth > 0)
    {
      gpuBytes *= (uint64) m_settings.Depth;
    }
    Stats::AddVRAMUsageInBytes(gpuBytes);

    m_loaded    = true;
    m_initiated = true;
  };

  void DataTexture::Map(void* data)
  {
    if (!m_initiated)
    {
      assert(false && "Texture must be initialized before mapping data.");
      return;
    }

    if (IGraphicsBackend* backend = GetRenderSystem()->GetBackend())
    {
      backend->UpdateTextureRegion(this, data);
    }
  }

  void DataTexture::UnInit()
  {
    if (m_gpuData == nullptr || !m_initiated)
    {
      return;
    }

    uint64 gpuBytes = (uint64) (m_width * m_height) * BytesOfFormat(m_settings.InternalFormat);
    if (m_settings.Target == GraphicTypes::Target2DArray && m_settings.Layers > 0)
    {
      gpuBytes *= (uint64) m_settings.Layers;
    }
    else if (m_settings.Target == GraphicTypes::Target3D && m_settings.Depth > 0)
    {
      gpuBytes *= (uint64) m_settings.Depth;
    }
    Stats::RemoveVRAMUsageInBytes(gpuBytes);

    if (IGraphicsBackend* backend = GetBackend_noexcep())
    {
      backend->DestroyTexture(this);
    }

    m_loaded    = false;
    m_initiated = false;
  };

  // CubeMap
  //////////////////////////////////////////

  TKDefineClass(CubeMap, Texture);

  CubeMap::CubeMap() : Texture()
  {
    m_settings.Target    = GraphicTypes::TargetCubeMap;
    m_settings.MinFilter = GraphicTypes::SampleLinearMipmapLinear;
    m_settings.MagFilter = GraphicTypes::SampleLinear;
    m_settings.WarpR     = GraphicTypes::UVClampToEdge;
    m_settings.WarpS     = GraphicTypes::UVClampToEdge;
    m_settings.WarpT     = GraphicTypes::UVClampToEdge;
  }

  CubeMap::CubeMap(const String& file) : Texture() { SetFile(file); }

  CubeMap::~CubeMap() { UnInit(); }

  void CubeMap::Consume(RenderTargetPtr cubeMapTarget)
  {
    const TextureSettings& targetTextureSettings = cubeMapTarget->Settings();

    assert(targetTextureSettings.Target == GraphicTypes::TargetCubeMap);

    m_gpuData    = cubeMapTarget->m_gpuData; // Shared - both CubeMap and consumedRT use same GPU resource.
    m_width      = cubeMapTarget->m_width;
    m_height     = cubeMapTarget->m_height;

    m_settings   = targetTextureSettings;
    m_initiated  = true;

    m_consumedRT = cubeMapTarget;
  }

  void CubeMap::Load()
  {
    if (m_loaded)
    {
      return;
    }

    m_images.resize(6);
    String fullPath = GetFile();
    size_t pos      = fullPath.find("px.png");
    if (pos == String::npos)
    {
      GetLogger()->Log("Inappropriate postfix. Looking for \"px.png\": " + fullPath);
      return;
    }

    String file = fullPath.substr(0, pos);
    for (int i = 0; i < 6; i++)
    {
      String postfix = "px.png";
      switch (i)
      {
        case 1:
          postfix = "nx.png";
          break;
        case 2:
          postfix = "py.png";
          break;
        case 3:
          postfix = "ny.png";
          break;
        case 4:
          postfix = "pz.png";
          break;
        case 5:
          postfix = "nz.png";
          break;
      }

      String name = file + postfix;
      if ((m_images[i] = GetFileManager()->GetImageFile(name, &m_width, &m_height, &m_numChannels, 0)))
      {
        GetLogger()->Log("Missing file: " + name);
        GetLogger()->Log("Cube map loading requires additional 5 png files with postfix "
                         "\"nx py ny pz nz\".");
        m_loaded = false;

        Clear();
        return;
      }
    }

    m_loaded = true;
  }

  void CubeMap::Init(bool flushClientSideArray)
  {
    if (m_initiated)
    {
      return;
    }

    if (!m_loaded)
    {
      return;
    }

    // Sanity check.
    if ((int) m_images.size() != 6 || m_width <= 0 || m_height <= 0)
    {
      return;
    }

    // This will be used when deleting the texture
    m_settings.InternalFormat = GraphicTypes::FormatRGBA;
    m_settings.Target         = GraphicTypes::TargetCubeMap;

    assert(m_gpuData == nullptr && "Texture already initialized.");

    uint64 pixelCount         = (uint64) m_width * (uint64) m_height;
    IGraphicsBackend* backend = GetRenderSystem()->GetBackend();
    assert(backend && "Graphics backend not available during CubeMap::Init");

    backend->CreateTexture(this);
    Stats::AddVRAMUsageInBytes(pixelCount * 4 * 6); // Component count * face count.
    backend->ApplyTextureSettings(this);
    backend->GenerateMipmaps(this);

    if (flushClientSideArray)
    {
      Clear();
    }

    m_initiated = true;
  }

  void CubeMap::UnInit()
  {
    Texture::UnInit();

    if (m_consumedRT)
    {
      m_consumedRT->m_initiated = false;
      m_consumedRT->m_gpuData.reset();
      m_consumedRT = nullptr;
    }

    Clear();
    m_initiated = false;
  }

  void CubeMap::AllocateMipMapStorage()
  {
    if (IGraphicsBackend* backend = GetRenderSystem()->GetBackend())
    {
      backend->AllocateCubemapMipStorage(this);
    }
  }

  void CubeMap::Clear()
  {
    for (int i = 0; i < m_images.size(); i++)
    {
      free(m_images[i]);
      m_images[i] = nullptr;
    }
    m_loaded = false;
  }

  // Hdri
  //////////////////////////////////////////

  TKDefineClass(Hdri, Texture);

  Hdri::Hdri()
  {
    m_settings.InternalFormat = GraphicTypes::FormatRGBA16F;
    m_settings.Type           = GraphicTypes::TypeHalfFloat;
    m_settings.MinFilter      = GraphicTypes::SampleLinear;
    m_settings.GenerateMipMap = false;
  }

  Hdri::Hdri(const String& file) : Hdri() { SetFile(file); }

  Hdri::~Hdri() { UnInit(); }

  void Hdri::Load()
  {
    if (m_loaded)
    {
      return;
    }

    // Load hdri image
    Texture::Load();

    if (m_imagef != nullptr)
    {
      int pixelCount     = m_width * m_height * 4;
      uint16_t* halfData = (uint16_t*) malloc(pixelCount * sizeof(uint16_t));

      for (int i = 0; i < pixelCount; i++)
      {
        halfData[i] = glm::packHalf1x16((m_imagef[i]));
      }

      float* oldImagef = m_imagef;
      m_imagef         = (float*) halfData;
      ImageFree(oldImagef);
    }
  }

  void Hdri::Init(bool flushClientSideArray)
  {
    if (m_initiated || m_waitingForInit)
    {
      return;
    }

    // Sanity check.
    if (m_imagef == nullptr || m_width <= 0 || m_height <= 0)
    {
      return;
    }

    // Init 2D hdri texture
    Texture::Init(flushClientSideArray);
    m_initiated = false;

    if (_diffuseBakeFile.empty())
    {
      RenderTask task = {[this](Renderer* renderer) -> void
                         {
                           if (m_initiated)
                           {
                             m_waitingForInit = false;
                             return;
                           }

                           // Convert hdri image to cubemap images.
                           TexturePtr self = GetTextureManager()->Create<Texture>(GetFile());
                           uint size       = m_width / 4;
                           m_cubemap       = renderer->GenerateCubemapFrom2DTexture(self, size, 1.0f);

                           if (m_generateIrradianceCaches)
                           {
                             GenerateIrradianceCaches(renderer);
                           }

                           m_initiated      = true;
                           m_waitingForInit = false;
                         }};

      GetRenderSystem()->AddRenderTask(task);
    }
    else
    {
      RenderTask task = {[this](Renderer* renderer) -> void
                         {
                           if (m_initiated)
                           {
                             m_waitingForInit = false;
                             return;
                           }

                           LoadIrradianceCaches(renderer);

                           m_initiated      = true;
                           m_waitingForInit = false;

                           // Clear file path after initialization, otherwise init always loads from file.
                           // This isn't desired, only after load we should read from file. Settings changes should
                           // reflect during editor time or in game requests.
                           _diffuseBakeFile.clear();
                           _specularBakeFile.clear();
                         }};

      GetRenderSystem()->AddRenderTask(task);
    }

    m_waitingForInit = true;
  }

  void Hdri::UnInit()
  {
    if (m_initiated)
    {
      if (m_cubemap)
      {
        m_cubemap->UnInit();
      }

      if (m_diffuseEnvMap)
      {
        m_diffuseEnvMap->UnInit();
      }

      if (m_specularEnvMap)
      {
        m_specularEnvMap->UnInit();
      }
    }

    m_waitingForInit = false;
    Texture::UnInit();
  }

  void Hdri::LoadOrGenerateIrradianceCaches()
  {
    if (m_waitingForInit)
    {
      // Guard for multiple generation requests.
      return;
    }

    String baseName = GenerateBakedEnvironmentFileBaseName();
    TrySettingCacheFiles(baseName);
    m_waitingForInit = true;

    if (_diffuseBakeFile.empty())
    {
      RenderTask task = {[this](Renderer* renderer) -> void
                         {
                           GenerateIrradianceCaches(renderer);
                           m_waitingForInit = false;
                         }};
      GetRenderSystem()->AddRenderTask(task);
    }
    else
    {
      RenderTask task = {[this](Renderer* renderer) -> void
                         {
                           LoadIrradianceCaches(renderer);
                           m_waitingForInit = false;

                           // Clear file path after initialization, otherwise init always loads from file.
                           // This isn't desired, only after load we should read from file. Settings changes should
                           // reflect during editor time or in game requests.
                           _diffuseBakeFile.clear();
                           _specularBakeFile.clear();
                         }};

      GetRenderSystem()->AddRenderTask(task);
    }
  }

  void Hdri::LoadIrradianceCaches(Renderer* renderer)
  {
    // Convert hdri image to cubemap images.
    // Floating point texture settings for caches.
    TextureSettings fTexture;
    fTexture.InternalFormat = GraphicTypes::FormatRGBA16F;
    fTexture.Type           = GraphicTypes::TypeFloat;

    // Read diffuse irradiance cache map.
    String cacheFile        = _diffuseBakeFile + HDR;
    TexturePtr envCache     = MakeNewPtr<Texture>();
    envCache->Settings(fTexture);
    envCache->SetFile(cacheFile);
    envCache->Load();

    TextureManager* texMan = GetTextureManager();
    texMan->Manage(envCache);

    // One face of the cube map is 1/4 of the width.
    auto eq2Cube    = [](int width) -> int { return width / 4; };

    uint size       = eq2Cube(envCache->m_width);
    m_diffuseEnvMap = renderer->GenerateCubemapFrom2DTexture(envCache, size, 1.0f);

    // Read specular irradiance cache map. First image will be same as the hdri for specular IR cache.
    if (IsDynamic())
    {
      // This is not read from equirect image file.
      // It already represents size of a cubemap face.
      size = m_cubemap->m_width;
    }
    else
    {
      // If not constructed dynamically, load from disk
      TexturePtr self = texMan->Create<Texture>(GetFile());
      size            = eq2Cube(self->m_width);
      m_cubemap       = renderer->GenerateCubemapFrom2DTexture(self, size, 1.0f);
    }

    // Initial level '0' is just the copy of color map.
    TextureSettings srtSettings = m_cubemap->Settings();
    srtSettings.MinFilter       = GraphicTypes::SampleLinearMipmapLinear;
    srtSettings.GenerateMipMap  = false;

    RenderTargetPtr specRT      = MakeNewPtr<RenderTarget>(size, size, srtSettings, "SpecularIRCacheRT");
    specRT->Init();

    m_specularEnvMap = MakeNewPtr<CubeMap>();
    m_specularEnvMap->Consume(specRT);

    renderer->CopyCubeMapToMipLevel(m_cubemap, m_specularEnvMap, 0);

    // Try reading rest from disk.
    m_specularEnvMap->AllocateMipMapStorage();
    m_specularEnvMap->GenerateMipMaps();

    // Clamp max mip level to the last baked level.
    if (IGraphicsBackend* backend = GetRenderSystem()->GetBackend())
    {
      backend->SetTextureMaxMipLevel(m_specularEnvMap.get(), RHIConstants::SpecularIBLLods - 1);
    }

    for (int i = 1; i < RHIConstants::SpecularIBLLods; i++)
    {
      String cacheFile = _specularBakeFile + std::to_string(i) + HDR;
      if (CheckFile(cacheFile))
      {
        TexturePtr texture = MakeNewPtr<Texture>();
        texture->Settings(fTexture);
        texture->SetFile(cacheFile);
        texture->Load();
        texMan->Manage(texture);

        CubeMapPtr specLodCube = renderer->GenerateCubemapFrom2DTexture(texture, eq2Cube(texture->m_width), 1.0f);
        renderer->CopyCubeMapToMipLevel(specLodCube, m_specularEnvMap, i);
      }
      else
      {
        TK_WRN("Missing specular irradiance cache LOD: %d Map: %s", i, _specularBakeFile.c_str());
      }
    }
  }

  void Hdri::GenerateSpecularEnvCache(Renderer* renderer)
  {
    // Pre-filtered and mip mapped environment map (drives reflections).
    // mip-0 work = size^2 * 6 * SAMPLE_COUNT (preFilterEnvMapFrag). Generating at the full source
    // width with 1024 samples ran ~1.6G samples and tripped the amdgpu gfx-ring watchdog ->
    // VK_ERROR_DEVICE_LOST. 512/face (the editor's env-map cap) * 256 samples = ~400M, 4x under the
    // hang point. If a larger source is ever allowed, drop SAMPLE_COUNT proportionally to stay safe.
    constexpr int kSpecularEnvMapSize = 512;
    const int specularEnvMapSize      = glm::min(kSpecularEnvMapSize, m_cubemap->m_width);
    m_specularEnvMap = renderer->GenerateSpecularEnvMap(m_cubemap, specularEnvMapSize, RHIConstants::SpecularIBLLods);
  }

  void Hdri::GenerateIrradianceCaches(Renderer* renderer)
  {
    GenerateSpecularEnvCache(renderer);

    // Generate diffuse irradience cubemap images
    int size        = glm::max(64, m_width / 32); // Smaller size for diffuse.
    m_diffuseEnvMap = renderer->GenerateDiffuseEnvMap(m_cubemap, size);
  }

  String Hdri::GenerateBakedEnvironmentFileBaseName()
  {
    String file = GetFile();
    String path, name, ext;
    if (file.empty())
    {
      // Produces a sky path from entity id. Used in procedural sky entities.
      path = TexturePath("sky_bake_");
      name = std::to_string(GetIdVal());
      ext  = HDR;
    }
    else
    {
      DecomposePath(file, &path, &name, &ext);
      path += GetPathSeparatorAsStr();
    }

    file = path + name;
    return GetRelativeResourcePath(file);
  }

  String CreateDefaultBakePath(const String& file, const String& postFix)
  {
    // Create a default path.
    int size        = sizeof("ToolKit");
    String fileName = file.substr(size);
    return ConcatPaths({"ToolKit", TKIrradianceCacheFolder, fileName + postFix});
  }

  String Hdri::ToDiffuseIrradianceFileName(const String& file)
  {
    if (HasToolKitRoot(file))
    {
      return CreateDefaultBakePath(file, "_diff_env_bake");
    }

    return ConcatPaths({TKIrradianceCacheFolder, file + "_diff_env_bake"});
  }

  String Hdri::ToSpecularIrradianceFileName(const String& file)
  {
    if (HasToolKitRoot(file))
    {
      return CreateDefaultBakePath(file, "_spec_env_bake_");
    }

    return ConcatPaths({TKIrradianceCacheFolder, file + "_spec_env_bake_"});
  }

  void Hdri::TrySettingCacheFiles(const String& baseName)
  {
    // Check sky hdr caches.
    if (!baseName.empty())
    {
      String bakeFile = TexturePath(ToDiffuseIrradianceFileName(baseName));
      if (CheckFile(bakeFile + HDR))
      {
        _diffuseBakeFile = bakeFile;
      }

      bakeFile = TexturePath(ToSpecularIrradianceFileName(baseName));
      if (CheckFile(bakeFile + "1" + HDR)) // Fist baked level is 1.
      {
        _specularBakeFile = bakeFile;
      }
    }
  }

  // RenderTarget
  //////////////////////////////////////////

  TKDefineClass(RenderTarget, Texture);

  RenderTarget::RenderTarget() { m_settings = {}; }

  RenderTarget::~RenderTarget() {}

  void RenderTarget::Load() {}

  void RenderTarget::Init(bool flushClientSideArray)
  {
    if (m_initiated)
    {
      return;
    }

    if (m_width <= 0 || m_height <= 0)
    {
      return;
    }

    // This will be used when deleting the texture
    m_settings.InternalFormat = m_settings.InternalFormat;
    m_settings.Target         = m_settings.Target;
    m_settings.Layers         = m_settings.Layers;

    assert(m_gpuData == nullptr && "Texture already initialized.");

    IGraphicsBackend* backend = GetRenderSystem()->GetBackend();
    assert(backend && "Graphics backend not available during RenderTarget::Init");

    backend->CreateTexture(this);

    uint64 pixelCount = (uint64) m_width * (uint64) m_height;
    if (m_settings.Target == GraphicTypes::Target2D)
    {
      int msaaScale = m_settings.msaaCount > MsaaSampleCount::x0 ? (int) m_settings.msaaCount : 1;

      // Samples in a renderbuffer are never read by a shader. A target the driver resolves by itself is a plain texture
      // that is, and without its sampler state it asks for mipmaps it does not have and reads as zero.
      if (m_settings.msaaCount == MsaaSampleCount::x0 || backend->UsesMultisampledRenderToTexture())
      {
        backend->ApplyTextureSettings(this);
      }
      Stats::AddVRAMUsageInBytes(pixelCount * BytesOfFormat(m_settings.InternalFormat) * msaaScale);
    }
    else if (m_settings.Target == GraphicTypes::TargetCubeMap)
    {
      backend->ApplyTextureSettings(this);
      Stats::AddVRAMUsageInBytes(pixelCount * BytesOfFormat(m_settings.InternalFormat) * 6);
    }
    else if (m_settings.Target == GraphicTypes::Target2DArray)
    {
      assert(m_settings.Layers > 0 && "Layer count must be at least 1");
      backend->ApplyTextureSettings(this);
      Stats::AddVRAMUsageInBytes(pixelCount * BytesOfFormat(m_settings.InternalFormat) * m_settings.Layers);
    }
    else if (m_settings.Target == GraphicTypes::Target3D)
    {
      assert(m_settings.Depth > 0 && "Depth must be at least 1");
      backend->ApplyTextureSettings(this);
      Stats::AddVRAMUsageInBytes(pixelCount * BytesOfFormat(m_settings.InternalFormat) * m_settings.Depth);
    }

    m_initiated = true;
  }

  void RenderTarget::Reconstruct(int width, int height, const TextureSettings& settings)
  {
    UnInit();

    m_width    = width;
    m_height   = height;
    m_settings = settings;

    Init();
  }

  void RenderTarget::ReconstructIfNeeded(int width, int height, const TextureSettings* settings)
  {
    bool reconstruct  = settings != nullptr ? *settings != m_settings : false;
    reconstruct      |= !m_initiated || m_width != width || m_height != height;

    if (reconstruct)
    {
      Reconstruct(width, height, settings != nullptr ? *settings : m_settings);
    }
  }

  // TextureManager
  //////////////////////////////////////////

  TextureManager::TextureManager()
  {
    m_baseType         = Texture::StaticClass();
    m_defaultAOTexture = nullptr;
  }

  void TextureManager::Init()
  {
    ResourceManager::Init();

    // AO texture.
    TextureSettings settings;
    settings.Target         = GraphicTypes::Target2D;
    settings.MinFilter      = GraphicTypes::SampleNearest;
    settings.MagFilter      = GraphicTypes::SampleNearest;
    settings.WarpS          = GraphicTypes::UVClampToEdge;
    settings.WarpT          = GraphicTypes::UVClampToEdge;
    settings.InternalFormat = GraphicTypes::FormatR8;
    settings.Format         = GraphicTypes::FormatRed;
    settings.Type           = GraphicTypes::TypeUnsignedByte;
    settings.GenerateMipMap = false;

    ubyte* whitePixel       = new ubyte(255);
    RenderTargetPtr aoTex   = MakeNewPtr<RenderTarget>();
    aoTex->m_image          = whitePixel;
    aoTex->m_label          = "DefaultAOTexture";
    aoTex->m_name           = "DefaultAOTexture";
    aoTex->m_width          = 1;
    aoTex->m_height         = 1;
    aoTex->Settings(settings);
    aoTex->Init(true);
    m_defaultAOTexture = aoTex;

    Manage(aoTex);

    // Black texture.
    ubyte* blackPixel       = new ubyte(0);
    TexturePtr blackTexture = MakeNewPtr<Texture>();
    blackTexture->m_image   = blackPixel;
    blackTexture->m_label   = "DefaultBlackTexture";
    blackTexture->m_name    = "DefaultBlackTexture";
    blackTexture->m_width   = 1;
    blackTexture->m_height  = 1;
    blackTexture->Settings(settings);
    blackTexture->Init(true);
    m_blackTexture = blackTexture;

    Manage(blackTexture);
  }

  TextureManager::~TextureManager() {}

  bool TextureManager::CanStore(ClassMeta* Class)
  {
    if (Class->IsSublcassOf(Texture::StaticClass()))
    {
      return true;
    }

    return false;
  }

  String TextureManager::GetDefaultResource(ClassMeta* Class)
  {
    if (Class == Hdri::StaticClass())
    {
      return TexturePath(TKDefaultHdri, true);
    }
    else
    {
      return TexturePath(TKDefaultImage, true);
    }
  }

  TexturePtr TextureManager::GetDefaultAOTexture() const { return m_defaultAOTexture; }

  TexturePtr TextureManager::GetBlackTexture() const { return m_blackTexture; }

} // namespace ToolKit
