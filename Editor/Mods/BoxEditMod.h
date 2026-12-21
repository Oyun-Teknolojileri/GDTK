/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "Action.h"
#include "BoxEditGizmo.h"
#include "Mod.h"

#include <functional>

namespace ToolKit
{
  namespace Editor
  {

    /** Generic interface for a box-editable target (component or entity). */
    struct BoxEditContext
    {
      std::function<BoundingBox()> GetBoundingBox; //!< Local-space bounding box.
      std::function<Mat4()> GetWorldTransform;     //!< World transform (rotation + translation, no scale).
      std::function<Vec3()> GetSize;
      std::function<Vec3()> GetPositionOffset;
      std::function<void(const Vec3&)> SetSize;
      std::function<void(const Vec3&)> SetPositionOffset;
      bool ownGeometry      = false; //!< The box is around the entity's own meshes, not a room it stands in.
      bool worldAligned     = false; //!< What the box holds lies along the world axes, turning it only wastes room.
      bool worldSpaceOffset = false; //!< If true, offset is applied in world space along face normal.

      bool IsValid() const
      {
        return GetBoundingBox && GetWorldTransform && GetSize && GetPositionOffset && SetSize && SetPositionOffset;
      }
    };

    // BoxEditMod
    //////////////////////////////////////////

    class TK_EDITOR_API BoxEditMod : public BaseMod
    {
     public:
      explicit BoxEditMod(ModId id);
      virtual ~BoxEditMod();

      void Init() override;
      void UnInit() override;
      void Update(float deltaTime) override;
      void Signal(SignalId signal) override;

      /** Shows or hides the see through walls of the edited boxes, X while the tool is on. */
      void ToggleXRay();

      /**
       * The boxes to show as see through walls: that of every selected entity the tool can edit, none
       * while the x-ray is off.
       * @param boxes Gets a world transform per box that takes the cube of side one around the origin to it.
       * @param color Gets the color of the walls, picked by the current selection.
       */
      void GetXRayBoxes(std::vector<Mat4>& boxes, Vec3& color) const;

      /**
       * Fits the box of the current selection to the room around it, the C key whichever tool is on.
       * Works on every box this tool can edit; undone in one step.
       */
      static void FitSelection();

     private:
      /** Returns true if the current selection has a box-editable component. */
      bool TryUpdateGizmoFromSelection();

      /**
       * Reports the selection the tool can not work on, once per selection. The context is
       * refused for an entity that has no volume to edit, which stays selected over many frames,
       * so the status message and the log line are not repeated for the same entity.
       */
      void ReportUnavailableSelection();

     public:
      /** Tries to build a BoxEditContext from the entity's components or the entity itself. */
      static BoxEditContext BuildContextFromEntity(EntityPtr ntt);

     private:
      /** Begins a drag operation on the gizmo. */
      void BeginDrag(const Vec2& mousePos);

      /** Continues the drag operation. */
      void UpdateDrag(const Vec2& mousePos);

      /** Ends the drag operation. */
      void EndDrag();

     public:
      BoxEditGizmoPtr m_gizmo;

     private:
      bool m_xray        = false;
      bool m_dragging    = false;
      BoxFace m_dragFace = BoxFace::None;
      PlaneEquation m_dragPlane;
      Vec3 m_dragStartPoint;
      Vec3 m_dragStartSize;
      Vec3 m_dragStartOffset;
      BoxEditContext m_dragContext;
      Action* m_dragAction        = nullptr;
      ObjectId m_reportedEntityId = NullHandle; //!< Selection the unavailable report was made for.
    };

    /** The box edit tool if it is the active one, null otherwise. */
    TK_EDITOR_API BoxEditMod* GetActiveBoxEditMod();

    // BoxEditAction
    //////////////////////////////////////////

    class TK_EDITOR_API BoxEditAction : public Action
    {
     public:
      explicit BoxEditAction(EntityPtr ntt);
      virtual ~BoxEditAction();

      void Undo() override;
      void Redo() override;

     private:
      void Swap();

     private:
      EntityPtr m_entity;
      Vec3 m_size;
      Vec3 m_offset;
      Mat4 m_transform;
    };

  } // namespace Editor
} // namespace ToolKit
