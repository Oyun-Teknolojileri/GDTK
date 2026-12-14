/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

/**
 * @file CollideAndSlideEditor.cpp Editor side of the collide and slide module.
 *
 * The runtime half of the module is compiled into the engine and knows nothing about the editor. This file is
 * the other half: it is compiled into Editor.exe (Editor/CMakeLists.txt adds this folder) and plugs into the
 * editor only through EditorApi.h, so no editor source names the module:
 *   - the collision shape of the selected physics bodies, or of every body, as debug lines, plus the mesh
 *     collider triangles the solver actually tested;
 *   - the ShowPhysicsBodies console command that switches between the two;
 *   - the Physics Body Component entry of the Add Component menu.
 *
 * Everything registers from a static initializer. The registries in EditorApi are function local statics, so
 * they exist by then, and the callbacks capture no engine object (see EditorApi.h).
 */

#include "EditorApi.h"

#include <CollideAndSlide.h>
#include <PhysicsBodyComponent.h>
#include <Primative.h>
#include <Scene.h>

namespace ToolKit
{
  namespace CollideAndSlideEditor
  {

    namespace
    {
      /** Collision shape of a static body. */
      const Vec3 StaticBodyColor           = Vec3(0.3f, 0.9f, 0.4f);

      /** Collision shape of a kinematic body, the ones code moves. */
      const Vec3 KinematicBodyColor        = Vec3(1.0f, 0.6f, 0.15f);

      /** Collision shape of a disabled body, which the solver ignores. */
      const Vec3 DisabledBodyColor         = Vec3(0.5f);

      /** Triangles of a mesh collider that the solver handed to the narrow phase. */
      const Vec3 TestedTriangleColor       = Vec3(1.0f, 0.9f, 0.1f);

      constexpr float BodyLineWidth        = 1.0f;

      const String ModuleName              = "CollideAndSlide";
      const String ShowPhysicsBodiesCmd    = "ShowPhysicsBodies";

      /** Draw every body in the scene, not only the selected ones. Plain state, no engine object. */
      bool g_showAllBodies                 = false;

      /** True for 1, true and on; the console hands the words over as typed. */
      bool ParseBool(const String& word) { return word == "1" || word == "true" || word == "on"; }

      void ShowPhysicsBodiesExec(Editor::TagArgArray tagArgs)
      {
        if (tagArgs.empty() || tagArgs.front().second.empty())
        {
          Editor::WriteConsoleLine("usage: " + ShowPhysicsBodiesCmd + " <1 | 0>", LogType::Command);
          return;
        }

        g_showAllBodies = ParseBool(tagArgs.front().second.front());
        Editor::WriteConsoleLine(g_showAllBodies ? "Drawing every physics body." : "Drawing the selected physics bodies.",
                                 LogType::Command);
      }

      /**
       * The collision shape of the selected bodies, or of every body. One line batch per body state, so a level
       * full of bodies is three draws. A mesh collider is drawn as its bounds box, and the triangles of it the
       * solver tested since the last frame are drawn on top as their own batch.
       */
      void DrawPhysicsBodies(Scene* scene, const EntityPtrArray& selected, EntityPtrArray& debugObjects)
      {
        // The solver records only while something can draw it. Moves that run between two draws (a game playing
        // in the editor) add to the set this frame takes.
        CollideAndSlide::SetTriangleRecording(true);
        CollideAndSlide::TakeTestedTriangles();

        Vec3Array staticLines;
        Vec3Array kinematicLines;
        Vec3Array disabledLines;
        Vec3Array triangleLines;

        const EntityPtrArray& candidates = g_showAllBodies ? scene->GetEntities() : selected;
        for (const EntityPtr& ntt : candidates)
        {
          const PhysicsBodyComponent* body = ntt->GetComponentFast<PhysicsBodyComponent>();
          if (body == nullptr)
          {
            continue;
          }

          Vec3Array& lines = !body->IsCollidable() ? disabledLines
                                                   : (body->IsKinematic() ? kinematicLines : staticLines);
          body->AppendDebugLines(lines);

          if (body->IsCollidable())
          {
            CollideAndSlide::AppendTestedTriangles(ntt->GetIdVal(), triangleLines);
          }
        }

        const std::pair<Vec3Array*, Vec3> batches[] = {
            {&staticLines,    StaticBodyColor    },
            {&kinematicLines, KinematicBodyColor },
            {&disabledLines,  DisabledBodyColor  },
            {&triangleLines,  TestedTriangleColor}
        };

        for (const std::pair<Vec3Array*, Vec3>& batch : batches)
        {
          if (!batch.first->empty())
          {
            LineBatchPtr lines = MakeNewPtr<LineBatch>();
            lines->Generate(*batch.first, batch.second, DrawType::Line, BodyLineWidth);
            debugObjects.push_back(lines);
          }
        }
      }

      /** Registers the module's editor contributions while the editor executable initializes. */
      struct EditorRegistration
      {
        EditorRegistration()
        {
          Editor::RegisterComponentMenuItem("Physics",
                                            PhysicsBodyComponent::StaticClass()->Name,
                                            "Physics Body Component");
          Editor::RegisterConsoleCommand(ShowPhysicsBodiesCmd, ShowPhysicsBodiesExec);
          Editor::RegisterDebugDrawFn(ModuleName, DrawPhysicsBodies);
        }
      } g_editorRegistration;

    } // namespace

  } // namespace CollideAndSlideEditor
} // namespace ToolKit
