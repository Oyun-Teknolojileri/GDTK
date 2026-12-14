/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Text.h"

#include "Material.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "Shader.h"
#include "Texture.h"
#include "ToolKit.h"
#include "UIManager.h"

#include <algorithm>
#include <cmath>

#include "DebugNew.h"

namespace ToolKit
{

  namespace
  {
    enum class HorizontalAlign
    {
      Left,
      Center,
      Right
    };

    enum class VerticalAlign
    {
      Top,
      Middle,
      Bottom
    };

    const String TextFragmentShader    = "textFrag.shader";
    const float TextDefaultFontSize    = 24.0f;
    const float TextMinFontSize        = 1.0f;
    const float TextMaxFontSize        = 512.0f;
    const float TextFontSizeStep       = 1.0f;
    const float TextMinBoxWidth        = 1.0f;
    const float TextOpacityStep        = 0.01f;
    const uint ReplacementCodepoint    = 0xFFFD;
    const uint SpaceCodepoint          = ' ';
    const uint LineFeedCodepoint       = '\n';
    const uint CarriageReturnCodepoint = '\r';
    const int VerticesPerGlyph         = 6;

    /** Decodes UTF-8. A malformed sequence turns into U+FFFD, which the atlas draws as '?'. */
    void DecodeUtf8(const String& text, std::vector<uint>& codepoints)
    {
      codepoints.clear();
      codepoints.reserve(text.size());

      const size_t size = text.size();
      size_t i          = 0;
      while (i < size)
      {
        const uint lead = (ubyte) text[i];
        uint codepoint  = 0;
        size_t length   = 0;

        if (lead < 0x80)
        {
          codepoint = lead;
          length    = 1;
        }
        else if ((lead & 0xE0) == 0xC0)
        {
          codepoint = lead & 0x1F;
          length    = 2;
        }
        else if ((lead & 0xF0) == 0xE0)
        {
          codepoint = lead & 0x0F;
          length    = 3;
        }
        else if ((lead & 0xF8) == 0xF0)
        {
          codepoint = lead & 0x07;
          length    = 4;
        }
        else
        {
          codepoints.push_back(ReplacementCodepoint);
          i++;
          continue;
        }

        bool valid = i + length <= size;
        for (size_t k = 1; valid && k < length; k++)
        {
          const uint next = (ubyte) text[i + k];
          valid           = (next & 0xC0) == 0x80;
          codepoint       = (codepoint << 6) | (next & 0x3F);
        }

        codepoints.push_back(valid ? codepoint : ReplacementCodepoint);
        i += valid ? length : 1;
      }
    }

    void AppendGlyph(VertexArray& vertices,
                     const Vec2& topLeft,
                     const Vec2& bottomRight,
                     float depth,
                     const GlyphQuad& q)
    {
      Vertex v;
      v.norm = Vec3(0.0f, 0.0f, 1.0f);
      v.tan  = Vec4(1.0f, 0.0f, 0.0f, 1.0f);

      // Two triangles, counter clockwise like Surface::CreateQuat. The atlas row 0 is the top of a glyph.
      v.pos  = Vec3(topLeft.x, bottomRight.y, depth);
      v.tex  = Vec2(q.uvMin.x, q.uvMax.y);
      vertices.push_back(v);

      v.pos = Vec3(bottomRight.x, bottomRight.y, depth);
      v.tex = Vec2(q.uvMax.x, q.uvMax.y);
      vertices.push_back(v);

      v.pos = Vec3(bottomRight.x, topLeft.y, depth);
      v.tex = Vec2(q.uvMax.x, q.uvMin.y);
      vertices.push_back(v);

      v.pos = Vec3(topLeft.x, bottomRight.y, depth);
      v.tex = Vec2(q.uvMin.x, q.uvMax.y);
      vertices.push_back(v);

      v.pos = Vec3(bottomRight.x, topLeft.y, depth);
      v.tex = Vec2(q.uvMax.x, q.uvMin.y);
      vertices.push_back(v);

      v.pos = Vec3(topLeft.x, topLeft.y, depth);
      v.tex = Vec2(q.uvMin.x, q.uvMin.y);
      vertices.push_back(v);
    }

