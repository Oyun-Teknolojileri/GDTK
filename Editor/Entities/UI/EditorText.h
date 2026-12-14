/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file EditorText.h Editor side of the Text entity: the box it is selected by.
 */

#include "EditorTypes.h"

#include <Text.h>

namespace ToolKit
{
  namespace Editor
  {

    /**
     * Text with a selection proxy. The selection outline is drawn around the meshes of the selected entities, which
     * for a text would trace every glyph; EditorRenderer outlines this filled quad over the text box instead.
     */
    class TK_EDITOR_API EditorText : public Text
    {
     public:
      TKDeclareClass(EditorText, Text);

      EditorText();
      virtual ~EditorText();

      void NativeConstruct() override;
      void UpdateGeometry(bool byTexture) override;

      /** Returns the filled quad over the text box, moved to the text's current transform. */
      EntityPtr GetSelectionProxy();

     protected:
      /** Copies the text and builds the copy's own proxy. */
      Entity* CopyTo(Entity* other) const override;

      /** Deserializes the text and fits the proxy to the loaded box. */
      XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;

     private:
      /** Rebuilds the proxy quad from the text box. */
      void UpdateSelectionProxy();

     private:
      EntityPtr m_selectionProxy = nullptr;
    };

  } // namespace Editor
} // namespace ToolKit
