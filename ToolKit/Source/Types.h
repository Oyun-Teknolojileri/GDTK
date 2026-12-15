/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file Forward declerations for frequenty used common ToolKit classes and
 * relatled structures.
 */

#include "Platform.h"

// GLM
#ifndef TK_GLM
  #define GLM_FORCE_QUAT_DATA_XYZW
  #define GLM_FORCE_CTOR_INIT
  #define GLM_ENABLE_EXPERIMENTAL
  #define GLM_FORCE_ALIGNED_GENTYPES
  #define GLM_FORCE_INTRINSICS
#endif

#ifdef TK_VULKAN
  #define GLM_FORCE_DEPTH_ZERO_TO_ONE
#endif

#include <glm/ext.hpp>
#include <glm/glm.hpp>
#include <glm/gtx/scalar_relational.hpp>

// RapidXml
#include <RapidXml/rapidxml_ext.h>
#include <RapidXml/rapidxml_utils.hpp>

// STL
#include <assert.h>

#include <array>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <queue>
#include <random>
#include <set>
#include <stack>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#define SafeDel(ptr)                                                                                                   \
  {                                                                                                                    \
    delete ptr;                                                                                                        \
    ptr = nullptr;                                                                                                     \
  }
#define SafeDelArray(ptr)                                                                                              \
  {                                                                                                                    \
    delete[] ptr;                                                                                                      \
    ptr = nullptr;                                                                                                     \
  }

#define TKStringify(x) #x
#define TKToString(x)  TKStringify(x)
#define TKLoc          __FILE__ ":" TKToString(__LINE__)

// std template types require dll interface.
#pragma warning(disable : 4251)

/// @cond
namespace rapidxml
{
  template <class Ch>
  class xml_document;
  template <class Ch>
  class xml_node;
  template <class Ch>
  class xml_attribute;
  template <class Ch>
  class file;
} // namespace rapidxml

/// @endcond

namespace ToolKit
{

  // Primitive types.
  typedef char byte;
  typedef unsigned char ubyte;
  typedef std::vector<byte> ByteArray;
  typedef uint8_t uint8;
  typedef uint16_t uint16;
  typedef uint32_t uint;
  typedef uint64_t uint64;
  typedef int32_t int32;
  typedef int64_t int64;
  typedef float Real; // Floating point type with adjustable precision. Can be set as double or float.
  typedef uint64 ObjectId;
  typedef std::vector<ObjectId> IDArray;
  typedef const int16_t SignalId;
  typedef std::string String;
  typedef std::string_view StringView;
  typedef std::vector<String> StringArray;
  typedef std::set<String> StringSet;
  typedef glm::ivec2 IVec2;
  typedef glm::vec2 Vec2;
  typedef std::vector<Vec2> Vec2Array;
  typedef glm::vec3 Vec3;
  typedef std::vector<Vec3> Vec3Array;
  typedef glm::vec4 Vec4;
  typedef std::vector<Vec4> Vec4Array;
  typedef glm::ivec4 IVec4;
  typedef glm::uvec4 UVec4;
  typedef glm::uvec3 UVec3;
  typedef glm::uvec2 UVec2;
  typedef glm::mat4 Mat4;
  typedef std::vector<Mat4> Mat4Array;
  typedef glm::mat3 Mat3;
  typedef glm::quat Quaternion;
  typedef std::vector<int> IntArray;
  typedef std::vector<uint> UIntArray;
  typedef std::vector<bool> BoolArray;
  typedef std::vector<struct VariantCategory> VariantCategoryArray;
  typedef std::vector<struct RenderJob> RenderJobArray;
  typedef void* SoundBuffer; //!< Internal sound buffer object used for decoding / loading audio.
  typedef void* ZipFile;
  typedef std::mutex Mutex;
  typedef std::lock_guard<std::mutex> LockGuard;

