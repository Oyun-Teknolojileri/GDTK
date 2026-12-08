/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "ConsoleWindow.h"

#include "Action.h"
#include "App.h"
#include "EditorLightProbeVolumeComponent.h"
#include "EditorScene.h"
#include "EditorViewport.h"
#include "OutlinerWindow.h"
#include "ProjectThumbnail.h"
#include "TransformMod.h"
#include "WorkspaceTypes.h"

#include <DirectionComponent.h>
#include <Drawable.h>
#include <Mesh.h>
#include <PluginManager.h>

namespace ToolKit
{
  namespace Editor
  {

    TKDefineClass(ConsoleWindow, Window);

    TagArgCIt GetTag(const String& tag, const TagArgArray& tagArgs)
    {
      for (TagArgArray::const_iterator ta = tagArgs.cbegin(); ta != tagArgs.cend(); ta++)
      {
        if (ta->first == tag)
        {
          return ta;
        }
      }

      return tagArgs.end();
    }

    bool TagExist(const String& tag, const TagArgArray& tagArgs) { return GetTag(tag, tagArgs) != tagArgs.end(); }

    void ParseVec(Vec3& vec, TagArgCIt tagIt)
    {
      int maxIndx = glm::min(static_cast<int>(tagIt->second.size()), 3);
      for (int i = 0; i < maxIndx; i++)
      {
        vec[i] = static_cast<float>(std::atof(tagIt->second[i].c_str()));
      }
    }

    // Executors
    bool BoolCheck(const TagArg& arg)
    {
      if (arg.second.empty())
      {
        return false;
      }

      if (arg.second.front() == "1")
      {
        return true;
      }

      return false;
    }

    void BoolCheck(const TagArgArray& tagArgs, bool* val)
    {
      if (tagArgs.empty())
      {
        return;
      }

      *val = BoolCheck(tagArgs.front());
    }

    void ShowPickDebugExec(TagArgArray tagArgs)
    {
      BoolCheck(tagArgs, &GetApp()->m_showPickingDebug);

      if (!GetApp()->m_showPickingDebug)
      {
        EditorScenePtr currScene = GetApp()->GetCurrentScene();
        if (GetApp()->m_dbgArrow)
        {
          currScene->RemoveEntity(GetApp()->m_dbgArrow->GetIdVal());
          GetApp()->m_dbgArrow = nullptr;
        }

        if (GetApp()->m_dbgFrustum)
        {
          currScene->RemoveEntity(GetApp()->m_dbgFrustum->GetIdVal());
          GetApp()->m_dbgFrustum = nullptr;
        }
      }
    }

    void ShowOverlayExec(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showOverlayUI); }

