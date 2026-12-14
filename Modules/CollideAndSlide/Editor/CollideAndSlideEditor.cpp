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
 *   - the TakePhysicsSnapshot and VerifyPhysicsSnapshot console commands, which save the last seconds of solver
 *     moves and the colliders they ran against to a file, and check that running those moves again from it gives
 *     the recorded results (PhysicsSnapshot.h);
 *   - Modules -> CollideAndSlide: the Show Physics Bodies checkbox and the two snapshot commands;
 *   - the Physics Body Component entry of the Add Component menu.
 *
 * Everything registers from a static initializer. The registries in EditorApi are function local statics, so
 * they exist by then, and the callbacks capture no engine object (see EditorApi.h).
 */

#include "EditorApi.h"

#include <CollideAndSlide.h>
#include <PhysicsBodyComponent.h>
#include <PhysicsSnapshot.h>
#include <Primative.h>
#include <Scene.h>

#include <filesystem>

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

      const String TakeSnapshotCmd         = "TakePhysicsSnapshot";
      const String VerifySnapshotCmd       = "VerifyPhysicsSnapshot";

      /** Most differing moves a replay prints to the console. */
      constexpr size_t MaxReplayLines      = 50;

      /** File extension of a physics snapshot. */
      const String SnapshotExtension       = ".tkphys";

      /** Draw every body in the scene, not only the selected ones. Plain state, no engine object. */
      bool g_showAllBodies                 = false;

      /** The snapshot written last, what VerifyPhysicsSnapshot checks when it is given no path. */
      String g_lastSnapshotPath;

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

      /** Snapshots go next to the project, beside the frame captures: <project>/Captures/Physics. */
      String SnapshotFolder()
      {
        std::error_code error;
        std::filesystem::path folder = std::filesystem::path(ResourcePath()) / ".." / "Captures" / "Physics";
        folder                       = std::filesystem::weakly_canonical(folder, error);
        return folder.generic_string();
      }

      /** TakePhysicsSnapshot [label]: the active colliders and the latest moves, written to a new file. */
      void TakeSnapshotExec(Editor::TagArgArray tagArgs)
      {
        ScenePtr scene = GetSceneManager()->GetCurrentScene();
        PhysicsSnapshot snapshot;
        if (!snapshot.Capture(scene.get()))
        {
          Editor::WriteConsoleLine("No scene to take a physics snapshot of.", LogType::Error);
          return;
        }

        String label = "physics";
        if (!tagArgs.empty() && !tagArgs.front().second.empty())
        {
          label = tagArgs.front().second.front();
        }

        const String folder = SnapshotFolder();
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        const String path = folder + "/" + label + "_" + GetLocalTimeStamp() + SnapshotExtension;

        if (!snapshot.Save(path))
        {
          Editor::WriteConsoleLine("Can not write " + path, LogType::Error);
          return;
        }

        size_t kinematic = 0;
        for (const PhysicsSnapshotBody& body : snapshot.m_bodies)
        {
          kinematic += body.kinematic ? 1 : 0;
        }

        const double seconds = snapshot.m_moves.empty() ? 0.0 : snapshot.m_moves.back().time;
        g_lastSnapshotPath   = path;
        Editor::WriteConsoleLine(Format("Physics snapshot: %zu colliders (%zu kinematic), %zu moves over %.1f s -> %s",
                                        snapshot.m_bodies.size(),
                                        kinematic,
                                        snapshot.m_moves.size(),
                                        seconds,
                                        path.c_str()),
                                 LogType::Command);
        if (snapshot.m_moves.empty())
        {
          Editor::WriteConsoleLine("No moves were recorded: nothing has moved through the solver since the editor "
                                   "started.",
                                   LogType::Warning);
        }
      }

      /**
       * VerifyPhysicsSnapshot [path]: runs the snapshot's moves through the solver again and compares them with the
       * recording. Nothing is drawn; it answers whether the file still reproduces what happened, right after it is
       * taken (it should) and after a solver change (the moves that differ are the ones the change touched).
       */
      void VerifySnapshotExec(Editor::TagArgArray tagArgs)
      {
        String path = g_lastSnapshotPath;
        if (!tagArgs.empty() && !tagArgs.front().second.empty())
        {
          path = tagArgs.front().second.front();
        }

        if (path.empty())
        {
          Editor::WriteConsoleLine("usage: " + VerifySnapshotCmd + " <file" + SnapshotExtension + ">", LogType::Command);
          return;
        }

        PhysicsSnapshot snapshot;
        if (!snapshot.Load(path))
        {
          Editor::WriteConsoleLine("Not a physics snapshot, or it can not be read: " + path, LogType::Error);
          return;
        }

        // A window holds a few hundred moves; only the ones that differ are worth a console line.
        StringArray report;
        const int mismatches = snapshot.Replay(&report, true);
        for (size_t i = 0; i < report.size() && i < MaxReplayLines; i++)
        {
          Editor::WriteConsoleLine(report[i], LogType::Warning);
        }

        Editor::WriteConsoleLine(Format("Verified %zu moves against %zu colliders: %d differ from the recording.",
                                        snapshot.m_moves.size(),
                                        snapshot.m_bodies.size(),
                                        mismatches),
                                 mismatches == 0 ? LogType::Command : LogType::Warning);
      }

      /**
       * The collision shape of the selected bodies, or of every body. One line batch per body state, so a level
       * full of bodies is three draws. A mesh collider is drawn only as the triangles of it the solver tested
       * since the last frame, in their own batch: its bounds box said nothing the triangles do not, and a level
       * of mesh colliders turned it into a line batch large enough to slow the editor down.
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

          const bool meshCollider = body->GetShapeVal().GetEnum<PhysicsShapeType>() == PhysicsShapeType::Mesh;
          if (!meshCollider)
          {
            Vec3Array& lines = !body->IsCollidable() ? disabledLines
                                                     : (body->IsKinematic() ? kinematicLines : staticLines);
            body->AppendDebugLines(lines);
          }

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
          Editor::RegisterConsoleCommand(TakeSnapshotCmd, TakeSnapshotExec);
          Editor::RegisterConsoleCommand(VerifySnapshotCmd, VerifySnapshotExec);

          // A snapshot carries the moves that led to it, so the editor keeps the last PhysicsSnapshot::WindowSeconds
          // of them for as long as it runs. This is development time; a game never turns it on.
          PhysicsSnapshot::SetRecording(true);
          Editor::RegisterDebugDrawFn(ModuleName, DrawPhysicsBodies);

          Editor::RegisterModuleMenuCheckbox(ModuleName,
                                             "Show Physics Bodies",
                                             []() { return g_showAllBodies; },
                                             []() { g_showAllBodies = !g_showAllBodies; });
          Editor::RegisterModuleMenuItem(ModuleName,
                                         "Take Physics Snapshot",
                                         []() { TakeSnapshotExec(Editor::TagArgArray()); });
          Editor::RegisterModuleMenuItem(ModuleName,
                                         "Verify Last Snapshot",
                                         []() { VerifySnapshotExec(Editor::TagArgArray()); },
                                         []() { return !g_lastSnapshotPath.empty(); });
        }
      } g_editorRegistration;

    } // namespace

  } // namespace CollideAndSlideEditor
} // namespace ToolKit