    /** A mesh can not be empty, so a text with nothing to draw keeps one zero area quad. */
    void AppendEmptyQuad(VertexArray& vertices, const Vec3& at)
    {
      Vertex v;
      v.pos  = at;
      v.norm = Vec3(0.0f, 0.0f, 1.0f);
      v.tex  = Vec2(0.0f);
      v.tan  = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
      vertices.assign(VerticesPerGlyph, v);
    }
  } // namespace

  TKDefineClass(Text, Surface);

  Text::Text() {}

  Text::~Text() {}

  void Text::UpdateGeometry(bool byTexture)
  {
    UpdateFontAtlas();
    UpdateTextMaterial();

    if (GetAutoSizeVal() && ApplyAutoSize())
    {
      // The size or pivot change event has already laid the text out in the new box.
      return;
    }

    // The atlas is not an image of the text, sizing by texture would make the surface as large as the atlas.
    Super::UpdateGeometry(false);
  }

  void Text::FitSizeToText()
  {
    UpdateFontAtlas();
    if (m_fontAtlas == nullptr)
    {
      return;
    }

    SetSizeVal(MeasureText(0.0f));
  }

  FontAtlasPtr Text::GetFontAtlas() const { return m_fontAtlas; }

  bool Text::GetRenderClipBox(BoundingBox& clipBox)
  {
    const bool clippedByParent = Super::GetRenderClipBox(clipBox);
    if (!GetClipToBoundsVal())
    {
      return clippedByParent;
    }

    const BoundingBox& ownBox = GetBoundingBox(true);
    if (clippedByParent)
    {
      clipBox.min = glm::max(clipBox.min, ownBox.min);
      clipBox.max = glm::max(clipBox.min, glm::min(clipBox.max, ownBox.max));
    }
    else
    {
      clipBox = ownBox;
    }

    return true;
  }

  void Text::ComponentConstructor()
  {
    Super::ComponentConstructor();

    m_textMaterial = CreateTextMaterial();
    GetMaterialComponent()->SetFirstMaterial(m_textMaterial);

    // Valid until the first layout, which needs the parameters.
    VertexArray vertices;
    AppendEmptyQuad(vertices, Vec3(0.0f));
    MeshPtr mesh               = GetMeshComponent()->GetMeshVal();
    mesh->m_clientSideVertices = vertices;
    mesh->CalculateAABB();
  }