  // Resource types.
  typedef std::shared_ptr<class Animation> AnimationPtr;
  typedef std::shared_ptr<class Material> MaterialPtr;
  typedef std::weak_ptr<class Material> MaterialWeakPtr;
  typedef std::vector<MaterialPtr> MaterialPtrArray;
  typedef std::shared_ptr<class CubeMap> CubeMapPtr;
  typedef std::shared_ptr<class Texture> TexturePtr;
  typedef std::shared_ptr<class DataTexture> DataTexturePtr;
  typedef std::shared_ptr<class DepthTexture> DepthTexturePtr;
  typedef std::shared_ptr<class Hdri> HdriPtr;
  typedef std::shared_ptr<class RenderTarget> RenderTargetPtr;
  typedef std::vector<RenderTargetPtr> RenderTargetPtrArray;
  typedef std::shared_ptr<class Framebuffer> FramebufferPtr;
  typedef std::vector<FramebufferPtr> FramebufferPtrArray;
  typedef std::shared_ptr<class SpriteSheet> SpriteSheetPtr;
  typedef std::shared_ptr<const class TriangleBvh> TriangleBvhPtr;
  typedef std::shared_ptr<class Mesh> MeshPtr;
  typedef std::shared_ptr<class Skeleton> SkeletonPtr;
  typedef std::shared_ptr<class SkeletonComponent> SkeletonComponentPtr;
  typedef std::shared_ptr<class DynamicBoneMap> DynamicBoneMapPtr;
  typedef std::shared_ptr<class Shader> ShaderPtr;
  typedef std::vector<ShaderPtr> ShaderPtrArray;
  typedef std::shared_ptr<class GpuProgram> GpuProgramPtr;
  typedef std::shared_ptr<class SkinMesh> SkinMeshPtr;
  typedef std::shared_ptr<class LightmapMesh> LightmapMeshPtr;
  typedef std::shared_ptr<class Scene> ScenePtr;
  typedef std::weak_ptr<class Scene> SceneWeakPtr;
  typedef std::vector<MeshPtr> MeshPtrArray;
  typedef std::vector<class Mesh*> MeshRawPtrArray;
  typedef std::shared_ptr<class AnimRecord> AnimRecordPtr;
  typedef std::unordered_map<String, bool> StringBoolMap;
  typedef class AnimRecord* AnimRecordRawPtr;
  typedef std::vector<AnimRecordRawPtr> AnimRecordRawPtrArray;
  typedef std::vector<AnimRecordPtr> AnimRecordPtrArray;
  typedef std::shared_ptr<class ForwardSceneRenderPath> SceneRenderPathPtr;

  // Entity types.
  typedef std::shared_ptr<class AudioSource> AudioSourcePtr;
  typedef std::shared_ptr<class Entity> EntityPtr;
  typedef std::weak_ptr<class Entity> EntityWeakPtr;
  typedef std::vector<EntityPtr> EntityPtrArray;
  typedef std::vector<class Entity*> EntityRawPtrArray;
  typedef std::vector<class Light*> LightRawPtrArray;
  typedef std::shared_ptr<class Light> LightPtr;
  typedef std::vector<LightPtr> LightPtrArray;
  typedef std::weak_ptr<Light> LightWeakPtr;
  typedef std::vector<LightWeakPtr> LightWeakPtrArray;
  typedef std::vector<class DirectionalLight*> DirectionalLightRawPtrArray;
  typedef std::vector<class SpotLight*> SpotLightRawPtrArray;
  typedef std::vector<class PointLight*> PointLightRawPtrArray;
  typedef std::vector<class Node*> NodeRawPtrArray;
  typedef std::vector<class Vertex> VertexArray;
  typedef std::vector<class Face> FaceArray;
  typedef std::vector<class ParameterVariant> ParameterVariantArray;
  typedef std::vector<class ParameterVariant*> ParameterVariantRawPtrArray;
  typedef std::shared_ptr<class LineBatch> LineBatchPtr;
  typedef std::vector<class LineBatch*> LineBatchRawPtrArray;
  typedef std::vector<LineBatchPtr> LineBatchPtrArray;
  typedef std::shared_ptr<class SkyBase> SkyBasePtr;
  typedef std::weak_ptr<class SkyBase> SkyBaseWeakPtr;
  typedef std::shared_ptr<class Sky> SkyPtr;
  typedef std::weak_ptr<class Sky> SkyWeakPtr;
  typedef std::shared_ptr<class GradientSky> GradientSkyPtr;
  typedef std::weak_ptr<class GradientSky> GradientSkyWeakPtr;
  typedef std::shared_ptr<class Prefab> PrefabPtr;
  typedef std::vector<PrefabPtr> PrefabPtrArray;
  typedef std::vector<class Prefab*> PrefabRawPtrArray;
  typedef std::shared_ptr<class Canvas> CanvasPtr;
  typedef std::shared_ptr<class Billboard> BillboardPtr;
  typedef std::shared_ptr<class Camera> CameraPtr;
  typedef std::vector<CameraPtr> CameraPtrArray;
  typedef std::shared_ptr<class Surface> SurfacePtr;
  typedef std::shared_ptr<class Dpad> DpadPtr;
  typedef std::shared_ptr<class GammaTonemapFxaaPass> GammaTonemapFxaaPassPtr;