    void ShowOverlayAlwaysExec(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showOverlayUIAlways); }

    void ShowModTransitionsExec(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showStateTransitionsDebug); }

    void TransformInternal(TagArgArray tagArgs, bool set)
    {
      EntityPtr ntt = GetApp()->GetCurrentScene()->GetCurrentSelection();
      if (ntt == nullptr)
      {
        return;
      }

      TransformationSpace ts                        = TransformationSpace::TS_WORLD;
      TagArgArray::const_iterator transformSpaceTag = GetTag("ts", tagArgs);
      if (transformSpaceTag != tagArgs.end())
      {
        if (!transformSpaceTag->second.empty())
        {
          String tsStr = transformSpaceTag->second.front();
          if (tsStr == "world")
          {
            ts = TransformationSpace::TS_WORLD;
          }

          if (tsStr == "local")
          {
            ts = TransformationSpace::TS_LOCAL;
          }
        }
      }

      ActionManager::GetInstance()->AddAction(new TransformAction(ntt));
      bool actionApplied = false;

      for (TagArg& tagIt : tagArgs)
      {
        String tag        = tagIt.first;
        StringArray& args = tagIt.second;

        if (tag.empty())
        {
          continue;
        }

        if (args.empty())
        {
          continue;
        }

        Vec3 transfrom;
        int maxIndx = glm::min(static_cast<int>(args.size()), 3);
        for (int i = 0; i < maxIndx; i++)
        {
          transfrom[i] = (float) (std::atof(args[i].c_str()));
        }

        if (tag == "r")
        {
          Quaternion qx = glm::angleAxis(glm::radians(transfrom.x), X_AXIS);
          Quaternion qy = glm::angleAxis(glm::radians(transfrom.y), Y_AXIS);
          Quaternion qz = glm::angleAxis(glm::radians(transfrom.z), Z_AXIS);
          Quaternion q  = qz * qy * qx;

          if (set)
          {
            ntt->m_node->SetOrientation(q, ts);
          }
          else
          {
            ntt->m_node->Rotate(q, ts);
          }
          actionApplied = true;
        }
        else if (tag == "s")
        {
          if (set)
          {
            ntt->m_node->SetScale(transfrom);
          }
          else
          {
            ntt->m_node->Scale(transfrom);
          }
          actionApplied = true;
        }
        else if (tag == "t")
        {
          if (set)
          {
            ntt->m_node->SetTranslation(transfrom, ts);
          }
          else
          {
            ntt->m_node->Translate(transfrom, ts);
          }
          actionApplied = true;
        }
      }

      if (!actionApplied)
      {
        ActionManager::GetInstance()->RemoveLastAction();
      }
    }

    void SetTransformExec(TagArgArray tagArgs) { TransformInternal(tagArgs, true); }

    void TransformExec(TagArgArray tagArgs) { TransformInternal(tagArgs, false); }

    void SetCameraTransformExec(TagArgArray tagArgs)
    {
      TagArgArray::const_iterator viewportTag = GetTag("v", tagArgs);
      if (viewportTag != tagArgs.end())
      {
        if (viewportTag->second.empty()) // Tag cant be empty.
        {
          return;
        }

        if (EditorViewportPtr vp = GetApp()->GetViewport(viewportTag->second[0]))
        {
          if (CameraPtr c = vp->GetCamera())
          {
            if (viewportTag->second.size() == 2)
            {
              Node* node = c->m_node;
              if (viewportTag->second[1] == "Top")
              {
                vp->m_cameraAlignment = CameraAlignment::Top;
                Quaternion ws         = glm::angleAxis(glm::pi<float>(), -Y_AXIS) *
                                        glm::angleAxis(glm::half_pi<float>(), X_AXIS) *
                                        glm::angleAxis(glm::pi<float>(), Y_AXIS);
                node->SetOrientation(ws, TransformationSpace::TS_WORLD);
                if (c->IsOrtographic())
                {
                  node->SetTranslation(Vec3(0.0f, 10.0f, 0.0f), TransformationSpace::TS_WORLD);
                }
              }

              if (viewportTag->second[1] == "Front")
              {
                vp->m_cameraAlignment = CameraAlignment::Front;
                node->SetOrientation(Quaternion());
                if (c->IsOrtographic())
                {
                  node->SetTranslation(Vec3(0.0f, 0.0f, 10.0f), TransformationSpace::TS_WORLD);
                }
              }

              if (viewportTag->second[1] == "Left")
              {
                vp->m_cameraAlignment = CameraAlignment::Left;
                Quaternion ws         = glm::angleAxis(glm::half_pi<float>(), -Y_AXIS);
                node->SetOrientation(ws, TransformationSpace::TS_WORLD);
                if (c->IsOrtographic())
                {
                  node->SetTranslation(Vec3(-10.0f, 0.0f, 0.0f), TransformationSpace::TS_WORLD);
                }
              }
            }

            TagArgArray::const_iterator translateTag = GetTag("t", tagArgs);
            if (translateTag != tagArgs.end())
            {
              Vec3 translate;
              ParseVec(translate, translateTag);
              c->m_node->SetTranslation(translate, TransformationSpace::TS_WORLD);
            }
          }
        }
      }
    }

    void ResetCameraExec(TagArgArray tagArgs)
    {
      if (EditorViewportPtr vp = GetApp()->GetActiveViewport())
      {
        vp->ResetCameraToDefault();
      }
    }

    void GetTransformExec(TagArgArray tagArgs)
    {
      EntityPtr e = GetApp()->GetCurrentScene()->GetCurrentSelection();
      if (e != nullptr)
      {
        auto PrintTransform = [e](TransformationSpace ts) -> void
        {
          Quaternion q = e->m_node->GetOrientation(ts);
          Vec3 t       = e->m_node->GetTranslation(ts);
          Vec3 s       = e->m_node->GetScale();

          if (ConsoleWindowPtr cwnd = GetApp()->GetConsole())
          {
            String str = "T: " + glm::to_string(t);
            cwnd->AddLog(str);
            str = "R: " + glm::to_string(glm::degrees(glm::eulerAngles(q)));
            cwnd->AddLog(str);
            str = "S: " + glm::to_string(s);
            cwnd->AddLog(str);
          }
        };

        if (tagArgs.empty())
        {
          return;
        }
        if (tagArgs.front().second.empty())
        {
          return;
        }

        String tsStr = tagArgs.front().second.front();
        if (tsStr == "world")
        {
          PrintTransform(TransformationSpace::TS_WORLD);
        }

        if (tsStr == "local")
        {
          PrintTransform(TransformationSpace::TS_LOCAL);
        }
      }
    }

    void SetTransformOrientationExec(TagArgArray tagArgs)
    {
      if (tagArgs.empty())
      {
        return;
      }
      if (tagArgs.front().second.empty())
      {
        return;
      }

      String tsStr = tagArgs.front().second.front();
      if (tsStr == "world")
      {
        GetApp()->m_transformSpace = TransformationSpace::TS_WORLD;
      }

      if (tsStr == "local")
      {
        GetApp()->m_transformSpace = TransformationSpace::TS_LOCAL;
      }

      BaseMod* mod = ModManager::GetInstance()->m_modStack.back();
      if (TransformMod* tsm = dynamic_cast<TransformMod*>(mod))
      {
        tsm->Signal(TransformMod::m_backToStart);
      }
    }

    void ImportSlient(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_importSlient); }

    void BakeLightProbeExec(TagArgArray tagArgs)
    {
      EditorScenePtr scene = GetApp()->GetCurrentScene();
      if (scene == nullptr)
      {
        WriteConsoleLine("BakeLightProbe: there is no current scene.", LogType::Error);
        return;
      }

      // An argument names the entity, otherwise the selected one is used and then the first
      // volume in the scene, so a scene with a single probe volume needs no argument at all.
      String wanted;
      if (!tagArgs.empty() && !tagArgs.front().second.empty())
      {
        wanted = tagArgs.front().second.front();
      }

      EditorLightProbeVolumeComponent* target = nullptr;
      EntityPtrArray selection;
      scene->GetSelectedEntities(selection);

      auto pickFrom = [&](const EntityPtrArray& entities) -> void
      {
        for (const EntityPtr& ntt : entities)
        {
          if (ntt == nullptr || (target != nullptr))
          {
            continue;
          }

          if (!wanted.empty() && ntt->GetNameVal() != wanted)
          {
            continue;
          }

          if (EditorLightProbeVolumeComponent* comp =
                  ntt->GetComponentFast<EditorLightProbeVolumeComponent>())
          {
            target = comp;
          }
        }
      };

      pickFrom(selection);
      if (target == nullptr)
      {
        pickFrom(scene->GetEntities());
      }

      if (target == nullptr)
      {
        WriteConsoleLine("BakeLightProbe: no light probe volume" +
                             (wanted.empty() ? String("") : " on '" + wanted + "'") + " in this scene.",
                         LogType::Error);
        return;
      }

      if (target->IsBaking())
      {
        WriteConsoleLine("BakeLightProbe: a bake is already running.", LogType::Warning);
        return;
      }

      target->RequestBake();
      WriteConsoleLine("BakeLightProbe: started, watch the component in the inspector.", LogType::Memo);
    }

    void BakeLightmapsExec(TagArgArray tagArgs)
    {
      EditorScenePtr scene = GetApp()->GetCurrentScene();
      if (scene == nullptr)
      {
        WriteConsoleLine("BakeLightmaps: there is no current scene.", LogType::Error);
        return;
      }

      // The scene's own settings (World Settings -> Lightmap).
      LightmapBaker& baker = GetApp()->m_lightmapBaker;
      if (baker.IsBaking())
      {
        WriteConsoleLine("BakeLightmaps: a bake is already running.", LogType::Warning);
        return;
      }

      baker.RequestBake(scene);
      WriteConsoleLine("BakeLightmaps: " + baker.GetStatus(), LogType::Memo);
    }

    void SelectByTag(TagArgArray tagArgs)
    {
      if (tagArgs.empty())
      {
        return;
      }
      if (tagArgs.front().second.empty())
      {
        return;
      }

      String args = tagArgs.front().second.front();

      GetApp()->GetCurrentScene()->SelectByTag(args);
    }

    void LookAt(TagArgArray tagArgs)
    {
      TagArgArray::const_iterator targetTag = GetTag("t", tagArgs);
      if (targetTag != tagArgs.end())
      {
        if (targetTag->second.empty()) // Tag cant be empty.
        {
          return;
        }

        if (targetTag->second.empty())
        {
          return;
        }

        Vec3 target;
        ParseVec(target, targetTag);
        if (EditorViewportPtr vp = GetApp()->GetViewport(g_3dViewport))
        {
          vp->GetCamera()->GetComponent<DirectionComponent>()->LookAt(target);
        }
      }
    }

    void ApplyTransformToMesh(TagArgArray tagArgs)
    {
      // Caviate: A reload is neded since hardware buffers are not updated.
      // After refreshing hardware buffers,
      // transforms of the entity can be set to identity.
      EntityPtr ntt = GetApp()->GetCurrentScene()->GetCurrentSelection();
      if (ntt->IsDrawable())
      {
        MeshRawPtrArray meshes;
        ntt->GetMeshComponent()->GetMeshVal()->GetAllMeshes(meshes);

        Mat4 ts = ntt->m_node->GetTransform();

        for (Mesh* mesh : meshes)
        {
          mesh->ApplyTransform(ts);
        }

        TK_LOG("Transforms applied to %s", ntt->GetNameVal().c_str());
      }
      else
      {
        GetApp()->GetConsole()->AddLog(g_noValidEntity, LogType::Error);
      }
    }

    void SaveMesh(TagArgArray tagArgs)
    {
      EntityPtr ntt = GetApp()->GetCurrentScene()->GetCurrentSelection();
      if (ntt->IsDrawable())
      {
        TagArgCIt nameTag = GetTag("n", tagArgs);
        MeshPtr mesh      = ntt->GetMeshComponent()->GetMeshVal();

        String fileName   = mesh->GetFile();
        if (fileName.empty())
        {
          fileName = MeshPath(ntt->GetNameVal() + MESH);
        }

        if (nameTag != tagArgs.end())
        {
          fileName = MeshPath(nameTag->second.front() + MESH);
        }

        String fileBkp = mesh->GetFile();
        mesh->SetFile(fileName);
        mesh->Save(false);
        mesh->SetFile(fileBkp);
        TK_LOG("Mesh: %s saved.", fileName.c_str());
      }
      else
      {
        GetApp()->GetConsole()->AddLog(g_noValidEntity, LogType::Error);
      }
    }

    void ShowSelectionBoundary(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showSelectionBoundary); }

    void ShowGraphicsApiLogs(TagArgArray tagArgs)
    {
      if (tagArgs.empty())
      {
        return;
      }

      if (tagArgs.front().second.empty())
      {
        return;
      }

      String lvl                        = tagArgs.front().second.front();
      GetApp()->m_showGraphicsApiErrors = std::atoi(lvl.c_str());
    }

    void SetLogLevelExec(TagArgArray tagArgs)
    {
      // LogLevel <0 everything | 1 warnings and errors | 2 errors>
      if (tagArgs.empty() || tagArgs.front().second.empty())
      {
        GetLogger()->WriteTKConsole(
            LogType::Command,
            "usage: LogLevel <0 everything | 1 warnings and errors | 2 errors>");
        return;
      }

      SetLogLevel(std::atoi(tagArgs.front().second.front().c_str()));

      // Command output survives every level, so the answer stays visible whatever was just picked.
      GetLogger()->WriteTKConsole(LogType::Command, "Log level: %d", GetLogLevel());
    }

    void SetWorkspaceDir(TagArgArray tagArgs)
    {
      TagArgArray::const_iterator pathTag = GetTag(XmlNodePath.data(), tagArgs);
      if (pathTag != tagArgs.end())
      {
        String path     = pathTag->second.front();
        String manUpMsg = "You can manually update workspace directory in"
                          " 'yourInstallment/ToolKit/Resources/" +
                          g_workspaceFile + "'";

        NormalizePathInplace(path);
        if (CheckFile(path) && IsDirectory(path))
        {
          // Try updating Workspace.settings
          if (GetApp()->m_workspace->SetDefaultWorkspace(path))
          {
            String info = "Your Workspace directry set to: " + path + "\n" + manUpMsg;
            GetApp()->GetConsole()->AddLog(info, LogType::Memo);
            return;
          }
        }

        String err = "There is a problem in creating workspace "
                     "directory with the given path.";
        err.append(" Projects will be saved in your installment folder.\n");
        err += manUpMsg;

        GetApp()->GetConsole()->AddLog(err, LogType::Error);
      }
    }

    void LoadPlugin(TagArgArray tagArgs)
    {
      if (tagArgs.empty())
      {
        return;
      }
      if (tagArgs.front().second.empty())
      {
        return;
      }

      String plugin = tagArgs.front().second.front();
      GetPluginManager()->Load(plugin);
    }

    void ShowShadowFrustum(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showDirectionalLightShadowFrustum); }

    void SelectAllEffectingLights(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_selectEffectingLights); }

    void CheckSceneHealth(TagArgArray tagArgs)
    {
      bool fix = false;
      BoolCheck(tagArgs, &fix);

      // Find all outliers and inf bounding boxes.
      int problemsFound = 0;
      if (ScenePtr scene = GetSceneManager()->GetCurrentScene())
      {
        auto fixProblemFn = [&problemsFound, fix, &scene](Entity* ntt, StringView msg) -> void
        {
          problemsFound++;

          String en   = ntt->GetNameVal();
          ObjectId id = ntt->GetIdVal();
          TK_WRN(msg.data(), en.c_str(), id);

          if (fix)
          {
            EntityPtr deletedNtt = scene->GetEntity(ntt->GetIdVal());
            ActionManager::GetInstance()->AddAction(new DeleteAction(deletedNtt));
          }
        };

        // Checks for invalid bb & outlier.
        RenderJobArray jobs;
        EntityRawPtrArray rawNtties = ToEntityRawPtrArray(scene->GetEntities());
        RenderJobProcessor::CreateRenderJobs(jobs, rawNtties);

        float stdev;
        Vec3 mean;
        RenderJobProcessor::CalculateStdev(jobs, stdev, mean);

        // We may want to redo deleted entities.
        if (fix)
        {
          ActionManager::GetInstance()->BeginActionGroup();
        }

        for (RenderJob& job : jobs)
        {
          if (RenderJobProcessor::IsOutlier(job, 3.0f, stdev, mean))
          {
            fixProblemFn(job.Entity, "Entity: %s ID: %llu is an outlier.");
          }

          if (!job.BoundingBox.IsValid())
          {
            fixProblemFn(job.Entity, "Entity: %s ID: %llu has invalid bounding box.");
          }
        }

        if (fix)
        {
          ActionManager::GetInstance()->GroupLastActions(problemsFound);
        }

        if (problemsFound == 0)
        {
          TK_LOG("No problems found.");
        }
        else
        {
          TK_WRN("%d problems found.", problemsFound);
        }
      }
    }

    void ShowSceneBoundary(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showSceneBoundary); }

    void ShowBVHNodes(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showBVHNodes); }

    void ShowPhysicsBodies(TagArgArray tagArgs) { BoolCheck(tagArgs, &GetApp()->m_showPhysicsBodies); }

    void LitModeExec(TagArgArray tagArgs)
    {
      // Console index to mode, in the order the command lists them.
      const std::pair<EditorLitMode, const char*> modes[] = {
          {EditorLitMode::EditorLit, "editor lit"   },
          {EditorLitMode::FullyLit,  "full lit"     },
          {EditorLitMode::Lighing,   "lighting only"},
          {EditorLitMode::Game,      "game"         }
      };
      const int modeCount = (int) (sizeof(modes) / sizeof(modes[0]));
      const char* usage   = "usage: LitMode <0 editor lit | 1 full lit | 2 lighting only | 3 game>";

      if (tagArgs.empty() || tagArgs.front().second.empty())
      {
        GetLogger()->WriteTKConsole(LogType::Command, "%s", usage);
        return;
      }

      const String& arg = tagArgs.front().second.front();
      const int index   = std::atoi(arg.c_str());
      if (arg.empty() || !std::isdigit((unsigned char) arg[0]) || index < 0 || index >= modeCount)
      {
        GetLogger()->WriteTKConsole(LogType::Error, "%s", usage);
        return;
      }

      // The active viewport, or the one used last while the console has the focus.
      EditorViewportPtr viewport = GetApp()->GetActiveViewport();
      if (viewport == nullptr)
      {
        GetLogger()->WriteTKConsole(LogType::Error, "LitMode: there is no active viewport.");
        return;
      }

      viewport->m_litMode = modes[index].first;
      GetLogger()->WriteTKConsole(LogType::Command, "%s lit mode: %s", viewport->m_name.c_str(), modes[index].second);
    }

    void DeleteSelection(TagArgArray tagArgs)
    {
      bool isDeep = false;
      BoolCheck(tagArgs, &isDeep);

      EditorScenePtr scene = GetApp()->GetCurrentScene();

      EntityPtrArray selection;
      scene->GetSelectedEntities(selection);

      scene->RemoveEntity(selection, isDeep);
    }

    void SelectSimilar(TagArgArray tagArgs)
    {
      auto showUsage = []() { TK_WRN("call command with arg: --by <class, material, mesh>"); };
      if (tagArgs.empty())
      {
        showUsage();
        return;
      }

      TagArg arg = tagArgs.front();
      if (arg.first != "by")
      {
        showUsage();
        return;
      }

      if (arg.second.empty())
      {
        showUsage();
        return;
      }

      String searchBy = arg.second.front();

      if (EditorScenePtr currScene = GetApp()->GetCurrentScene())
      {
        // Reveal the result in the outliner once. The selection is read back from the scene
        // instead of using the match list: AddToSelection folds a prefab child into its root,
        // so the two sets can differ.
        auto revealSelection = [currScene]() -> void
        {
          EntityPtrArray finalSelection;
          currScene->GetSelectedEntities(finalSelection);

          // The window drops the forced open set a couple of frames later, so the author can
          // close the branches again afterwards.
          if (auto outliner = GetApp()->GetOutliner())
          {
            outliner->RevealSelection(finalSelection);
          }
        };

        if (EntityPtr currNtt = currScene->GetCurrentSelection())
        {
          // For now select all similar meshes.
          if (searchBy == "mesh")
          {
            if (MeshComponentPtr com = currNtt->GetMeshComponent())
            {
              if (MeshPtr mesh = com->GetMeshVal())
              {
                EntityPtrArray sameEntities = currScene->Filter(
                    [&mesh](EntityPtr ntt) -> bool
                    {
                      if (MeshComponentPtr com2 = ntt->GetMeshComponent())
                      {
                        if (mesh == com2->GetMeshVal())
                        {
                          return true;
                        }
                      }
                      return false;
                    });

                currScene->AddToSelection(sameEntities, false);
                revealSelection();
              }
            }
          }
          else if (searchBy == "material")
          {
            if (MaterialComponentPtr com = currNtt->GetMaterialComponent())
            {
              if (MaterialPtr mat = com->GetFirstMaterial())
              {
                EntityPtrArray sameEntities = currScene->Filter(
                    [&mat](EntityPtr ntt) -> bool
                    {
                      if (MaterialComponentPtr com2 = ntt->GetMaterialComponent())
                      {
                        if (mat == com2->GetFirstMaterial())
                        {
                          return true;
                        }
                      }
                      return false;
                    });

                currScene->AddToSelection(sameEntities, false);
                revealSelection();
              }
            }
          }
          else if (searchBy == "class")
          {
            // Exact class, not the base chain: selecting a Cube means the cubes, not every
            // entity that happens to inherit from the same base. The editor renames a few
            // classes through ObjectFactory::Override (EditorCamera is Camera), and Class()
            // reports the registered name, so an editor camera matches a scene camera.
            //
            // The scene's own entity list is walked rather than a filtered view or the render
            // jobs: a render job only exists for an entity with a mesh, and the command has to
            // reach lights, cameras, probe volumes and empty nodes too.
            ClassMeta* entityClass            = currNtt->Class();
            const EntityPtrArray& allEntities = currScene->GetEntities();

            EntityPtrArray sameEntities;
            sameEntities.reserve(allEntities.size());
            for (const EntityPtr& ntt : allEntities)
            {
              if (ntt != nullptr && ntt->Class() == entityClass)
              {
                sameEntities.push_back(ntt);
              }
            }

            currScene->AddToSelection(sameEntities, false);
            revealSelection();
          }
          else
          {
            showUsage();
            return;
          }
        }
      }
    }

    void AlignToView(TagArgArray tagArgs)
    {
      // The camera of the active viewport defines the view to align to.
      EditorViewportPtr viewport = GetApp()->GetActiveViewport();
      if (viewport == nullptr)
      {
        return;
      }

      CameraPtr cam = viewport->GetCamera();
      if (cam == nullptr)
      {
        return;
      }

      EditorScenePtr scene = GetApp()->GetCurrentScene();
      if (scene == nullptr)
      {
        return;
      }

      EntityPtrArray selected, roots;
      scene->GetSelectedEntities(selected);
      GetRootEntities(selected, roots);
      if (roots.empty())
      {
        GetApp()->GetConsole()->AddLog(g_noValidEntity, LogType::Error);
        return;
      }

      // Copy the camera pose (position & orientation) onto the root entities of
      // the selection, like Unity's Align With View. Scale is preserved.
      const Vec3 translation  = cam->m_node->GetTranslation(TransformationSpace::TS_WORLD);
      const Quaternion orient = cam->m_node->GetOrientation(TransformationSpace::TS_WORLD);

      int actionCount = 0;
      for (EntityPtr ntt : roots)
      {
        if (!ntt->GetTransformLockVal())
        {
          actionCount++;
        }
      }

      if (actionCount == 0)
      {
        return;
      }

      if (roots.size() > 1)
      {
        ActionManager::GetInstance()->BeginActionGroup();
      }

      for (EntityPtr ntt : roots)
      {
        if (ntt->GetTransformLockVal())
        {
          continue;
        }

        ActionManager::GetInstance()->AddAction(new TransformAction(ntt));
        ntt->m_node->SetTranslation(translation, TransformationSpace::TS_WORLD);
        ntt->m_node->SetOrientation(orient, TransformationSpace::TS_WORLD);
      }

      if (roots.size() > 1)
      {
        ActionManager::GetInstance()->GroupLastActions(actionCount);
      }
    }

    // Writes the thumbnail the launcher shows on the active project's card. It is the image the
    // active viewport was last drawn into, so it needs no tags: the viewport on screen decides.
    void SaveThumbnail(TagArgArray tagArgs)
    {
      (void) tagArgs;
      SaveProjectThumbnail();
    }

    // ImGui ripoff. Portable helpers.
    static int Stricmp(const char* str1, const char* str2)
    {
      int d;
      while ((d = toupper(*str2) - toupper(*str1)) == 0 && *str1)
      {
        str1++;
        str2++;
      }
      return d;
    }

    static int Strnicmp(const char* str1, const char* str2, int n)
    {
      int d = 0;
      while (n > 0 && (d = toupper(*str2) - toupper(*str1)) == 0 && *str1)
      {
        str1++;
        str2++;
        n--;
      }
      return d;
    }

    static void Strtrim(char* str)
    {
      char* str_end = str + strlen(str);
      while (str_end > str && str_end[-1] == ' ')
      {
        str_end--;
        *str_end = 0;
      }
    }

    ConsoleWindow::ConsoleWindow()
    {
      m_name = g_consoleStr;

      // The command table is editor wide (EditorApi.h) and outlives this window,
      // while a project switch and Windows -> Reset Layout both destroy and
      // recreate the console. Registering the built in commands once keeps the
      // table from filling up with duplicate warnings, and the executors are
      // plain functions, so holding them across a window lifetime is safe. A
      // command a module added is untouched either way.
      static bool commandsRegistered = false;
      if (commandsRegistered)
      {
        return;
      }

      commandsRegistered = true;

      RegisterConsoleCommand(g_showPickDebugCmd, ShowPickDebugExec);
      RegisterConsoleCommand(g_showOverlayUICmd, ShowOverlayExec);
      RegisterConsoleCommand(g_showOverlayUIAlwaysCmd, ShowOverlayAlwaysExec);
      RegisterConsoleCommand(g_showModTransitionsCmd, ShowModTransitionsExec);
      RegisterConsoleCommand(g_setTransformCmd, SetTransformExec);
      RegisterConsoleCommand(g_setCameraTransformCmd, SetCameraTransformExec);
      RegisterConsoleCommand(g_resetCameraCmd, ResetCameraExec);
      RegisterConsoleCommand(g_transformCmd, TransformExec);
      RegisterConsoleCommand(g_getTransformCmd, GetTransformExec);
      RegisterConsoleCommand(g_setTransformOrientationCmd, SetTransformOrientationExec);
      RegisterConsoleCommand(g_importSlientCmd, ImportSlient);
      RegisterConsoleCommand(g_selectByTag, SelectByTag);
      RegisterConsoleCommand(g_bakeLightProbeCmd, BakeLightProbeExec);
      RegisterConsoleCommand(g_bakeLightmapsCmd, BakeLightmapsExec);
      RegisterConsoleCommand(g_lookAt, LookAt);
      RegisterConsoleCommand(g_applyTransformToMesh, ApplyTransformToMesh);
      RegisterConsoleCommand(g_saveMesh, SaveMesh);
      RegisterConsoleCommand(g_showSelectionBoundary, ShowSelectionBoundary);
      RegisterConsoleCommand(g_showGraphicsApiLogs, ShowGraphicsApiLogs);
      RegisterConsoleCommand(g_setLogLevelCmd, SetLogLevelExec);
      RegisterConsoleCommand(g_setWorkspaceDir, SetWorkspaceDir);
      RegisterConsoleCommand(g_loadPlugin, LoadPlugin);
      RegisterConsoleCommand(g_showShadowFrustum, ShowShadowFrustum);
      RegisterConsoleCommand(g_selectEffectingLights, SelectAllEffectingLights);
      RegisterConsoleCommand(g_checkSceneHealth, CheckSceneHealth);
      RegisterConsoleCommand(g_showSceneBoundary, ShowSceneBoundary);
      RegisterConsoleCommand(g_showBVHNodes, ShowBVHNodes);
      RegisterConsoleCommand(g_showPhysicsBodies, ShowPhysicsBodies);
      RegisterConsoleCommand(g_litModeCmd, LitModeExec);
      RegisterConsoleCommand(g_deleteSelection, DeleteSelection);
      RegisterConsoleCommand(g_selectSimilar, SelectSimilar);
      RegisterConsoleCommand(g_alignToViewCmd, AlignToView);
      RegisterConsoleCommand(g_saveThumbnail, SaveThumbnail);
    }

    ConsoleWindow::~ConsoleWindow() {}

    void ConsoleWindow::Show()
    {
      if (ImGui::Begin(m_name.c_str(), &m_visible, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar))
      {
        HandleStates();

        // Output window.
        ImGuiStyle& style               = ImGui::GetStyle();
        const float footerHeightReserve = style.ItemSpacing.y + ImGui::GetFrameHeightWithSpacing() + 2;

        m_filter = ToLower(m_filter);

        // Snapshot the visible lines under the lock. The console is written
        // from logger threads, so the strings must not be measured or drawn
        // while another thread can shrink/grow the container.
        struct ConsoleLine
        {
          int number;  //!< Index of the line in the full log.
          String text; //!< Single line display copy (newlines flattened).
        };
        std::vector<ConsoleLine> lines;
        size_t totalLineCount = 0;
        m_itemLock.Lock();
        totalLineCount = m_items.size();
        lines.reserve(totalLineCount);
        for (size_t i = 0; i < totalLineCount; i++)
        {
          const String& item = m_items[i];
          if (m_filter.size() > 0 && !Utf8CaseInsensitiveSearch(item, m_filter))
          {
            continue;
          }

          // The renderer draws one row per log line; flatten embedded line
          // breaks so they do not cascade into the next row.
          String display = item;
          std::replace(display.begin(), display.end(), '\n', ' ');
          std::replace(display.begin(), display.end(), '\r', ' ');
          lines.push_back({(int) i, display});
        }
        m_itemLock.Unlock();

        ImFont* font = ImGui::GetFont();
        const float fsize  = ImGui::GetFontSize();

        // Fixed width gutter. Reserve space for at least four digits so the
        // log text never shifts when the line counter goes past 999.
        const size_t gutterDigits = std::max<size_t>(4, std::to_string(totalLineCount).size());
        const String gutterSample(gutterDigits, '8');
        const float gutterW = ImGui::CalcTextSize((gutterSample + ": ").c_str()).x;
        const float lineH   = ImGui::GetTextLineHeightWithSpacing();

        float maxTextW = 0.0f;
        for (const ConsoleLine& line : lines)
        {
          maxTextW = glm::max(maxTextW, ImGui::CalcTextSize(line.text.c_str()).x);
        }

        // Keep both scroll bars proportional to the content.
        ImGui::SetNextWindowContentSize(ImVec2(gutterW + maxTextW, lines.size() * lineH));

        ImGui::BeginChild("ScrollingRegion",
                          ImVec2(0, -footerHeightReserve),
                          false,
                          ImGuiWindowFlags_HorizontalScrollbar);

        {
          // Origin is scroll compensated (GetCursorScreenPos returns the
          // content top-left in screen space), so text positions and mouse
          // hit-tests below are done in the same space.
          const ImVec2 origin  = ImGui::GetCursorScreenPos();
          ImDrawList* drawList = ImGui::GetWindowDrawList();

          // Console line numbers use the semantic gutter color resolved by the
          // current theme.
          const ImU32 gutterColor =
              ImGui::ColorConvertFloat4ToU32(UI::GetColor(EditorColor::ConsoleGutter));

          // Normalize the selection so (selA, selC) <= (selB, selD).
          int selA = m_selAnchorLine, selC = m_selAnchorChar;
          int selB = m_selEndLine, selD = m_selEndChar;
          if (selA >= 0 && selB >= 0 && (selA > selB || (selA == selB && selC > selD)))
          {
            std::swap(selA, selB);
            std::swap(selC, selD);
          }

          // X offset of the given char count inside a line.
          auto charX = [font, fsize](const String& text, int chars) -> float
          {
            chars = glm::clamp(chars, 0, (int) text.size());
            return chars == 0 ? 0.0f
                              : font->CalcTextSizeA(fsize, FLT_MAX, 0.0f, text.c_str(), text.c_str() + chars).x;
          };

          // Nearest char index to a local x offset inside a line.
          auto charAtX = [&charX](const String& text, float x) -> int
          {
            if (x <= 0.0f || text.empty())
            {
              return 0;
            }

            int lo = 0;
            int hi = (int) text.size();
            while (lo < hi)
            {
              int mid = (lo + hi) / 2;
              if (charX(text, mid) <= x)
              {
                lo = mid + 1;
              }
              else
              {
                hi = mid;
              }
            }
            return lo;
          };

          for (size_t dIdx = 0; dIdx < lines.size(); dIdx++)
          {
            const ConsoleLine& line = lines[dIdx];
            const float yTop        = origin.y + dIdx * lineH;
            if (!ImGui::IsRectVisible(ImVec2(origin.x, yTop),
                                      ImVec2(origin.x + gutterW + maxTextW, yTop + lineH)))
            {
              continue;
            }

            // Line number, right aligned against the fixed gutter width.
            const String numStr = std::to_string(line.number + 1) + ":";
            const float numW    = ImGui::CalcTextSize(numStr.c_str()).x;
            drawList->AddText(ImVec2(origin.x + gutterW - numW, yTop),
                              gutterColor,
                              numStr.c_str());

            const ImVec2 textPos(origin.x + gutterW, yTop);

            // Selected range background.
            if (selA >= 0 && selB >= 0)
            {
              float selX0 = 0.0f;
              float selX1 = -1.0f;

              if (line.number > selA && line.number < selB)
              {
                selX1 = maxTextW;
              }
              else if (line.number == selA && line.number == selB)
              {
                selX0 = charX(line.text, glm::min(selC, selD));
                selX1 = charX(line.text, glm::max(selC, selD));
              }
              else if (line.number == selA)
              {
                selX0 = charX(line.text, selC);
                selX1 = maxTextW;
              }
              else if (line.number == selB)
              {
                selX1 = charX(line.text, selD);
              }

              if (selX1 > selX0)
              {
                drawList->AddRectFilled(ImVec2(textPos.x + selX0, yTop),
                                        ImVec2(textPos.x + selX1, yTop + lineH),
                                        ImGui::GetColorU32(ImGuiCol_TextSelectedBg));
              }
            }

            // Per severity color.
            ImVec4 color = UI::GetColor(EditorColor::ConsoleSuccess);
            if (line.text.find(g_memoStr) != String::npos)
            {
              color = UI::GetColor(EditorColor::ConsoleMemo);
            }
            else if (line.text.find(g_commandStr) != String::npos)
            {
              color = UI::GetColor(EditorColor::ConsoleCommand);
            }
            else if (line.text.find(g_warningStr) != String::npos)
            {
              color = UI::GetColor(EditorColor::ConsoleWarning);
            }
            else if (line.text.find(g_errorStr) != String::npos)
            {
              color = UI::GetColor(EditorColor::ConsoleError);
            }

            drawList->AddText(textPos, ImGui::ColorConvertFloat4ToU32(color), line.text.c_str());
          }

          // Move the layout cursor to the end of the content and submit a
          // zero-size item so the parent/window boundaries grow legally
          // (SetCursorPosY alone would trigger the boundaries assert).
          ImGui::SetCursorPosY((float) (lines.size() * lineH));
          ImGui::Dummy(ImVec2(0.0f, 0.0f));
          // Selection interaction: a click places the caret, dragging
          // extends the range. Coordinates are screen space (scroll already
          // compensated by the origin).
          if (m_selecting && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
          {
            m_selecting = false;
          }

          if (!lines.empty())
          {
            ImGuiIO& io = ImGui::GetIO();
            const ImVec2 winMin     = ImGui::GetWindowPos();
            const ImVec2 winSize    = ImGui::GetWindowSize();
            const ImVec2 winMax     = ImVec2(winMin.x + winSize.x, winMin.y + winSize.y);
            const float textStartX  = origin.x + gutterW;
            const bool mouseOverWin = ImGui::IsMouseHoveringRect(winMin, winMax);

            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && mouseOverWin)
            {
              int lineIdx = (int) ((io.MousePos.y - origin.y) / lineH);
              lineIdx     = glm::clamp(lineIdx, 0, (int) lines.size() - 1);
              const ConsoleLine& line = lines[lineIdx];

              const int charIdx = charAtX(line.text, io.MousePos.x - textStartX);
              m_selAnchorLine   = line.number;
              m_selAnchorChar   = charIdx;
              m_selEndLine      = m_selAnchorLine;
              m_selEndChar      = charIdx;
              m_selecting       = true;
            }
            else if (m_selecting && ImGui::IsMouseDown(ImGuiMouseButton_Left) && mouseOverWin)
            {
              int lineIdx = (int) ((io.MousePos.y - origin.y) / lineH);
              lineIdx     = glm::clamp(lineIdx, 0, (int) lines.size() - 1);
              const ConsoleLine& line = lines[lineIdx];

              const int charIdx = charAtX(line.text, io.MousePos.x - textStartX);
              m_selEndLine      = line.number;
              m_selEndChar      = charIdx;
            }
          }

          // Keyboard shortcuts (notepad style) while the log is focused.
          {
            ImGuiIO& io = ImGui::GetIO();
            if (!io.WantTextInput && (ImGui::IsWindowHovered() || ImGui::IsWindowFocused()))
            {
              if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A))
              {
                SelectAllLog();
              }

              if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C))
              {
                CopySelectedLog();
              }
            }
          }

          if (m_scrollToBottom || ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
          {
            ImGui::SetScrollHereY(1.0f);
            m_scrollToBottom = false;
          }
        }
        ImGui::EndChild();

        ImGui::Separator();

        ImGui::BeginTable("##cmd", 3, ImGuiTableFlags_SizingFixedFit);
        ImGui::TableSetupColumn("##cmd", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##flt", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##clr");

        ImGui::TableNextRow();
        ImGui::TableNextColumn();

        // Command window
        ImGui::PushItemWidth(-1);
        if (ImGui::InputTextWithHint(
                " Command",
                "Command",
                &m_command,
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCompletion |
                    ImGuiInputTextFlags_CallbackHistory,
                [](ImGuiInputTextCallbackData* data) -> int
                { return (reinterpret_cast<ConsoleWindow*>(data->UserData))->TextEditCallback(data); },
                reinterpret_cast<void*>(this)))
        {
          ExecCommand(m_command);
          m_command      = "";
          m_reclaimFocus = true;
        }
        ImGui::PopItemWidth();

        if (m_reclaimFocus)
        {
          ImGui::SetKeyboardFocusHere(-1);
          m_reclaimFocus = false;
        }

        ImGui::TableNextColumn();

        // Filter bar
        ImGui::PushItemWidth(-1);
        ImGui::InputTextWithHint(" Filter", "Filter", &m_filter);
        ImGui::PopItemWidth();

        ImGui::TableNextColumn();

        if (ImGui::Button("Clear"))
        {
          ClearLog();
        }

        ImGui::EndTable();
      }
      ImGui::End();
    }

    void ConsoleWindow::AddLog(const String& log, LogType type)
    {
      String prefix;
      switch (type)
      {
        case LogType::Error:
          prefix = g_errorStr;
          break;
        case LogType::Warning:
          prefix = g_warningStr;
          break;
        case LogType::Command:
          prefix = g_commandStr;
          break;
        case LogType::Success:
          prefix = g_successStr;
          break;
        default:
          prefix = g_memoStr;
          break;
      }

      AddLog(log, prefix);
    }

    void ConsoleWindow::AddLog(const String& log, const String& tag)
    {
      String prefixed;
      if (tag.empty())
      {
        prefixed = log;
      }
      else
      {
        prefixed = "[" + tag + "] " + log;
      }
      m_scrollToBottom = true;

      m_itemLock.Lock();
      m_items.push_back(prefixed);
      m_itemLock.Unlock();

      if (m_items.size() > 1024)
      {
        ClearLog();
      }
    }

    void ConsoleWindow::ClearLog()
    {
      SpinlockGuard lock(m_itemLock);
      m_items.clear();
      m_selAnchorLine = m_selEndLine = -1;
      m_selAnchorChar = m_selEndChar = 0;
      m_selecting                    = false;
    }

    void ConsoleWindow::SelectAllLog()
    {
      SpinlockGuard lock(m_itemLock);
      if (!m_items.empty())
      {
        m_selAnchorLine = 0;
        m_selAnchorChar = 0;
        m_selEndLine    = (int) m_items.size() - 1;
        m_selEndChar    = (int) m_items.back().size();
      }
      else
      {
        m_selAnchorLine = m_selEndLine = -1;
        m_selecting                    = false;
      }
    }

    void ConsoleWindow::CopySelectedLog()
    {
      if (m_selAnchorLine < 0 || m_selEndLine < 0)
      {
        return;
      }

      m_itemLock.Lock();
      int a = m_selAnchorLine, c = m_selAnchorChar;
      int b = m_selEndLine, d = m_selEndChar;
      if (a > b || (a == b && c > d))
      {
        std::swap(a, b);
        std::swap(c, d);
      }

      String copy;
      for (int i = a; i <= b && i < (int) m_items.size(); i++)
      {
        if (i < 0)
        {
          continue;
        }

        const String& lineText = m_items[i];
        const int start        = (i == a) ? glm::clamp(c, 0, (int) lineText.size()) : 0;
        const int end          = (i == b) ? glm::clamp(d, 0, (int) lineText.size()) : (int) lineText.size();
        if (end > start)
        {
          copy += lineText.substr(start, end - start);
          copy += "\n";
        }
      }
      m_itemLock.Unlock();

      // Trim the trailing newline.
      if (!copy.empty() && copy.back() == '\n')
      {
        copy.pop_back();
      }

      if (!copy.empty())
      {
        ImGui::SetClipboardText(copy.c_str());
      }
    }

    void ConsoleWindow::ExecCommand(const String& commandLine)
    {
      // Split command and args.
      String cmd;
      TagArgArray tagArgs;
      ParseCommandLine(commandLine, cmd, tagArgs);

      // Insert into history. First find match and delete it so it
      // can be pushed to the back. This isn't trying to be smart or optimal.
      m_historyPos = -1;
      for (int i = static_cast<int>(m_history.size()) - 1; i >= 0; i--)
      {
        if (Stricmp(m_history[i].c_str(), commandLine.c_str()) == 0)
        {
          m_history.erase(m_history.begin() + i);
          break;
        }
      }
      m_history.push_back(commandLine);

      // Process command. The table is the editor's, so a command a module
      // registered through EditorApi.h runs exactly like a built in one.
      char buffer[256];
      const ConsoleCommandFn executor = FindConsoleCommand(cmd);
      if (executor != nullptr)
      {
        AddLog(commandLine, LogType::Command);
        executor(tagArgs);
      }
      else
      {
        size_t len = static_cast<int>(cmd.length());
        snprintf(buffer, len + 20 + 1, "Unknown command: '%s'\n", cmd.c_str());
        AddLog(buffer, LogType::Error);
      }

      m_scrollToBottom = true;
    }

    void SplitPreserveText(const String& s, const String& sep, StringArray& v)
    {
      String arg          = s;
      const char spaceSub = static_cast<char>(26);

      size_t indx         = arg.find_first_of('"');
      size_t indx2        = arg.find_first_of('"', indx + 1);
      while (indx != String::npos && indx2 != String::npos)
      {
        std::replace(arg.begin() + indx, arg.begin() + indx2, ' ', spaceSub);
        std::swap(indx, indx2);
        indx2 = arg.find_first_of('"', indx + 1);
      }

      Split(arg, sep, v);

      for (String& val : v)
      {
        erase_if(val, [](char c) { return c == '"'; });
        std::replace(val.begin(), val.end(), spaceSub, ' ');
      }
    }

    void ConsoleWindow::ParseCommandLine(const String& commandLine, String& command, TagArgArray& tagArgs)
    {
      String args;
      size_t indx = commandLine.find_first_of(" ");
      if (indx != String::npos)
      {
        args    = commandLine.substr(indx + 1);
        command = commandLine.substr(0, indx);
      }
      else
      {
        command = commandLine;
        return;
      }

      // Single arg, no tag.
      if (args.find_first_of("--") == String::npos)
      {
        TagArg nullTag;
        StringArray values;
        SplitPreserveText(args, " ", nullTag.second);
        tagArgs.push_back(nullTag);
        return;
      }

      StringArray splits;
      Split(args, "--", splits);

      // Preserve all spaces in text.
      for (String& arg : splits)
      {
        StringArray values;
        SplitPreserveText(arg, " ", values);
        if (values.empty())
        {
          continue;
        }

        String tag;
        tag = values.front();
        pop_front(values);

        TagArg input(tag, values);
        tagArgs.push_back(input);
      }
    }

    // Mostly ripoff from the ImGui Console Example.
    int ConsoleWindow::TextEditCallback(ImGuiInputTextCallbackData* data)
    {
      char buffer[256];

      switch (data->EventFlag)
      {
        case ImGuiInputTextFlags_CallbackCompletion:
        {
          // Locate beginning of current word
          const char* word_end   = data->Buf + data->CursorPos;
          const char* word_start = word_end;
          while (word_start > data->Buf)
          {
            const char c = word_start[-1];
            if (c == ' ' || c == '\t' || c == ',' || c == ';')
            {
              break;
            }
            word_start--;
          }

          // Build a list of candidates
          const StringArray commands = GetCommandList();
          StringArray candidates;
          for (size_t i = 0; i < commands.size(); i++)
          {
            if (Strnicmp(commands[i].c_str(), word_start, static_cast<int>(word_end - word_start)) == 0)
            {
              candidates.push_back(commands[i]);
            }
          }

          if (candidates.empty())
          {
            // No match
            sprintf(buffer, "No match for \"%.*s\"!\n", static_cast<int>(word_end - word_start), word_start);
            AddLog(buffer);
          }
          else if (candidates.size() == 1)
          {
            // Single match. Delete the beginning of the word and
            // replace it entirely so we've got nice casing
            data->DeleteChars(static_cast<int>(word_start - data->Buf), static_cast<int>(word_end - word_start));
            data->InsertChars(data->CursorPos, candidates[0].c_str());
            data->InsertChars(data->CursorPos, " ");
          }
          else
          {
            // Multiple matches. Complete as much as we can,
            // so inputing "C" will complete to "CL" and display
            // "CLEAR" and "CLASSIFY"
            int match_len = static_cast<int>(word_end - word_start);
            for (;;)
            {
              int c                       = 0;
              bool all_candidates_matches = true;
              for (size_t i = 0; i < candidates.size() && all_candidates_matches; i++)
              {
                if (i == 0)
                {
                  c = toupper(candidates[i][match_len]);
                }
                else if (c == 0 || c != toupper(candidates[i][match_len]))
                {
                  all_candidates_matches = false;
                }
              }
              if (!all_candidates_matches)
              {
                break;
              }
              match_len++;
            }

            if (match_len > 0)
            {
              data->DeleteChars(static_cast<int>(word_start - data->Buf), static_cast<int>(word_end - word_start));
              data->InsertChars(data->CursorPos, candidates[0].c_str(), candidates[0].c_str() + match_len);
            }

            // List matches
            AddLog("Possible matches:\n");
            for (size_t i = 0; i < candidates.size(); i++)
            {
              size_t len = candidates[i].length();
              snprintf(buffer, len + 3 + 1, "- %s\n", candidates[i].c_str());
              AddLog(buffer);
            }
          }

          break;
        }
        case ImGuiInputTextFlags_CallbackHistory:
        {
          const int prev_history_pos = m_historyPos;
          if (data->EventKey == ImGuiKey_UpArrow)
          {
            if (m_historyPos == -1)
            {
              m_historyPos = static_cast<int>(m_history.size()) - 1;
            }
            else if (m_historyPos > 0)
            {
              m_historyPos--;
            }
          }
          else if (data->EventKey == ImGuiKey_DownArrow)
          {
            if (m_historyPos != -1)
            {
              if (++m_historyPos >= m_history.size())
              {
                m_historyPos = -1;
              }
            }
          }

          // A better implementation would preserve the data on
          // the current input line along with cursor position.
          if (prev_history_pos != m_historyPos)
          {
            const char* history_str = (m_historyPos >= 0) ? m_history[m_historyPos].c_str() : "";
            data->DeleteChars(0, data->BufTextLen);
            data->InsertChars(0, history_str);
          }
        }
      }

      return 0;
    }

    StringArray ConsoleWindow::GetCommandList() const { return GetConsoleCommandNames(); }

  } // namespace Editor
} // namespace ToolKit