  void Text::ParameterConstructor()
  {
    Super::ParameterConstructor();

    // The material is the text's own and the atlas is not something to size by.
    ParamMaterial().m_exposed              = false;
    ParamUpdateSizeFromTexture().m_exposed = false;

    Text_Define("Text", TextCategory.Name, TextCategory.Priority, true, true, Multiline());
    Font_Define(TextDefaultFont, TextCategory.Name, TextCategory.Priority, true, true, ResourceFilePicker("Fonts"));

    // Applied while dragging. A new whole pixel size rasterizes a new atlas; the one left behind is released with
    // its last user, so a drag does not pile atlases up.
    FontSize_Define(TextDefaultFontSize,
                    TextCategory.Name,
                    TextCategory.Priority,
                    true,
                    true,
                    {false, true, TextMinFontSize, TextMaxFontSize, TextFontSizeStep});

    Color_Define(Vec3(1.0f), TextCategory.Name, TextCategory.Priority, true, true, {true});
    Opacity_Define(1.0f,
                   TextCategory.Name,
                   TextCategory.Priority,
                   true,
                   true,
                   {false, true, 0.0f, 1.0f, TextOpacityStep});

    MultiChoiceVariant horizontal;
    horizontal.Choices.push_back(CreateMultiChoiceParameter("Left", (int) HorizontalAlign::Left));
    horizontal.Choices.push_back(CreateMultiChoiceParameter("Center", (int) HorizontalAlign::Center));
    horizontal.Choices.push_back(CreateMultiChoiceParameter("Right", (int) HorizontalAlign::Right));
    horizontal.CurrentVal.Index = (uint) HorizontalAlign::Left;
    HorizontalAlignment_Define(horizontal, TextCategory.Name, TextCategory.Priority, true, true);

    MultiChoiceVariant vertical;
    vertical.Choices.push_back(CreateMultiChoiceParameter("Top", (int) VerticalAlign::Top));
    vertical.Choices.push_back(CreateMultiChoiceParameter("Middle", (int) VerticalAlign::Middle));
    vertical.Choices.push_back(CreateMultiChoiceParameter("Bottom", (int) VerticalAlign::Bottom));
    vertical.CurrentVal.Index = (uint) VerticalAlign::Top;
    VerticalAlignment_Define(vertical, TextCategory.Name, TextCategory.Priority, true, true);

    WordWrap_Define(false, TextCategory.Name, TextCategory.Priority, true, true);
    AutoSize_Define(true, TextCategory.Name, TextCategory.Priority, true, true);
    ClipToBounds_Define(true, TextCategory.Name, TextCategory.Priority, true, true);

    FitSize_Define([this]() -> void { FitSizeToText(); }, TextCategory.Name, TextCategory.Priority, true, true);
  }

  void Text::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    const auto relayoutFn = [this](Value& oldVal, Value& newVal) -> void { UpdateGeometry(false); };
    ParamText().m_onValueChangedFn.push_back(relayoutFn);
    ParamFont().m_onValueChangedFn.push_back(relayoutFn);
    ParamFontSize().m_onValueChangedFn.push_back(relayoutFn);
    ParamHorizontalAlignment().m_onValueChangedFn.push_back(relayoutFn);
    ParamVerticalAlignment().m_onValueChangedFn.push_back(relayoutFn);

    const auto sizingFn = [this](Value& oldVal, Value& newVal) -> void
    {
      UpdateEditableParams();
      UpdateGeometry(false);
    };
    ParamWordWrap().m_onValueChangedFn.push_back(sizingFn);
    ParamAutoSize().m_onValueChangedFn.push_back(sizingFn);

    ParamClipToBounds().m_onValueChangedFn.push_back([this](Value& oldVal, Value& newVal) -> void
                                                     { InvalidateRenderClip(); });

    // Also runs after deserialization, which rebuilds the events: the flags follow the loaded AutoSize.
    UpdateEditableParams();