  // Xml types.
  typedef rapidxml::xml_node<char> XmlNode;
  typedef rapidxml::xml_attribute<char> XmlAttribute;
  typedef rapidxml::xml_document<char> XmlDocument;
  typedef std::shared_ptr<XmlDocument> XmlDocumentPtr;
  typedef rapidxml::file<char> XmlFile;
  typedef std::shared_ptr<XmlFile> XmlFilePtr;

  struct XmlDocBundle
  {
    XmlDocumentPtr doc;
    XmlFilePtr file;
  };

  // System Types
  typedef std::vector<class Event*> EventPool;
  typedef std::shared_ptr<class Viewport> ViewportPtr;
  typedef std::vector<ViewportPtr> ViewportPtrArray;

  // File system variable types
  typedef std::filesystem::path Path;

  // Callbacks.
  typedef std::function<void(class Event*, EntityPtr)> SurfaceEventCallback;
  typedef std::function<void(const String&)> GpuErrorCallback;

  // Math Vector decelerations.
  static const Vec3 ZERO    = Vec3(0.0f);
  static const Vec3 X_AXIS  = Vec3(1.0f, 0.0f, 0.0f);
  static const Vec3 Y_AXIS  = Vec3(0.0f, 1.0f, 0.0f);
  static const Vec3 Z_AXIS  = Vec3(0.0f, 0.0f, 1.0f);
  static const Vec3 XY_AXIS = Vec3(1.0f, 1.0f, 0.0f);
  static const Vec3 YZ_AXIS = Vec3(0.0f, 1.0f, 1.0f);
  static const Vec3 ZX_AXIS = Vec3(1.0f, 0.0f, 1.0f);
  static const Vec3 AXIS[6] = {X_AXIS, Y_AXIS, Z_AXIS, XY_AXIS, YZ_AXIS, ZX_AXIS};
  struct BoundingBox;

  // Supported file formats.
  static const String FBX(".fbx");
  static const String GLTF(".gltf");
  static const String GLB(".glb");
  static const String OBJ(".obj");
  static const String PNG(".png");
  static const String JPG(".jpg");
  static const String JPEG(".jpeg");
  static const String TGA(".tga");
  static const String BMP(".bmp");
  static const String PSD(".psd");
  static const String HDR(".hdr");
  static const String KTX2(".ktx2");
  static const String WAW(".waw");
  static const String MP3(".mp3");

  // Local formats.
  static const String SCENE(".scene");
  static const String MESH(".mesh");
  static const String ANIM(".anim");
  static const String SKINMESH(".skinMesh");
  static const String SKELETON(".skeleton");
  static const String MATERIAL(".material");
  static const String SHADER(".shader");
  static const String AUDIO(".wav");
  static const String LAYER(".layer");

