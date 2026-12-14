/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "FontAtlas.h"

#include "FileManager.h"
#include "Logger.h"
#include "Texture.h"
#include "ToolKit.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

// Static, so this copy does not collide with the one SplashScreen.h compiles into a host.
#define STB_TRUETYPE_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb/stb_truetype.h"

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    struct CodepointRange
    {
      int first;
      int count;
    };

    /** Code point blocks rasterized into every atlas. */
    const CodepointRange AtlasRanges[] = {
        {0x0020, 0x007E - 0x0020 + 1}, // Basic Latin.
        {0x00A0, 0x017F - 0x00A0 + 1}, // Latin-1 Supplement and Latin Extended-A (Turkish letters).
        {0x2010, 0x2027 - 0x2010 + 1}, // Dashes, quotes, bullet, ellipsis.
        {0x20AC, 1                  }, // Euro sign.
    };

    /** Atlas sides tried in order until the glyphs fit. */
    const int AtlasMinSide         = 256;
    const int AtlasMaxSide         = 4096;
    const int AtlasGlyphPadding    = 1;
    const uint FallbackCodepoint   = '?';
    const float MinFontPixelHeight = 1.0f;
    const float MaxFontPixelHeight = 512.0f;
  } // namespace

  FontAtlas::FontAtlas() {}

  FontAtlas::~FontAtlas() {}

  bool FontAtlas::Load(const String& file, float pixelHeight)
  {
    m_file        = file;
    m_pixelHeight = glm::clamp(pixelHeight, MinFontPixelHeight, MaxFontPixelHeight);
    m_glyphs.clear();
    m_texture = nullptr;

    if (!GetFileManager()->ReadFileBuffer(file, m_fontData) || m_fontData.empty())
    {
      TK_ERR("Font file can not be read: %s", file.c_str());
      return false;
    }

    m_fontInfo       = std::make_unique<stbtt_fontinfo>();
    const int offset = stbtt_GetFontOffsetForIndex(m_fontData.data(), 0);
    if (offset < 0 || !stbtt_InitFont(m_fontInfo.get(), m_fontData.data(), offset))
    {
      TK_ERR("Not a valid true type font: %s", file.c_str());
      m_fontInfo = nullptr;
      return false;
    }

    m_scale     = stbtt_ScaleForPixelHeight(m_fontInfo.get(), m_pixelHeight);

    int ascent  = 0;
    int descent = 0;
    int lineGap = 0;
    stbtt_GetFontVMetrics(m_fontInfo.get(), &ascent, &descent, &lineGap);
    m_ascent             = (float) ascent * m_scale;
    m_descent            = (float) descent * m_scale;
    m_lineGap            = (float) lineGap * m_scale;

    // One packed char per code point of every range, in range order.
    const int rangeCount = (int) (sizeof(AtlasRanges) / sizeof(AtlasRanges[0]));
    int glyphCount       = 0;
    for (const CodepointRange& range : AtlasRanges)
    {
      glyphCount += range.count;
    }

    std::vector<stbtt_packedchar> packed(glyphCount);
    std::vector<stbtt_pack_range> ranges(rangeCount);

    int packedOffset = 0;
    for (int i = 0; i < rangeCount; i++)
    {
      ranges[i]                                   = {};
      ranges[i].font_size                         = m_pixelHeight;
      ranges[i].first_unicode_codepoint_in_range  = AtlasRanges[i].first;
      ranges[i].num_chars                         = AtlasRanges[i].count;
      ranges[i].chardata_for_range                = packed.data() + packedOffset;
      packedOffset                               += AtlasRanges[i].count;
    }

    // Grow the atlas until every glyph fits. The pixels are malloc'ed because the texture releases
    // its client side copy with ImageFree, which is free().
    ubyte* pixels = nullptr;
    int side      = AtlasMinSide;
    for (; side <= AtlasMaxSide; side *= 2)
    {
      pixels = (ubyte*) std::calloc((size_t) side * (size_t) side, 1);
      if (pixels == nullptr)
      {
        break;
      }

      stbtt_pack_context context;
      if (!stbtt_PackBegin(&context, pixels, side, side, 0, AtlasGlyphPadding, nullptr))
      {
        std::free(pixels);
        pixels = nullptr;
        break;
      }

      stbtt_PackSetOversampling(&context, 1, 1);
      const int fits = stbtt_PackFontRanges(&context, m_fontData.data(), 0, ranges.data(), rangeCount);
      stbtt_PackEnd(&context);

      if (fits)
      {
        break;
      }

      std::free(pixels);
      pixels = nullptr;
    }

    if (pixels == nullptr)
    {
      TK_ERR("Font %s does not fit into a %dx%d atlas at %.1f pixels.",
             file.c_str(),
             AtlasMaxSide,
             AtlasMaxSide,
             m_pixelHeight);
      return false;
    }

    m_atlasWidth  = side;
    m_atlasHeight = side;

    packedOffset  = 0;
    for (const CodepointRange& range : AtlasRanges)
    {
      for (int i = 0; i < range.count; i++)
      {
        const stbtt_packedchar& pc = packed[packedOffset + i];

        Glyph glyph;
        glyph.x0                           = pc.x0;
        glyph.y0                           = pc.y0;
        glyph.x1                           = pc.x1;
        glyph.y1                           = pc.y1;
        glyph.xoff                         = pc.xoff;
        glyph.yoff                         = pc.yoff;
        glyph.xadvance                     = pc.xadvance;
        glyph.xoff2                        = pc.xoff2;
        glyph.yoff2                        = pc.yoff2;

        m_glyphs[(uint) (range.first + i)] = glyph;
      }

      packedOffset += range.count;
    }

    TextureSettings settings;
    settings.Target         = GraphicTypes::Target2D;
    settings.MinFilter      = GraphicTypes::SampleLinear;
    settings.MagFilter      = GraphicTypes::SampleLinear;
    settings.WarpS          = GraphicTypes::UVClampToEdge;
    settings.WarpT          = GraphicTypes::UVClampToEdge;
    settings.InternalFormat = GraphicTypes::FormatR8;
    settings.Format         = GraphicTypes::FormatRed;
    settings.Type           = GraphicTypes::TypeUnsignedByte;
    settings.GenerateMipMap = false;

    m_texture               = MakeNewPtr<Texture>();
    m_texture->m_image      = pixels;
    m_texture->m_width      = m_atlasWidth;
    m_texture->m_height     = m_atlasHeight;
    m_texture->m_label      = "FontAtlas";
    m_texture->m_name       = "FontAtlas";
    m_texture->Settings(settings);

    // Left for the material to upload: an atlas can be made while a scene loads on a worker thread, where no
    // graphics context is current. Material::Init uploads it on the render thread with the first draw.

    return true;
  }

  bool FontAtlas::IsValid() const { return m_texture != nullptr; }

  const FontAtlas::Glyph* FontAtlas::FindGlyph(uint codepoint) const
  {
    auto glyph = m_glyphs.find(codepoint);
    if (glyph != m_glyphs.end())
    {
      return &glyph->second;
    }

    glyph = m_glyphs.find(FallbackCodepoint);
    return glyph != m_glyphs.end() ? &glyph->second : nullptr;
  }

  bool FontAtlas::GetGlyphQuad(uint codepoint, float& penX, float penY, GlyphQuad& quad) const
  {
    const Glyph* glyph = FindGlyph(codepoint);
    if (glyph == nullptr)
    {
      return false;
    }

    // Same arithmetic as stbtt_GetPackedQuad with align_to_integer, which keeps the glyphs on whole
    // pixels so the 1:1 UI camera samples the atlas without blur.
    const float x  = std::floor(penX + glyph->xoff + 0.5f);
    const float y  = std::floor(penY + glyph->yoff + 0.5f);

    quad.min       = Vec2(x, y);
    quad.max       = Vec2(x + glyph->xoff2 - glyph->xoff, y + glyph->yoff2 - glyph->yoff);
    quad.uvMin     = Vec2((float) glyph->x0 / (float) m_atlasWidth, (float) glyph->y0 / (float) m_atlasHeight);
    quad.uvMax     = Vec2((float) glyph->x1 / (float) m_atlasWidth, (float) glyph->y1 / (float) m_atlasHeight);

    penX          += glyph->xadvance;

    return glyph->x1 > glyph->x0 && glyph->y1 > glyph->y0;
  }

  float FontAtlas::GetAdvance(uint codepoint) const
  {
    const Glyph* glyph = FindGlyph(codepoint);
    return glyph != nullptr ? glyph->xadvance : 0.0f;
  }

  float FontAtlas::GetKerning(uint first, uint second) const
  {
    if (m_fontInfo == nullptr)
    {
      return 0.0f;
    }

    return (float) stbtt_GetCodepointKernAdvance(m_fontInfo.get(), (int) first, (int) second) * m_scale;
  }

  float FontAtlas::GetAscent() const { return m_ascent; }

  float FontAtlas::GetDescent() const { return m_descent; }

  float FontAtlas::GetLineHeight() const { return m_ascent - m_descent + m_lineGap; }

  TexturePtr FontAtlas::GetTexture() const { return m_texture; }

  const String& FontAtlas::GetFile() const { return m_file; }

  float FontAtlas::GetPixelHeight() const { return m_pixelHeight; }

} // namespace ToolKit
