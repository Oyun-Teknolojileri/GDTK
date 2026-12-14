/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file Text.h A UI surface that draws a string with a true type font.
 */

#include "FontAtlas.h"
#include "Surface.h"

namespace ToolKit
{

  static VariantCategory TextCategory {"Text", 90};

  /** Font the Text entity starts with, relative to the Fonts folder. */
  static const String TextDefaultFont = "ToolKit/LiberationSans-Regular.ttf";

  /**
   * A Surface whose mesh is one quad per glyph instead of one quad for the whole surface. Size, pivot, anchors and
   * ClipByParent behave as they do for a Surface; the surface box is the layout box the text is aligned and wrapped
   * in. Glyphs come from a FontAtlas shared by every Text of the same font and size, and are drawn with
   * textFrag.shader, which takes the color from the Color parameter.
   *
   * The layout handles line breaks, word wrap, kerning and alignment. It does no shaping, so scripts that need
   * one (Arabic, Hebrew, Indic) are not drawn correctly.
   */
  class TK_API Text : public Surface
  {
   public:
    TKDeclareClass(Text, Surface);

    Text();
    virtual ~Text();

    /** Rebuilds the glyph quads. A Text sizes itself by its content, byTexture is ignored. */
    void UpdateGeometry(bool byTexture) override;

    /** Sets Size to the extent of the text laid out without wrapping. */
    void FitSizeToText();

    /** The atlas the text is currently drawn with, nullptr if the font could not be loaded. */
    FontAtlasPtr GetFontAtlas() const;

   protected:
    void ComponentConstructor() override;
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;
    void DeserializeComponents(const SerializationFileInfo& info, XmlNode* entityNode) override;
    XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;

    /** Fills the mesh with one quad per visible glyph. */
    void CreateQuat() override;

   private:
    struct Line
    {
      std::vector<uint> codepoints;
      float width = 0.0f;
    };

    /** A material of its own for this text: dynamic (never saved), alpha blended, textFrag.shader. */
    static MaterialPtr CreateTextMaterial();

    /** Puts the text material on the entity, creating it if the entity does not have one. */
    void EnsureTextMaterial();

    /** Pushes the atlas texture and the color into the text material. */
    void UpdateTextMaterial();

    /** Fetches the atlas for the current font and size. */
    void UpdateFontAtlas();

    /** Width of a run of code points, kerning included. */
    float MeasureCodepoints(const std::vector<uint>& codepoints) const;

    /** Breaks the text into lines at line feeds and, when wrapWidth > 0, at spaces so lines fit wrapWidth. */
    void BreakLines(float wrapWidth, std::vector<Line>& lines) const;

   public:
    TKDeclareParam(String, Text);
    TKDeclareParam(String, Font);
    TKDeclareParam(float, FontSize);
    TKDeclareParam(Vec3, Color);
    TKDeclareParam(float, Opacity);
    TKDeclareParam(MultiChoiceVariant, HorizontalAlignment);
    TKDeclareParam(MultiChoiceVariant, VerticalAlignment);
    TKDeclareParam(bool, WordWrap);
    TKDeclareParam(VariantCallback, FitSize);

   private:
    FontAtlasPtr m_fontAtlas   = nullptr;
    MaterialPtr m_textMaterial = nullptr;
  };

  typedef std::shared_ptr<Text> TextPtr;

} // namespace ToolKit
