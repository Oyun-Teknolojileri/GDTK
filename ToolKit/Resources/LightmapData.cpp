/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "LightmapData.h"

#include "FileManager.h"
#include "Logger.h"
#include "ToolKit.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace ToolKit
{
  namespace
  {
    const char LightmapMagic[4]       = {'T', 'K', 'L', 'M'};

    /** A corrupt file must not be able to ask for a multi gigabyte allocation. */
    constexpr uint MaxAtlasSide       = 16384;
    constexpr uint MaxAtlasCount      = 256;
    constexpr uint MaxElementsPerList = 1u << 28;

    /** Same reason as PoolError in ProbeBrickPool.cpp: the tools read the file without an engine. */
    template <typename... Args>
    void LightmapError(const char* format, Args... args)
    {
      if (Main::GetInstance_noexcep() != nullptr)
      {
        TK_ERR(format, args...);
        return;
      }

      std::fprintf(stderr, format, args...);
      std::fputc('\n', stderr);
    }

    template <typename T>
    void WritePod(std::ofstream& stream, const T& value)
    {
      stream.write(reinterpret_cast<const char*>(&value), sizeof(T));
    }

    template <typename T>
    void WriteArray(std::ofstream& stream, const std::vector<T>& values)
    {
      WritePod(stream, (uint) values.size());
      if (!values.empty())
      {
        stream.write(reinterpret_cast<const char*>(values.data()), sizeof(T) * values.size());
      }
    }

    void WriteString(std::ofstream& stream, const String& value)
    {
      WritePod(stream, (uint) value.size());
      stream.write(value.data(), value.size());
    }

    struct ByteReader
    {
      const ubyte* data = nullptr;
      size_t size       = 0;
      size_t offset     = 0;

      bool Read(void* out, size_t bytes)
      {
        if (data == nullptr || offset + bytes > size)
        {
          return false;
        }

        std::memcpy(out, data + offset, bytes);
        offset += bytes;
        return true;
      }

      template <typename T>
      bool Pod(T& value)
      {
        return Read(&value, sizeof(T));
      }

      template <typename T>
      bool Array(std::vector<T>& values)
      {
        uint count = 0;
        if (!Pod(count) || count > MaxElementsPerList || (size_t) count * sizeof(T) > size - offset)
        {
          return false;
        }

        values.resize(count);
        return count == 0 || Read(values.data(), sizeof(T) * count);
      }

      bool Str(String& value)
      {
        uint count = 0;
        if (!Pod(count) || count > size - offset)
        {
          return false;
        }

        value.assign(reinterpret_cast<const char*>(data + offset), count);
        offset += count;
        return true;
      }
    };
  } // namespace

  bool SaveLightmapData(const String& path, const LightmapData& data)
  {
    for (const std::vector<uint16>& atlas : data.atlases)
    {
      if (atlas.size() != data.AtlasTexels() * 4)
      {
        LightmapError("Lightmap: refusing to write '%s', an atlas does not match the atlas size.", path.c_str());
        return false;
      }
    }

    std::error_code error;
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (!parent.empty())
    {
      std::filesystem::create_directories(parent, error);
    }

    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream.is_open())
    {
      LightmapError("Lightmap '%s' can not be opened for writing.", path.c_str());
      return false;
    }

    stream.write(LightmapMagic, sizeof(LightmapMagic));
    WritePod(stream, LightmapData::CurrentVersion);
    WritePod(stream, data.atlasWidth);
    WritePod(stream, data.atlasHeight);

    WritePod(stream, (uint) data.atlases.size());
    for (const std::vector<uint16>& atlas : data.atlases)
    {
      stream.write(reinterpret_cast<const char*>(atlas.data()), sizeof(uint16) * atlas.size());
    }

    WritePod(stream, (uint) data.unwraps.size());
    for (const LightmapMeshUnwrap& unwrap : data.unwraps)
    {
      WriteString(stream, unwrap.meshFile);
      WritePod(stream, (uint) unwrap.subMeshes.size());
      for (const LightmapSubMeshUnwrap& sub : unwrap.subMeshes)
      {
        WritePod(stream, sub.sourceVertexCount);
        WriteArray(stream, sub.xref);
        WriteArray(stream, sub.uv);
        WriteArray(stream, sub.indices);
      }
    }

    if (!stream.good())
    {
      LightmapError("Lightmap '%s' could not be written completely.", path.c_str());
      return false;
    }

    return true;
  }

  bool LoadLightmapData(const String& path, LightmapData& data)
  {
    data = LightmapData {};

    std::vector<ubyte> bytes;
    bool read = false;
    if (Main::GetInstance_noexcep() != nullptr)
    {
      // A published build carries the bake inside the resource pak.
      read = GetFileManager()->ReadFileBuffer(path, bytes);
    }

    if (!read)
    {
      std::ifstream stream(path, std::ios::binary | std::ios::ate);
      if (!stream.is_open())
      {
        LightmapError("Lightmap '%s' does not exist.", path.c_str());
        return false;
      }

      const std::streamoff size = stream.tellg();
      if (size <= 0)
      {
        LightmapError("Lightmap '%s' is empty.", path.c_str());
        return false;
      }

      bytes.resize((size_t) size);
      stream.seekg(0);
      stream.read(reinterpret_cast<char*>(bytes.data()), size);
    }

    ByteReader reader;
    reader.data   = bytes.data();
    reader.size   = bytes.size();

    char magic[4] = {};
    uint version  = 0;
    if (!reader.Read(magic, sizeof(magic)) || std::memcmp(magic, LightmapMagic, sizeof(magic)) != 0 ||
        !reader.Pod(version))
    {
      LightmapError("Lightmap '%s' is not a lightmap file.", path.c_str());
      return false;
    }

    if (version != LightmapData::CurrentVersion)
    {
      LightmapError("Lightmap '%s' has version %u, this build reads %u. Bake it again.",
                    path.c_str(),
                    version,
                    LightmapData::CurrentVersion);
      return false;
    }

    uint atlasCount = 0;
    if (!reader.Pod(data.atlasWidth) || !reader.Pod(data.atlasHeight) || !reader.Pod(atlasCount) ||
        data.atlasWidth == 0 || data.atlasHeight == 0 || data.atlasWidth > MaxAtlasSide ||
        data.atlasHeight > MaxAtlasSide || atlasCount > MaxAtlasCount)
    {
      LightmapError("Lightmap '%s' has a corrupt header.", path.c_str());
      data = LightmapData {};
      return false;
    }

    data.atlases.resize(atlasCount);
    for (std::vector<uint16>& atlas : data.atlases)
    {
      atlas.resize(data.AtlasTexels() * 4);
      if (!reader.Read(atlas.data(), sizeof(uint16) * atlas.size()))
      {
        LightmapError("Lightmap '%s' ends inside an atlas.", path.c_str());
        data = LightmapData {};
        return false;
      }
    }

    uint unwrapCount = 0;
    if (!reader.Pod(unwrapCount) || unwrapCount > MaxElementsPerList)
    {
      LightmapError("Lightmap '%s' has a corrupt unwrap table.", path.c_str());
      data = LightmapData {};
      return false;
    }

    data.unwraps.resize(unwrapCount);
    for (LightmapMeshUnwrap& unwrap : data.unwraps)
    {
      uint subCount = 0;
      if (!reader.Str(unwrap.meshFile) || !reader.Pod(subCount) || subCount > MaxElementsPerList)
      {
        LightmapError("Lightmap '%s' has a corrupt unwrap.", path.c_str());
        data = LightmapData {};
        return false;
      }

      unwrap.subMeshes.resize(subCount);
      for (LightmapSubMeshUnwrap& sub : unwrap.subMeshes)
      {
        if (!reader.Pod(sub.sourceVertexCount) || !reader.Array(sub.xref) || !reader.Array(sub.uv) ||
            !reader.Array(sub.indices) || sub.xref.size() != sub.uv.size())
        {
          LightmapError("Lightmap '%s' has a corrupt submesh unwrap.", path.c_str());
          data = LightmapData {};
          return false;
        }
      }
    }

    return true;
  }

} // namespace ToolKit