    const auto recolorFn = [this](Value& oldVal, Value& newVal) -> void { UpdateTextMaterial(); };
    ParamColor().m_onValueChangedFn.push_back(recolorFn);
    ParamOpacity().m_onValueChangedFn.push_back(recolorFn);
  }

  void Text::DeserializeComponents(const SerializationFileInfo& info, XmlNode* entityNode)
  {
    // Keep the components built in the constructor: the material is dynamic and never saved, and the mesh is
    // rebuilt from the parameters.
  }

  XmlNode* Text::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
  {
    // Surface reads the anchors and lays the glyphs out through CreateQuat.
    XmlNode* node = Super::DeSerializeImp(info, parent);
    UpdateTextMaterial();

    return node;
  }

  void Text::CreateQuat()
  {
    if (m_fontAtlas == nullptr)
    {
      UpdateFontAtlas();
    }

    const BoundingBox& box = GetBoundingBox();
    const float depth      = box.min.z;

    VertexArray vertices;
    if (m_fontAtlas != nullptr)
    {
      const float boxWidth  = box.max.x - box.min.x;
      const float boxHeight = box.max.y - box.min.y;

      std::vector<Line> lines;
      BreakLines(GetWordWrapVal() ? boxWidth : 0.0f, lines);

      const float lineHeight = m_fontAtlas->GetLineHeight();
      const float ascent     = m_fontAtlas->GetAscent();
      const float textHeight =
          (float) (std::max<size_t>(lines.size(), 1) - 1) * lineHeight + ascent - m_fontAtlas->GetDescent();

      // Layout runs in pixels from the top left of the box, y downwards. Whole pixel origins keep the glyphs
      // on the texel grid of the 1:1 ui camera.
      float top = 0.0f;
      switch ((VerticalAlign) GetVerticalAlignmentVal().GetValue<int>())
      {
        case VerticalAlign::Middle:
          top = (boxHeight - textHeight) * 0.5f;
          break;
        case VerticalAlign::Bottom:
          top = boxHeight - textHeight;
          break;
        default:
          break;
      }

      const HorizontalAlign hAlign = (HorizontalAlign) GetHorizontalAlignmentVal().GetValue<int>();
      const Vec2 origin            = Vec2(std::floor(box.min.x), std::floor(box.max.y));

      vertices.reserve(GetTextVal().size() * VerticesPerGlyph);
      for (size_t lineIndex = 0; lineIndex < lines.size(); lineIndex++)
      {
        const Line& line = lines[lineIndex];

        float left       = 0.0f;
        if (hAlign == HorizontalAlign::Center)
        {
          left = (boxWidth - line.width) * 0.5f;
        }
        else if (hAlign == HorizontalAlign::Right)
        {
          left = boxWidth - line.width;
        }

        float pen            = std::floor(left);
        const float baseline = std::floor(top) + ascent + (float) lineIndex * lineHeight;

        uint previous        = 0;
        for (uint codepoint : line.codepoints)
        {
          if (previous != 0)
          {
            pen += m_fontAtlas->GetKerning(previous, codepoint);
          }
          previous = codepoint;

          GlyphQuad quad;
          if (m_fontAtlas->GetGlyphQuad(codepoint, pen, baseline, quad))
          {
            const Vec2 topLeft     = Vec2(origin.x + quad.min.x, origin.y - quad.min.y);
            const Vec2 bottomRight = Vec2(origin.x + quad.max.x, origin.y - quad.max.y);
            AppendGlyph(vertices, topLeft, bottomRight, depth, quad);
          }
        }
      }
    }

    if (vertices.empty())
    {
      AppendEmptyQuad(vertices, box.min);
    }

    MeshPtr mesh               = GetMeshComponent()->GetMeshVal();
    mesh->m_clientSideVertices = vertices;
    mesh->CalculateAABB();
  }

  MaterialPtr Text::CreateTextMaterial()
  {
    // Not stored in the material manager and without a file: the material carries this text's atlas and color,
    // nothing else may share it, and a dynamic material is skipped when the scene is saved.
    MaterialPtr material = GetMaterialManager()->GetCopyOfUIMaterial(false);
    material->SetFile("");
    material->SetFragmentShaderVal(GetShaderManager()->Create<Shader>(ShaderPath(TextFragmentShader, true)));
    material->SetDiffuseTextureVal(nullptr);
    material->blendFunction = BlendFunction::SRC_ALPHA_ONE_MINUS_SRC_ALPHA;

    return material;
  }

  void Text::EnsureTextMaterial()
  {
    if (m_textMaterial == nullptr)
    {
      m_textMaterial = CreateTextMaterial();
    }

    // A copied entity starts with the material list of its source; it gets its own material here.
    if (MaterialComponentPtr matCom = GetMaterialComponent())
    {
      if (matCom->GetFirstMaterial() != m_textMaterial)
      {
        matCom->SetFirstMaterial(m_textMaterial);
      }
    }

    // Written without the change event, which would rebuild the geometry from inside a rebuild.
    ParamMaterial().GetVar<MaterialPtr>() = m_textMaterial;
  }

  void Text::UpdateTextMaterial()
  {
    EnsureTextMaterial();

    TexturePtr atlasTexture = m_fontAtlas != nullptr ? m_fontAtlas->GetTexture() : nullptr;
    if (m_textMaterial->GetDiffuseTextureVal() != atlasTexture)
    {
      m_textMaterial->SetDiffuseTextureVal(atlasTexture);

      // A new atlas is not on the gpu yet (see FontAtlas::Load) and an initiated material does not look at its
      // textures again, so it is re initiated by the next draw, which uploads the atlas.
      if (atlasTexture != nullptr && !atlasTexture->m_initiated)
      {
        m_textMaterial->UnInit();
      }
    }

    m_textMaterial->SetColorVal(GetColorVal());
    m_textMaterial->SetAlphaVal(GetOpacityVal());
  }

  void Text::UpdateFontAtlas()
  {
    String font = GetFontVal();
    if (font.empty())
    {
      font = TextDefaultFont;
    }

    m_fontAtlas = GetUIManager()->GetFontAtlas(FontPath(font), GetFontSizeVal());
    if (m_fontAtlas == nullptr && font != TextDefaultFont)
    {
      TK_WRN("Text \"%s\" falls back to the default font.", GetNameVal().c_str());
      m_fontAtlas = GetUIManager()->GetFontAtlas(FontPath(TextDefaultFont), GetFontSizeVal());
    }
  }

  float Text::LineInkRight(const Line& line) const
  {
    float inkRight = 0.0f;
    float pen      = 0.0f;
    uint previous  = 0;
    for (uint codepoint : line.codepoints)
    {
      if (previous != 0)
      {
        pen += m_fontAtlas->GetKerning(previous, codepoint);
      }
      previous = codepoint;

      GlyphQuad quad;
      if (m_fontAtlas->GetGlyphQuad(codepoint, pen, 0.0f, quad))
      {
        inkRight = glm::max(inkRight, quad.max.x);
      }
    }

    return inkRight;
  }

  Vec2 Text::MeasureText(float wrapWidth) const
  {
    if (m_fontAtlas == nullptr)
    {
      return GetSizeVal();
    }

    std::vector<Line> lines;
    BreakLines(wrapWidth, lines);

    float width = 0.0f;
    for (const Line& line : lines)
    {
      width = glm::max(width, glm::max(line.width, LineInkRight(line)));
    }

    const float lineCount = (float) std::max<size_t>(lines.size(), 1);
    const float height =
        (lineCount - 1.0f) * m_fontAtlas->GetLineHeight() + m_fontAtlas->GetAscent() - m_fontAtlas->GetDescent();

    // An empty text keeps a sliver of a box, so it can still be seen and picked in the editor.
    return Vec2(std::ceil(glm::max(width, TextMinBoxWidth)), std::ceil(height));
  }

  Vec2 Text::GetAlignmentPivot() const
  {
    // The box spans [pivot * size, pivot * size + size] around the entity's position, y up.
    Vec2 pivot(0.0f);
    switch ((HorizontalAlign) GetHorizontalAlignmentVal().GetValue<int>())
    {
      case HorizontalAlign::Center:
        pivot.x = -0.5f;
        break;
      case HorizontalAlign::Right:
        pivot.x = -1.0f;
        break;
      default:
        break;
    }

    switch ((VerticalAlign) GetVerticalAlignmentVal().GetValue<int>())
    {
      case VerticalAlign::Top:
        pivot.y = -1.0f;
        break;
      case VerticalAlign::Middle:
        pivot.y = -0.5f;
        break;
      default:
        break;
    }

    return pivot;
  }

  bool Text::ApplyAutoSize()
  {
    if (m_fontAtlas == nullptr)
    {
      return false;
    }

    // WordWrap needs a width to wrap at, so it keeps the width it was given and only the height follows.
    const bool wrap = GetWordWrapVal();
    Vec2 size       = MeasureText(wrap ? GetSizeVal().x : 0.0f);
    if (wrap)
    {
      size.x = GetSizeVal().x;
    }

    const Vec2 pivot = GetAlignmentPivot();

    // A centered box of odd size has its edges on half pixels, which blurs the glyphs and lets the clip cut half
    // a pixel off; an even size keeps both on the pixel grid.
    // The wrapped width is the user's and stays as given.
    if (pivot.x == -0.5f && !wrap)
    {
      size.x = 2.0f * std::ceil(size.x * 0.5f);
    }

    if (pivot.y == -0.5f)
    {
      size.y = 2.0f * std::ceil(size.y * 0.5f);
    }

    const bool sizeChanged  = !VecAllEqual(size, GetSizeVal());
    const bool pivotChanged = !VecAllEqual(pivot, GetPivotOffsetVal());
    if (!sizeChanged && !pivotChanged)
    {
      return false;
    }

    // One rebuild for both: the pivot is written silently and the size, if it changed, through its event.
    if (sizeChanged)
    {
      ParamPivotOffset().GetVar<Vec2>() = pivot;
      SetSizeVal(size);
    }
    else
    {
      SetPivotOffsetVal(pivot);
    }

    return true;
  }

  void Text::UpdateEditableParams()
  {
    const bool autoSize           = GetAutoSizeVal();
    ParamSize().m_editable        = !autoSize || GetWordWrapVal();
    ParamPivotOffset().m_editable = !autoSize;
    ParamFitSize().m_editable     = !autoSize;
  }

  float Text::MeasureCodepoints(const std::vector<uint>& codepoints) const
  {
    if (m_fontAtlas == nullptr)
    {
      return 0.0f;
    }

    float width   = 0.0f;
    uint previous = 0;
    for (uint codepoint : codepoints)
    {
      if (previous != 0)
      {
        width += m_fontAtlas->GetKerning(previous, codepoint);
      }

      width    += m_fontAtlas->GetAdvance(codepoint);
      previous  = codepoint;
    }

    return width;
  }

  void Text::BreakLines(float wrapWidth, std::vector<Line>& lines) const
  {
    lines.clear();

    std::vector<uint> codepoints;
    DecodeUtf8(GetTextVal(), codepoints);

    // Paragraphs end at line feeds. A carriage return of a Windows line end is dropped.
    std::vector<std::vector<uint>> paragraphs(1);
    for (uint codepoint : codepoints)
    {
      if (codepoint == LineFeedCodepoint)
      {
        paragraphs.emplace_back();
      }
      else if (codepoint != CarriageReturnCodepoint)
      {
        paragraphs.back().push_back(codepoint);
      }
    }

    for (const std::vector<uint>& paragraph : paragraphs)
    {
      if (wrapWidth <= 0.0f)
      {
        lines.push_back({paragraph, MeasureCodepoints(paragraph)});
        continue;
      }

      // Greedy word wrap at spaces. A word wider than the box stays on a line of its own and overflows it.
      std::vector<uint> current;
      std::vector<uint> word;
      size_t start = 0;
      while (start <= paragraph.size())
      {
        size_t end = start;
        while (end < paragraph.size() && paragraph[end] != SpaceCodepoint)
        {
          end++;
        }

        word.assign(paragraph.begin() + start, paragraph.begin() + end);

        if (current.empty())
        {
          current = word;
        }
        else
        {
          std::vector<uint> candidate = current;
          candidate.push_back(SpaceCodepoint);
          candidate.insert(candidate.end(), word.begin(), word.end());

          if (MeasureCodepoints(candidate) <= wrapWidth)
          {
            current = std::move(candidate);
          }
          else
          {
            lines.push_back({current, MeasureCodepoints(current)});
            current = word;
          }
        }

        start = end + 1;
      }

      lines.push_back({current, MeasureCodepoints(current)});
    }
  }

} // namespace ToolKit
