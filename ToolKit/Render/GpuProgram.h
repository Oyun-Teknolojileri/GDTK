/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "IGraphicsBackend.h"
#include "Material.h"
#include "Shader.h"
#include "Types.h"

#include <array>

namespace ToolKit
{

  /**
   * Class that holds programs for the gpu's programmable pipeline stages. A program consists of
   * shaders for stages. Vertex and Fragment stages are supported.
   */
  class TK_API GpuProgram
  {
    friend class GpuProgramManager;
    friend class Renderer;

   public:
    GpuProgram();
    GpuProgram(ShaderPtr vertex, ShaderPtr fragment);
    ~GpuProgram();

   public:
    GpuResourceDataPtr m_gpuData;
    ShaderPtrArray m_shaders;
    MaterialCacheItem m_cachedMaterial; //!< Cached material data for the program.

    /** Aggregated resource declarations from all stage shaders, deduplicated by (type, slot, name). */
    ShaderResourceArray m_resources;

    /** The samplers the renderer binds on every draw, resolved once when the program is built. The
     *  hot path reads a field instead of looking a name up, and a missing one stays -1. */
    struct MaterialSamplers
    {
      int diffuse           = -1;
      int emissive          = -1;
      int metallicRoughness = -1;
      int normal            = -1;
      int brdfLut           = -1;
      int cubeMap           = -1;
    } m_materialSamplers;

    /** Forgets a material sampler the linked program turned out not to read, so no draw binds a texture for it. */
    void ReleaseMaterialSampler(const char* samplerName);

    /** Name to slot, built once from m_resources. GetTextureSlot answers from here instead of
     *  walking the resource list and comparing strings on every call. */
    std::unordered_map<String, int> m_textureSlotsByName;

    /** Returns the texture slot declared for the given sampler name, or -1 if not found. */
    int GetTextureSlot(const char* samplerName) const
    {
      if (samplerName == nullptr)
      {
        return -1;
      }

      const auto itr = m_textureSlotsByName.find(String(samplerName));
      return itr != m_textureSlotsByName.end() ? itr->second : -1;
    }

    /** Bytes the program reads of PerDrawUboLayout, and so what each of its draws uploads of it: all of it, or
     *  the geometry head alone for a PER_DRAW_GEOMETRY_ONLY program. */
    size_t m_perDrawDataSize;

    /** The vertex stage selects PER_DRAW_INSTANCES: the model matrices of a draw's instances follow those bytes. */
    bool m_perDrawInstances = false;

    /** Bytes of the program's per draw block, with room for the most instances a draw can carry. */
    size_t GetPerDrawBlockSize() const;

    /** Set when the program came from the backend's binary cache, so nothing compiled it this run. */
    bool m_loadedFromCache = false;
    IGraphicsBackend* m_backend = nullptr; //!< Set by GpuProgramManager on creation.
  };

  /** Number of programmable pipeline stages. */
  constexpr int TKGpuPipelineStages = 2;

  /** Class that generates the programs from the given shaders and maintains the generated programs. */
  class TK_API GpuProgramManager
  {
   public:
    ~GpuProgramManager();

    /** Sets global gpu buffers used by toolkit. */
    void SetGpuBuffers(struct GlobalGpuBuffers* gpuBuffers) { m_globalGpuBuffers = gpuBuffers; }

    /** Sets the graphics backend used for program creation / destruction. */
    void SetBackend(IGraphicsBackend* backend) { m_backend = backend; }

   private:
    /**
     * Utility class that hash an array of ULongIDs. Purpose of this class is to provide a hash generator from the
     * shader ids that is used in the program. This hash value will be identifying the program.
     */
    struct IDArrayHash
    {
      std::size_t operator()(const std::array<ObjectId, TKGpuPipelineStages>& data) const
      {
        std::size_t hashValue = 0;

        for (const auto& element : data)
        {
          // Combine the hash value with the hash of each element
          hashValue ^= std::hash<ObjectId>()(element) + 0x9e3779b9 + (hashValue << 6) + (hashValue >> 2);
        }

        return hashValue;
      }
    };

   public:
    /**
     * Creates a gpu program that can be binded to renderer to render the objects with.
     * @param vertexShader - is the vertex shader to use in pipeline.
     * @param fragmentShader - is the fragment program to use in pipeline.
     */
    const GpuProgramPtr& CreateProgram(const ShaderPtr vertexShader, const ShaderPtr fragmentShader);

    /**
     * Clears all the created programs, effectively forcing renderer to recreate the programs at next run.
     * Intended usage is to clear all the programs develop by additional modules to prevent memory issues
     * when the modules are destroyed but the editor still running.
     */
    void FlushPrograms();

   private:
    /** Links the given shaders with the program. */
    void LinkProgram(uint program, const ShaderPtr vertexShader, const ShaderPtr fragmentShader);

   private:
    /** Associative array that holds all the programs. */
    std::unordered_map<std::array<ObjectId, TKGpuPipelineStages>, GpuProgramPtr, IDArrayHash> m_programs;

    /** The same programs keyed by their source hash, for a backend that keeps a binary cache. */
    std::unordered_map<uint64, GpuProgramPtr> m_programsBySourceHash;

    /** Global gpu buffers used to set uniforms / buffers for each created program. */
    struct GlobalGpuBuffers* m_globalGpuBuffers = nullptr;

    IGraphicsBackend* m_backend                 = nullptr;
  };

} // namespace ToolKit
