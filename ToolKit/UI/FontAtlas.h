/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file FontAtlas.h A true type font rasterized once into a single channel glyph atlas.
 */

#include "Types.h"

struct stbtt_fontinfo;

namespace ToolKit
{

  /** Screen quad and atlas coordinates of one glyph. Positions are in pixels, y grows downwards. */
  struct GlyphQuad
  {
    Vec2 min;   //!< Top left corner of the glyph box.
    Vec2 max;   //!< Bottom right corner of the glyph box.
    Vec2 uvMin; //!< Atlas coordinate of the top left corner.
    Vec2 uvMax; //!< Atlas coordinate of the bottom right corner.
  };

  /**
   * A font file rasterized at one pixel height into an R8 texture by stb_truetype. The atlas covers
   * Latin, Latin-1 and Latin Extended-A (which is where the Turkish letters live) plus the common
   * punctuation block; any other code point is drawn as '?'.
   *
   * Layout is not done here: the atlas only answers glyph boxes, advances, kerning and the vertical
   * metrics. Line breaking and alignment belong to the Text entity.
   */
  class TK_API FontAtlas
  {
   public:
    FontAtlas();
    ~FontAtlas();

    FontAtlas(const FontAtlas&)            = delete;
    FontAtlas& operator=(const FontAtlas&) = delete;

    /**
     * Reads the font file (from disk or the pak) and packs its glyphs into a new atlas.
     * @param file Full path of the .ttf / .otf file.
     * @param pixelHeight Height of the font in pixels, ascent to descent.
     * @return true when the atlas texture is ready.
     */
    bool Load(const String& file, float pixelHeight);

    /** True after a successful Load. */
    bool IsValid() const;

    /**
     * Writes the quad of a code point at the pen position and advances the pen by the glyph's advance.
     * @param codepoint Unicode code point. One that the atlas does not hold falls back to '?'.
     * @param penX Pen position on the base line, advanced on return.
     * @param penY Base line of the current line, y grows downwards.
     * @param quad The glyph box and its atlas coordinates.
     * @return false when the glyph has no visible pixels (a space); the pen is advanced either way.
     */
    bool GetGlyphQuad(uint codepoint, float& penX, float penY, GlyphQuad& quad) const;

    /** Horizontal advance of a code point in pixels. */
    float GetAdvance(uint codepoint) const;

    /** Kerning adjustment between two consecutive code points in pixels. */
    float GetKerning(uint first, uint second) const;

    /** Distance from the base line to the top of the tallest glyph in pixels. */
    float GetAscent() const;

    /** Distance from the base line to the bottom of the lowest glyph in pixels, negative. */
    float GetDescent() const;

    /** Distance between two consecutive base lines in pixels. */
    float GetLineHeight() const;

    /**
     * The R8 glyph atlas; coverage is in the red channel. It is not on the gpu until a material using it is
     * initiated, because an atlas may be made on a worker thread.
     */
    TexturePtr GetTexture() const;

    const String& GetFile() const;
    float GetPixelHeight() const;

   private:
    struct Glyph
    {
      uint16 x0 = 0, y0 = 0, x1 = 0, y1 = 0;
      float xoff = 0.0f, yoff = 0.0f, xadvance = 0.0f, xoff2 = 0.0f, yoff2 = 0.0f;
    };

    const Glyph* FindGlyph(uint codepoint) const;

   private:
    String m_file;
    float m_pixelHeight = 0.0f;
    float m_scale       = 0.0f;
    float m_ascent      = 0.0f;
    float m_descent     = 0.0f;
    float m_lineGap     = 0.0f;
    int m_atlasWidth    = 0;
    int m_atlasHeight   = 0;

    std::vector<ubyte> m_fontData; //!< Font file bytes. stb_truetype reads kerning from them on demand.
    std::unique_ptr<stbtt_fontinfo> m_fontInfo;
    std::unordered_map<uint, Glyph> m_glyphs;
    TexturePtr m_texture = nullptr;
  };

  typedef std::shared_ptr<FontAtlas> FontAtlasPtr;
  typedef std::weak_ptr<FontAtlas> FontAtlasWeakPtr;

} // namespace ToolKit