  static const ObjectId NullHandle    = 0;  //!< Used for uninitialized handles.
  static const ObjectId InvalidHandle = -1; //!< Used for invalid handles.

  // Xml file IO.
  static const String XmlEntityElement("E");
  static const String XmlEntityIdAttr("i");
  static const String XmlParentEntityIdAttr("pi");
  static const String XmlEntityNameAttr("n");
  static const String XmlEntityTagAttr("ta");
  static const String XmlEntityTypeAttr("t");
  static const String XmlEntityVisAttr("vi");
  static const String XmlEntityTrLockAttr("lc");
  static const String XmlSceneElement("S");
  static const String XmlParamterElement("P");
  static const String XmlParamterValAttr("v");
  static const String XmlParamterTypeAttr("t");
  static const String XmlParamBlockElement("PB");
  static const String XmlMeshElement("M");
  static const String XmlFileAttr("f");
  static const String XmlNodeElement("N");
  static const String XmlNodeIdAttr("i");
  static const String XmlNodeParentIdAttr("pi");
  static const String XmlNodeInheritScaleAttr("is");
  static const String XmlTranslateElement("T");
  static const String XmlRotateElement("R");
  static const String XmlScaleElement("S");
  static const String XmlResRefElement("ResourceRef");
  static const String XmlComponent("Component");
  static const StringView XmlNodeSettings("Settings");
  static const StringView XmlNodeName("name");

  // V > 0.4.4
  static const StringView XmlObjectClassAttr("Cl");
  static const StringView XmlObjectElement("Ob");
  static const StringView XmlObjectIdAttr("i");
  static const StringView XmlComponentArrayElement("Ca");
  static const StringView XmlVersion("version");

  enum class AxisLabel
  {
    None = -1, // Order matters. Don't change.
    X    = 0,
    Y    = 1,
    Z    = 2,
    // Mod3 gives plane normal .
    YZ   = 3, // YZ(3) % 3 = X(0)
    ZX   = 4, // ZX(4) % 3 = Y(1)
    XY   = 5, // XY(5) % 3 = Z(2)
    // Don't apply mod3
    XYZ  = 6
  };

  enum class DirectionLabel
  {
    None = -1,
    N,
    S,
    E,
    W,
    SE,
    SW,
    NE,
    NW,
    CENTER
  };

  constexpr float TK_FLT_MAX = std::numeric_limits<float>::max();
  constexpr float TK_FLT_MIN = std::numeric_limits<float>::min();
  constexpr int TK_INT_MAX   = std::numeric_limits<int>::max();
  constexpr int TK_UINT_MAX  = std::numeric_limits<unsigned int>::max();

  // Graphics Api Type Overrides.
  enum class GraphicTypes
  {
    VertexShader,
    FragmentShader,
    UVRepeat,
    UVClampToEdge,
    UVClampToBorder,
    SampleNearest,
    SampleLinear,
    SampleNearestMipmapNearest,
    SampleLinearMipmapLinear,
    SampleLinearMipmapNearest,
    FormatRed,
    FormatR8,
    FormatRG,
    FormatRG8,
    FormatRGB,
    FormatRGB8,
    FormatRGBA8,
    FormatRGBA,
    FormatR16F,
    FormatR32F,
    FormatRG16F,
    FormatRG32F,
    FormatRGB16F,
    FormatRGBA16F,
    FormatRGB32F,
    FormatRGBA32F,
    FormatR16SNorm,
    FormatSRGB8_A8,
    FormatDepth24,
    FormatDepth24Stencil8,
    ColorAttachment0,
    DepthAttachment,
    TypeFloat,
    TypeUnsignedByte,
    TypeHalfFloat,
    Target2D,
    TargetCubeMap,
    Target2DArray,
    Target3D,
    // Integer textures, read with texelFetch through a usampler and never filtered. Appended at the
    // end because the GL backend maps this enum through a table indexed by its value.
    FormatRGBA32UI,    //!< Internal format: four 32 bit unsigned integers.
    FormatRGBAInteger, //!< Pixel format of an integer upload (GL_RGBA_INTEGER).
    TypeUnsignedInt    //!< Channel type of an integer upload.
  };

