/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "IGraphicsBackend.h"
#include "ParameterBlock.h"
#include "Resource.h"
#include "ResourceManager.h"

namespace ToolKit
{

  /** Enumeration for shader types. */
  enum class ShaderType
  {
    VertexShader,   //!< Vertex shader to execute.
    FragmentShader, //!< Fragment shader to execute.
    IncludeShader   //!< Shader file to be included other shader files.
  };

  /** Resource binding declaration parsed from shader XML metadata. */
  struct ShaderResource
  {
    enum class Type
    {
      Texture,      //!< Sampler / texture binding.
      UniformBuffer //!< Uniform buffer (UBO) binding.
    };

    /** The image view type required by the SPIR-V OpTypeImage for this sampler. Used by the
        Vulkan backend to select the correct dummy texture when a slot is left unbound. */
    enum class ViewType
    {
      Tex2D,      //!< sampler2D    default.
      Tex2DArray, //!< sampler2DArray
      TexCube,    //!< samplerCube
      Tex3D,      //!< sampler3D
      Tex3DUint,  //!< usampler3D: an unbound slot needs an unsigned integer stand-in, WebGL refuses a float one.
    };

    Type type         = Type::Texture;
    ViewType viewType = ViewType::Tex2D;
    int slot          = -1; //!< Binding slot index. -1 means unspecified (name-based lookup).
    String name;            //!< Identifier as it appears in the shader source.
  };

  typedef std::vector<ShaderResource> ShaderResourceArray;

  /** Struct that holds shader definitions and its variants. */
  struct ShaderDefine
  {
    String define;        //!< Name of the define exactly it appears in shader.
    StringArray variants; //!< Value combinations for the given define.

    bool operator==(const ShaderDefine& other) const { return define == other.define; }

    bool operator<(const ShaderDefine& other) const { return define < other.define; }
  };

  typedef std::vector<ShaderDefine> ShaderDefineArray;

  /**
   * Shader class that holds the shader source and compiled shader.
   * This class is capable of maintaining multiple versions of the same shader compiled for different define values
   * declared in the .shader file.
   * Notes on defines, master shaders and include shaders:
   * Master shaders are the one which contains the shader entry functions on the other hand include shaders can be
   * included many master shader but they don't have an entry point.
   * Include Shaders should not declare defines. The master shaders should declare defines and set their values.
   * However, include shaders can directly use defines declared in master shaders.
   */
  class TK_API Shader : public Resource
  {
   public:
    TKDeclareClass(Shader, Resource);

    Shader();
    explicit Shader(const String& file);
    virtual ~Shader();

    void Load() override;
    void Init(bool flushClientSideArray = false) override;
    void UnInit() override;
    virtual void Save(bool onlyIfDirty) override;

    /**
     * Sets a value for a define deceleration in the shader file.
     * To set the define values, the shader must be initialized.
     * This function won't add new defines, only sets / adds the shader variant.
     */
    void SetDefine(const StringView name, const StringView val);

    /** Value the define has in the current selection. Empty if the shader does not declare the define. */
    String GetDefine(const StringView name) const;

    /**
     * The define combination the shader is selecting right now, in the "Define:Value|Define:Value"
     * form the variant map and the program cache are keyed by. Init seeds it with the first variant
     * of every define, SetDefine moves it.
     */
    String VariantKey() const;

    /**
     * FNV-1a hash of m_source, computed once and kept until the source changes. The program cache
     * asks for it on every program lookup, and hashing the whole text there - tens of kilobytes for
     * the forward shader, byte by byte - was a tenth of a phone's frame.
     *
     * The source is only written while the shader is loaded, and every such write drops the cached
     * value. The length is checked as well, so a caller that edits the public m_source directly still
     * gets a fresh hash unless the edit keeps the length.
     */
    uint64 SourceHash() const;

    /**
     * Compiles the selected variant, if it is not compiled yet. The device build compiles the
     * variants a program asks for instead of the whole combination set, so a program cache miss
     * brings in exactly one.
     */
    void EnsureVariantCompiled();

    /** Compiles one variant named by its "Define:Value|Define:Value" key. */
    bool CompileVariantKey(const String& variantKey);

    XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;
    XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;

   private:
    /** Internally used to concatenate include shader source with master shader file. */
    void HandleShaderIncludes(const String& file);

    /**
     * Internally used to find a location that includes and defines can be placed.
     * Usually returns the first line after #version and precisions defines.
     */
    uint FindShaderMergeLocation(const String& file);

    /**
     * Compiles the given source string.
     * @param source Shader source to compile.
     * @param variantKey Defines of the variant that is being compiled, for the log line.
     * @return true if compilation succeeded.
     */
    bool Compile(String source, const String& variantKey = "");

    /** Internally used structure to point to a define variant. */
    struct ShaderDefineIndex
    {
      int define  = 0; //!< Index to define in define array.
      int variant = 0; //!< Index to variant of the define.
    };

    typedef std::vector<ShaderDefineIndex> ShaderDefineCombinaton;

   public:
    /** Type of the shader. */
    ShaderType m_shaderType = ShaderType::VertexShader;

    /** Internal Id that is being used by graphics API. */
    GpuResourceDataPtr m_gpuData;

    /** Include files that this shader needs. */
    StringArray m_includeFiles;

    /** Shader's source file. */
    String m_source;

    /** Shader defines are stored in this array. */
    ShaderDefineArray m_defineArray;

    /** Variant of m_gpuData, in the "Define:Value|Define:Value" form the variant map uses. */
    String m_currentVariantKey;

    /** Resource bindings (textures + UBOs) declared in the shader XML metadata. */
    ShaderResourceArray m_resources;

   private:
    /**
     * The map holds the compiled shader resource id for given key.
     * Shaders may hold multiple defines and multiple variants per define. Which leads to a combination of
     * Shaders based on defines and their values. The key string is constructed from the current define values and
     * points to the version of the compiled shader for the given combination. The look up table is used to find the
     * program for a given define combination in the string. Key format: DefineName:Value|DefineName:Value ...
     */
    std::unordered_map<String, GpuResourceDataPtr> m_shaderVariantMap;

    /** SourceHash() cache: the hash and the source length it was taken at, or npos when stale. */
    mutable uint64 m_sourceHash       = 0;
    mutable size_t m_sourceHashLength = String::npos;

    /** Current define value pairs in an array. */
    ShaderDefineCombinaton m_currentDefineValues;
  };

  class TK_API ShaderManager : public ResourceManager
  {
   public:
    ShaderManager();
    virtual ~ShaderManager();
    void Init() override;
    bool CanStore(ClassMeta* Class) override;

    ShaderPtr GetDefaultVertexShader();
    ShaderPtr GetPbrForwardShader();
    const String& PbrForwardShaderFile();

   private:
    String m_pbrForwardShaderFile;
    String m_defaultVertexShaderFile;
  };

} // namespace ToolKit