  /** MSAA sample count. Values represent actual sample counts used by the GPU. */
  enum class MsaaSampleCount : int
  {
    x0 = 1, //!< No MSAA.
    x2 = 2, //!< 2x MSAA.
    x4 = 4, //!< 4x MSAA.
    x8 = 8  //!< 8x MSAA.
  };

  inline int BytesOfFormat(GraphicTypes type)
  {
    switch (type)
    {
      case GraphicTypes::FormatRed:
      case GraphicTypes::FormatR8:
        return 1;
      case GraphicTypes::FormatRG:
      case GraphicTypes::FormatRG8:
      case GraphicTypes::FormatR16F:
      case GraphicTypes::FormatR16SNorm:
        return 2;
      case GraphicTypes::FormatRGB:
      case GraphicTypes::FormatRGB8:
        return 3;
      case GraphicTypes::FormatRGBA:
      case GraphicTypes::FormatRGBA8:
      case GraphicTypes::FormatR32F:
      case GraphicTypes::FormatRG16F:
      case GraphicTypes::FormatSRGB8_A8:
        return 4;
      case GraphicTypes::FormatRG32F:
      case GraphicTypes::FormatRGBA16F:
        return 8;
      case GraphicTypes::FormatRGB16F:
        return 6;
      case GraphicTypes::FormatRGB32F:
        return 12;
      case GraphicTypes::FormatRGBA32F:
      case GraphicTypes::FormatRGBA32UI:
        return 16;
      default:
        assert(false && "Unsupported pixel format");
        return 1;
    }
  }

  /**
   * A GPU block compressed texture format, named after the layout of the data rather than the API
   * that uploads it: the same BC7 blocks go to GL_COMPRESSED_RGBA_BPTC_UNORM through OpenGL and to
   * a BC7 VkFormat through Vulkan.
   *
   * None means the texture carries no block data at all; its pixels live in Texture::m_image.
   */
  enum class CompressedFormat : ubyte
  {
    None = 0,
    BC1,
    BC3,
    BC5,
    BC7,
    ETC2_RGB,
    ETC2_RGBA,
    ASTC_4x4
  };

  /**
   * One mip level of GPU ready texture data, either block compressed or plain 8 bit RGBA.
   *
   * Width / Height are the source dimensions. A block compressed level's buffer is
   * ceil(width / 4) * ceil(height / 4) blocks, so its size is not width * height * bpp.
   */
  struct TextureLevel
  {
    int Width  = 0;
    int Height = 0;
    std::vector<ubyte> Data;
  };

  // String defines.
  static const String TKBrdfLutTexture        = "GLOBAL_BRDF_LUT_TEXTURE";
  static const String TKIrradianceCacheFolder = "EnvCacheMap";
  static const String TKDefaultGradientSky    = "DefaultGradientSky";
  static const String TKDefaultHdri           = "defaultHDRI.hdr";
  static const String TKDefaultImage          = "default.png";
  static const String TKChromeMaterial        = "chrome.material";
  static const String TKResourcePak           = "MinResources.pak";

  // Version defines.
  static const String TKVersionStr            = "v0.5.2";
  static const String TKV044                  = "v0.4.4";
  static const String TKV045                  = "v0.4.5";
  static const String TKV046                  = "v0.4.6";
  static const String TKV047                  = "v0.4.7";
  static const String TKV048                  = "v0.4.8";
  static const String TKV049                  = "v0.4.9";
  static const String TKV050                  = "v0.5.0";
  static const String TKV051                  = "v0.5.1";
  static const String TKV052                  = "v0.5.2";

} // namespace ToolKit
