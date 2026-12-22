/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "EditorRenderer.h"

#include "App.h"
#include "BoxEditMod.h"
#include "EditorApi.h"
#include "EditorCanvas.h"
#include "EditorScene.h"
#include "EditorText.h"
#include "EditorViewport.h"
#include "EditorViewport2d.h"
#include "Gizmo.h"
#include "Grid.h"
#include "LightMeshGenerator.h"

#include <Camera.h>
#include <DirectionComponent.h>
#include <EditorLightProbeVolumeComponent.h>
#include <EnvironmentComponent.h>
#include <GradientSky.h>
#include <LightProbe.h>
#include <LightProbeVolumeComponent.h>
#include <Material.h>
#include <MaterialComponent.h>
#include <MathUtil.h>
#include <Prefab.h>
#include <Primative.h>
#include <ProbeVoxels.h>
#include <ProbeZone.h>
#include <ReflectionProbe.h>
#include <Shader.h>
#include <Threads.h>
#include <UIManager.h>
#include <Util.h>

namespace ToolKit
{
  namespace Editor
  {

    EditorRenderer::EditorRenderer() { InitRenderer(); }

    EditorRenderer::EditorRenderer(const EditorRenderParams& params) : EditorRenderer() { m_params = params; }

    EditorRenderer::~EditorRenderer()
    {
      m_billboardPass   = nullptr;
      m_lightSystem     = nullptr;
      m_sceneRenderPath = nullptr;
      m_uiPass          = nullptr;
      m_editorPass      = nullptr;
      m_gizmoPass       = nullptr;
      m_outlinePass     = nullptr;
      m_probeVisual     = nullptr;
      m_voxelVisual     = nullptr;
      m_xrayBoxPass     = nullptr;
      m_voxelGrid       = nullptr;
      m_voxelChunks.clear();
    }

    void EditorRenderer::PrepareOverlay(Renderer* renderer, Viewport* viewport)
    {
      if (viewport == nullptr || viewport->m_framebuffer == nullptr)
      {
        return;
      }

      const FramebufferSettings vpSettings = viewport->m_framebuffer->GetSettings();

      if (m_overlayFramebuffer == nullptr)
      {
        m_overlayFramebuffer = MakeNewPtr<Framebuffer>("EditorOverlayFB");
        m_overlayRt          = MakeNewPtr<RenderTarget>("EditorOverlayRT");
      }

      // Same size as the viewport and a single sample: the overlay is composited as color, so it needs no
      // coverage of its own, and its depth buffer only has to rank the overlays against each other.
      if (m_overlayRt->m_width != vpSettings.width || m_overlayRt->m_height != vpSettings.height)
      {
        TextureSettings colorSettings;
        colorSettings.InternalFormat = GraphicTypes::FormatRGBA8;
        colorSettings.Format         = GraphicTypes::FormatRGBA;
        colorSettings.Type           = GraphicTypes::TypeUnsignedByte;
        colorSettings.WarpS          = GraphicTypes::UVClampToEdge;
        colorSettings.WarpT          = GraphicTypes::UVClampToEdge;
        colorSettings.MinFilter      = GraphicTypes::SampleNearest;
        colorSettings.MagFilter      = GraphicTypes::SampleNearest;

        m_overlayRt->Settings(colorSettings);
        m_overlayRt->ReconstructIfNeeded(vpSettings.width, vpSettings.height);

        FramebufferSettings overlaySettings;
        overlaySettings.width     = vpSettings.width;
        overlaySettings.height    = vpSettings.height;
        overlaySettings.msaaCount = MsaaSampleCount::x0;

        m_overlayFramebuffer->ReconstructIfNeeded(overlaySettings);
        m_overlayFramebuffer->SetColorAttachment(Framebuffer::Attachment::ColorAttachment0, m_overlayRt);
      }

      // Cleared to nothing for the color, so what the composite blends in is exactly what the overlays drew,
      // and to the far plane for the depth, which is what orders them against one another.
      renderer->SetFramebuffer(m_overlayFramebuffer, GraphicBitFields::AllBits);
    }

    void EditorRenderer::CompositeOverlay(Renderer* renderer, Viewport* viewport)
    {
      if (m_overlayFramebuffer == nullptr || m_overlayRt == nullptr || viewport == nullptr)
      {
        return;
      }

      if (m_overlayMaterial == nullptr)
      {
        m_overlayMaterial = MakeNewPtr<Material>();
        m_overlayMaterial->SetVertexShaderVal(
            GetShaderManager()->Create<Shader>(ShaderPath("copyTextureVert.shader", true)));
        m_overlayMaterial->SetFragmentShaderVal(
            GetShaderManager()->Create<Shader>(ShaderPath("copyTextureFrag.shader", true)));
      }

      // A render target only ever written by a pass can carry mip filtering it does not have, and an
      // incomplete texture samples as zero: a black overlay rather than a transparent one.
      TextureSettings rtSettings = m_overlayRt->Settings();
      rtSettings.MinFilter       = GraphicTypes::SampleNearest;
      rtSettings.MagFilter       = GraphicTypes::SampleNearest;
      m_overlayRt->ApplyTextureSettings(rtSettings);

      m_overlayMaterial->SetDiffuseTextureVal(m_overlayRt);

      // Blend is an active bit and comes from the material, not from the pass state: the quad has to carry
      // the alpha blend itself, or it writes its cleared black over the scene as an opaque full screen copy.
      m_overlayMaterial->blendFunction = BlendFunction::SRC_ALPHA_ONE_MINUS_SRC_ALPHA;
      m_overlayMaterial->Init();

      RenderState state;
      state.depthTestEnabled  = false;
      state.depthWriteEnabled = false;
      state.blendOverride     = true;
      state.blendOverrideFunc = BlendFunction::SRC_ALPHA_ONE_MINUS_SRC_ALPHA;

      renderer->SetFramebuffer(viewport->m_framebuffer, GraphicBitFields::None);
      renderer->SetPassState(state);
      renderer->DrawFullQuad(m_overlayMaterial);
    }

    void EditorRenderer::Render(Renderer* renderer)
    {
      PreRender(renderer);
      SetLitMode(renderer, m_params.LitMode);

      // The probe density view is a frame of this viewport only: anything else the renderer draws - a
      // reflection probe bake, a thumbnail, the game view - must get the lit variant back.
      struct ProbeGIDensityScope
      {
        Renderer* renderer;

        ~ProbeGIDensityScope() { renderer->m_probeGIDensity = false; }
      } probeGIDensityScope {renderer};

      renderer->m_probeGIDensity = m_showProbeDensity;

      m_passArray.clear();

      SceneRenderPathPtr sceneRenderer = m_sceneRenderPath;
      FramebufferPtr mainBuffer        = m_params.Viewport->m_framebuffer;
      auto copySceneToViewportBuffer   = [renderer, mainBuffer, sceneRenderer]()
      {
        // The scene path may leave the picture somewhere other than the viewport's buffer: screen space
        // reflections composite into a target of their own and the passes behind them follow it. The
        // editor continues drawing over that picture, so the buffer it draws into is filled from the
        // path's output rather than from a target the path may not have written.
        //
        // Resolved frame buffer contains correct scene rendering with post processings.
        // To continue rendering for editor objects, the scene is copied onto the main buffer.
        using Attachment           = Framebuffer::Attachment;
        FramebufferPtr sceneOutput = sceneRenderer->GetOutputFramebuffer();
        if (sceneOutput == nullptr || sceneOutput == mainBuffer)
        {
          return;
        }

        RenderTargetPtr sceneColor = sceneOutput->GetColorAttachment(Attachment::ColorAttachment0);
        RenderTargetPtr mainColor  = mainBuffer->GetColorAttachment(Attachment::ColorAttachment0);
        if (sceneColor != nullptr && mainColor != nullptr)
        {
          renderer->CopyTexture(sceneColor, mainColor);
        }
      };

      if (GetRenderSystem()->IsSkipFrame())
      {
        sceneRenderer->Render(renderer);

        m_passArray.push_back(m_skipFramePass);
        RenderPath::Render(renderer);
      }
      else if (m_params.LitMode == EditorLitMode::Game)
      {
        m_params.App->HideGizmos();
        sceneRenderer->m_params.grid                             = nullptr;
        sceneRenderer->m_forwardRenderPass->m_params.onPreRender = nullptr;
        sceneRenderer->Render(renderer);

        // The scene the path produced may need to be drawn into the buffer the viewport draws into.
        copySceneToViewportBuffer();

        if (!m_uiRenderData.jobs.empty())
        {
          m_passArray.push_back(m_uiPass);
        }

        RenderPath::Render(renderer);
        m_params.App->ShowGizmos();
      }
      else
      {
        sceneRenderer->Render(renderer);

        // Draw scene and apply bloom effect.
        RenderPath::Render(renderer);
        m_passArray.clear();

        SetLitMode(renderer, EditorLitMode::EditorLit);

        copySceneToViewportBuffer();

        // Draw outlines.
        OutlineSelecteds(renderer);
        m_passArray.clear();

        // Draw editor objects.
        if (!m_probeVisual->m_params.Samples.empty())
        {
          m_probeVisual->m_params.Cam         = m_camera;
          m_probeVisual->m_params.FrameBuffer = mainBuffer;
          m_passArray.push_back(m_probeVisual);
        }

        if (!m_voxelVisual->m_params.Samples.empty())
        {
          m_voxelVisual->m_params.Cam         = m_camera;
          m_voxelVisual->m_params.FrameBuffer = mainBuffer;
          m_passArray.push_back(m_voxelVisual);
        }

        if (!m_renderData.jobs.empty())
        {
          m_passArray.push_back(m_editorPass);
        }

        // After the scene and the editor objects, which it covers, and before the gizmos.
        if (!m_xrayBoxPass->m_params.Boxes.empty())
        {
          m_xrayBoxPass->m_params.Cam         = m_camera;
          m_xrayBoxPass->m_params.FrameBuffer = mainBuffer;
          m_passArray.push_back(m_xrayBoxPass);
        }

        // Gizmos and editor billboards go to an overlay target of their own. They clear depth to stay in
        // front of the scene, and the scene's depth is what the occlusion grid is reduced from at the top of
        // the next frame, so clearing it here is what used to leave the editor with a grid it could not use.
        const bool hasOverlay =
            !m_gizmoPass->m_params.GizmoArray.empty() || !m_billboardPass->m_params.Billboards.empty();

        if (hasOverlay)
        {
          PrepareOverlay(renderer, m_params.Viewport);

          m_gizmoPass->m_params.FrameBuffer     = m_overlayFramebuffer;
          m_billboardPass->m_params.FrameBuffer = m_overlayFramebuffer;

          if (!m_gizmoPass->m_params.GizmoArray.empty())
          {
            // Clears depth buffer to draw remaining entities always on top.
            m_passArray.push_back(m_gizmoPass);
          }

          if (!m_billboardPass->m_params.Billboards.empty())
          {
            // Scene meshes can't block editor billboards. Desired for this case.
            m_passArray.push_back(m_billboardPass);
          }
        }

        RenderPath::Render(renderer);

        if (hasOverlay)
        {
          CompositeOverlay(renderer, m_params.Viewport);
        }
      }

      // Finally resolve the multi sampled main buffer if needed.
      if (mainBuffer->IsMultiSampled())
      {
        using Attachment = Framebuffer::Attachment;
        if (PrepareViewportResolveTarget(mainBuffer->GetColorAttachment(Attachment::ColorAttachment0)))
        {
          renderer->ResolveFramebuffer(mainBuffer, m_resolvedFramebuffer, {0});
        }
      }

      // We need to fill the alpha channel with one, imgui insist on blending alpha with window background.
      {
        RenderTargetPtr colorBuffer = mainBuffer->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0);
        if (colorBuffer->IsMultiSampled())
        {
          colorBuffer = m_resolvedFramebuffer->GetColorAttachment(Framebuffer::Attachment::ColorAttachment0);
        }
        RenderTargetPtr alphaBuffer = MakeNewPtr<RenderTarget>();
        alphaBuffer->ReconstructIfNeeded(colorBuffer->m_width, colorBuffer->m_height, &colorBuffer->Settings());
        renderer->CopyTexture(colorBuffer, alphaBuffer);
        renderer->CopyTexture(alphaBuffer, colorBuffer, true);
      }

      PostRender(renderer);
    }

    void EditorRenderer::PreRender(Renderer* renderer)
    {
      App* app                            = m_params.App;
      m_camera                            = m_params.Viewport->GetCamera();

      // No lit mode override for play: App::SetGameMod puts every viewport, the simulation one included, in
      // Game once when play starts, so a mode picked during play (overlay or LitMode) is what gets drawn.

      const PostProcessingSettingsPtr pps = GetEngineSettings().m_postProcessing;

      // Adjust scene lights.
      m_lightSystem->m_parentNode->OrphanSelf();
      m_camera->m_node->AddChild(m_lightSystem->m_parentNode);

      EditorScenePtr scene                            = app->GetCurrentScene();
      EditorViewport* viewport                        = static_cast<EditorViewport*>(m_params.Viewport);

      // Scene renderer will render the given scene independent of editor.
      // Editor objects will be drawn on top of scene.

      // Scene pass.
      m_sceneRenderPath->m_params.postProcessSettings = pps;
      m_sceneRenderPath->m_params.Cam                 = m_camera;
      // Keep depth for subsequent editor passes.
      m_sceneRenderPath->m_forwardRenderPass->m_params.invalidateDepthBuffer = false;

      m_sceneRenderPath->m_params.overrideLights.clear();
      if (m_params.LitMode == EditorLitMode::EditorLit)
      {
        m_sceneRenderPath->m_params.overrideLights = m_lightSystem->m_lights;
      }

      m_sceneRenderPath->m_params.MainFramebuffer = viewport->m_framebuffer;
      m_sceneRenderPath->m_params.Scene           = scene;

      if (!GetRenderSystem()->m_backbufferFormatIsSRGB)
      {
        // If a linear space back buffer is used, we need to apply gamma after imgui, so skip it in scene render path.
        m_sceneRenderPath->m_params.postProcessSettings->SetGammaCorrectionEnabledVal(false);
      }

      if (app->m_showSceneBoundary)
      {
        app->m_perFrameDebugObjects.push_back(CreateBoundingBoxDebugObject(scene->GetSceneBoundary()));
      }

      if (app->m_showBVHNodes)
      {
        scene->m_aabbTree.GetDebugBoundingBoxes(app->m_perFrameDebugObjects);
      }

      if (app->m_showPickingDebug)
      {
        if (app->m_dbgArrow)
        {
          app->m_perFrameDebugObjects.push_back(app->m_dbgArrow);
        }

        if (app->m_dbgFrustum)
        {
          app->m_perFrameDebugObjects.push_back(app->m_dbgFrustum);
        }
      }

      // Generate Selection boundary and Environment component boundary.
      m_selecteds.clear();
      scene->GetSelectedEntities(m_selecteds);

      // See through walls of the boxes being edited; the tool decides which and in what color.
      m_xrayBoxPass->m_params.Boxes.clear();
      if (const BoxEditMod* boxEdit = GetActiveBoxEditMod())
      {
        boxEdit->GetXRayBoxes(m_xrayBoxPass->m_params.Boxes, m_xrayBoxPass->m_params.Color);
      }

      // Construct gizmo objects.
      for (EntityPtr ntt : m_selecteds)
      {
        EnvironmentComponentPtr envCom = ntt->GetComponent<EnvironmentComponent>();

        if (envCom != nullptr && !ntt->IsA<Sky>())
        {
          // Build local-space BB from PositionOffset +/- Size*0.5.
          Vec3 offset = envCom->GetPositionOffsetVal();
          Vec3 half   = envCom->GetSizeVal() * 0.5f;
          BoundingBox localBB;
          localBB.min         = offset - half;
          localBB.max         = offset + half;

          // Use entity's world transform so the box is oriented.
          Mat4 worldTransform = ntt->m_node->GetTransform(TransformationSpace::TS_WORLD);
          app->m_perFrameDebugObjects.push_back(
              CreateBoundingBoxDebugObject(localBB, g_environmentGizmoColor, 1.0f, &worldTransform));
        }

        if (LightProbeVolumeComponentPtr probeCom = ntt->GetComponent<LightProbeVolumeComponent>())
        {
          // Same shape of box as an environment volume, in the owner's local space, so the volume
          // the box edit tool scales is exactly the volume that is drawn.
          Vec3 offset = probeCom->GetPositionOffsetVal();
          Vec3 half   = probeCom->GetSizeVal() * 0.5f;
          BoundingBox localBB;
          localBB.min         = offset - half;
          localBB.max         = offset + half;

          Mat4 worldTransform = ntt->m_node->GetTransform(TransformationSpace::TS_WORLD);
          app->m_perFrameDebugObjects.push_back(
              CreateBoundingBoxDebugObject(localBB, g_lightProbeGizmoColor, 1.0f, &worldTransform));
        }

        if (ProbeZone* zone = ntt->As<ProbeZone>())
        {
          const Vec3 offset = zone->GetPositionOffsetVal();
          const Vec3 half   = zone->GetSizeVal() * 0.5f;
          BoundingBox localBB;
          localBB.min         = offset - half;
          localBB.max         = offset + half;

          Mat4 worldTransform = ntt->m_node->GetTransform(TransformationSpace::TS_WORLD);
          app->m_perFrameDebugObjects.push_back(
              CreateBoundingBoxDebugObject(localBB, g_probeZoneGizmoColor, 1.0f, &worldTransform));
        }

        if (app->m_showSelectionBoundary && ntt->IsDrawable())
        {
          app->m_perFrameDebugObjects.push_back(CreateBoundingBoxDebugObject(ntt->GetBoundingBox(true)));
        }

        if (app->m_showDirectionalLightShadowFrustum)
        {
          // Directional light shadow map frustum
          if (ntt->IsA<DirectionalLight>())
          {
            EditorDirectionalLight* light = static_cast<EditorDirectionalLight*>(ntt.get());
            if (light->GetCastShadowVal())
            {
              app->m_perFrameDebugObjects.push_back(light->GetDebugShadowFrustum());
              app->m_perFrameDebugObjects.push_back(
                  CreateDebugFrustum(app->GetViewport(g_3dViewport)->GetCamera(), Vec3(0.6f, 0.2f, 0.8f), 1.5f));
            }
          }
        }
      }

      // Module debug geometry (EditorApi.h, RegisterDebugDrawFn): a module draws its own data, the
      // renderer does not know which modules exist.
      RunDebugDrawFns(scene.get(), m_selecteds, app->m_perFrameDebugObjects);

      // Per frame objects.
      EntityPtrArray editorEntities;
      editorEntities.insert(editorEntities.end(),
                            app->m_perFrameDebugObjects.begin(),
                            app->m_perFrameDebugObjects.end());

      // Billboard pass.
      m_billboardPass->m_params.Billboards = scene->GetBillboards(m_camera);
      m_billboardPass->m_params.Billboards.push_back(app->m_origin);
      m_billboardPass->m_params.Billboards.push_back(app->m_cursor);
      m_billboardPass->m_params.Viewport   = m_params.Viewport;

      // Grid. UpdateShaderParams (which Map()s GridPassData into slot 7) must happen AFTER the
      // shadow/ssao/sky passes that share slot 7 - earlier passes (e.g. ShadowPass via gauss blur)
      // would otherwise displace the grid buffer before the forward pass draws the grid. Hook it
      // into ForwardRenderPass::PreRender so the timing is right regardless of which earlier
      // passes are active in this frame.
      GridPtr grid                         = m_params.Viewport->IsA<EditorViewport2d>() ? app->m_2dGrid : app->m_grid;
      m_sceneRenderPath->m_params.grid     = grid;
      ForwardRenderPass* forwardRenderPass = m_sceneRenderPath->m_forwardRenderPass.get();
      forwardRenderPass->m_params.onPreRender = [grid, forwardRenderPass]()
      {
        grid->UpdateShaderParams();
        // Stage slot 7 on the forward render pass so ApplyRequirements (called at the top
        // of Render) re-binds the descriptor set to the grid's VkBuffer before the grid's
        // draw records. Earlier passes sharing slot 7 may have left the descriptor
        // pointing elsewhere; this gets it back on track.
        forwardRenderPass->GetRequirements().customUbos[7] = &grid->GetDataBuffer().GetBuffer();
      };

      // Light gizmos.
      for (Light* light : scene->GetLights())
      {
        if (light->GetLightType() == Light::LightType::Directional)
        {
          if (light->As<EditorDirectionalLight>()->GizmoActive())
          {
            editorEntities.push_back(light->Self<Entity>());
          }
        }
        else if (light->GetLightType() == Light::LightType::Spot)
        {
          if (light->As<EditorSpotLight>()->GizmoActive())
          {
            editorEntities.push_back(light->Self<Entity>());
          }
        }
        else
        {
          assert(light->GetLightType() == Light::LightType::Point);
          if (light->As<EditorPointLight>()->GizmoActive())
          {
            editorEntities.push_back(light->Self<Entity>());
          }
        }
      }

      // Add canvas gizmos.
      if (scene->IsLayerScene())
      {
        const EntityPtrArray& ntties = scene->GetEntities();
        for (EntityPtr ntt : ntties)
        {
          if (EditorCanvas* canvas = ntt->As<EditorCanvas>())
          {
            editorEntities.push_back(canvas->GetBorderGizmo());
          }
        }
      }

      // Reflection probe previews. A chrome sphere on the probe's own origin, showing the cubemap
      // the probe captured. It is editor only: the sphere is cached on this renderer and added to
      // this frame's editor entities, so it is never part of the scene and a game never sees it. It
      // is only drawn for the selected probe - a level full of probes would otherwise put a ball in
      // every room - and ShowChromeSphere turns it off for the selected one.
      std::unordered_map<ObjectId, EnvironmentComponent*> previewEnvironments;
      std::vector<ObjectId> sceneProbes;
      for (EntityPtr ntt : scene->GetEntities())
      {
        ReflectionProbe* probe = ntt->As<ReflectionProbe>();
        if (probe == nullptr)
        {
          continue;
        }

        EnvironmentComponentPtr env = probe->GetEnvironmentComponent();
        if (env == nullptr)
        {
          continue;
        }

        sceneProbes.push_back(probe->GetIdVal());

        // Only the probe being edited gets a ball: a level full of probes would otherwise put one
        // in every room, and the ball doubles as the selection feedback.
        if (std::find(m_selecteds.begin(), m_selecteds.end(), ntt) == m_selecteds.end())
        {
          continue;
        }

        SpherePtr& preview = m_reflectionPreviews[probe->GetIdVal()];
        if (preview == nullptr)
        {
          preview = MakeNewPtr<Sphere>();
          preview->SetNameVal("ReflectionProbePreview");

          // A reflection only material: the cubemap and nothing else, so the ball shows what the
          // probe captured instead of the room's own lighting.
          if (m_reflectionPreviewMaterial == nullptr)
          {
            m_reflectionPreviewMaterial = MakeNewPtr<Material>();
            m_reflectionPreviewMaterial->SetVertexShaderVal(
                GetShaderManager()->Create<Shader>(ShaderPath("defaultVertex.shader", true)));
            m_reflectionPreviewMaterial->SetFragmentShaderVal(
                GetShaderManager()->Create<Shader>(ShaderPath("reflectionPreviewFrag.shader", true)));
            m_reflectionPreviewMaterial->Init();
          }

          if (MaterialComponentPtr matComp = preview->GetMaterialComponent())
          {
            matComp->SetFirstMaterial(m_reflectionPreviewMaterial);
            matComp->Init(false);
          }

          if (MeshComponentPtr meshComp = preview->GetMeshComponent())
          {
            meshComp->Init(false);
          }
        }

        // The probe's own origin in world space, which is where the capture is rendered from and
        // what its parallax corrected reflections are projected against. PositionOffset moves the
        // box around that point, it does not move the point. The sphere primitive has a unit
        // radius, so a 0.25 scale is the half metre ball a probe is inspected with.
        preview->m_node->SetTranslation(probe->m_node->GetTranslation(TransformationSpace::TS_WORLD),
                                        TransformationSpace::TS_WORLD);
        preview->m_node->SetScale(Vec3(0.25f));

        previewEnvironments[preview->GetIdVal()] = env.get();
        editorEntities.push_back(preview);
      }

      // Drop the previews of probes that left the scene. A deselected probe keeps its cached
      // sphere, so selecting it again does not rebuild the mesh and material.
      for (auto it = m_reflectionPreviews.begin(); it != m_reflectionPreviews.end();)
      {
        if (std::find(sceneProbes.begin(), sceneProbes.end(), it->first) == sceneProbes.end())
        {
          it = m_reflectionPreviews.erase(it);
        }
        else
        {
          ++it;
        }
      }

      // Light probe sample points of the selected volumes, drawn by their own instanced pass.
      GatherLightProbeSamples(scene);
      GatherProbeVoxels(scene);

      // Editor pass.
      m_renderData.jobs.clear();
      EntityRawPtrArray rawNtties = ToEntityRawPtrArray(editorEntities);
      RenderJobProcessor::CreateRenderJobs(m_renderData.jobs, rawNtties);

      // A preview reflects the probe it belongs to: its jobs carry that volume's cubemap.
      for (RenderJob& job : m_renderData.jobs)
      {
        if (job.Entity == nullptr)
        {
          continue;
        }

        const auto envIt = previewEnvironments.find(job.Entity->GetIdVal());
        if (envIt != previewEnvironments.end())
        {
          job.EnvironmentVolume          = envIt->second;
          job.SecondaryEnvironmentVolume = nullptr;
        }
      }

      RenderJobProcessor::SeperateRenderData(m_renderData, true);

      m_editorPass->m_params.renderData     = &m_renderData;
      m_editorPass->m_params.Cam            = m_camera;
      m_editorPass->m_params.FrameBuffer    = viewport->m_framebuffer;
      m_editorPass->m_params.clearBuffer    = GraphicBitFields::None;

      // Skip frame pass.
      m_skipFramePass->m_params.frameBuffer = viewport->m_framebuffer;
      m_skipFramePass->m_material           = m_blackMaterial;

      // UI pass.
      UILayerPtrArray layers;
      m_uiRenderData.jobs.clear();
      GetUIManager()->GetLayers(viewport->m_viewportId, layers);

      // One call for every layer: CreateRenderJobs rebuilds its output array instead of appending to it.
      EntityRawPtrArray rawUINtties;
      for (const UILayerPtr& layer : layers)
      {
        for (const EntityPtr& ntt : layer->m_scene->GetEntities())
        {
          rawUINtties.push_back(ntt.get());
        }
      }
      RenderJobProcessor::CreateRenderJobs(m_uiRenderData.jobs, rawUINtties);

      RenderJobProcessor::SeperateRenderData(m_uiRenderData, true);

      m_uiPass->m_params.renderData  = &m_uiRenderData;
      m_uiPass->m_params.Cam         = GetUIManager()->GetUICamera();
      m_uiPass->m_params.FrameBuffer = viewport->m_framebuffer;
      m_uiPass->m_params.clearBuffer = GraphicBitFields::DepthBits;

      // Gizmo Pass.
      m_gizmoPass->m_params.Viewport = viewport;

      EditorBillboardPtr anchorGizmo = nullptr;
      if (viewport->IsA<EditorViewport2d>())
      {
        anchorGizmo = app->m_anchor;
      }
      m_gizmoPass->m_params.GizmoArray = {app->m_gizmo, anchorGizmo};
    }

    void EditorRenderer::PostRender(Renderer* renderer)
    {
      renderer->FinishPass();
      m_params.App->m_perFrameDebugObjects.clear();
    }

    namespace
    {
      /** Colour a volume that has not been baked yet is drawn with. */
      const Vec3 UnbakedProbeColor(0.5f);

      /**
       * Most markers the point view draws in a frame, over every volume shown.
       *
       * The marker table is 256 texels wide at two texels a marker, so a few million markers is
       * taller than the largest texture a GPU takes: the table then fails to allocate and nothing is
       * drawn, after the frame paid for gathering and uploading every one of them. A battle royale
       * volume is well past that. The budget is spent on whole bricks, nearest to the camera first
       * and only those in the view, so what is drawn is drawn at full density - the probes the
       * author is looking at - and the far ones are left out rather than every one thinned out.
       */
      constexpr size_t MaxProbeMarkers = 128 * 1024;

      /** Colour and legend text of one state of the status view. Colours are linear, as the markers take them. */
      struct ProbeStatusStyle
      {
        Vec3 color;
        const char* name;
      };

      /**
       * The states the status view tells apart. Indexed by ProbeBakeStatus up to DroppedWalledOff; the
       * cold colours carry a value the shader samples, the warm ones are the probes it drops. The rest
       * are the states a bake with recorded status never shows, listed only when a marker has them.
       */
      const ProbeStatusStyle ProbeStatusStyles[] = {
          {Vec3(0.02f, 0.60f, 0.05f), "Traced"},
          {Vec3(0.00f, 0.75f, 0.80f), "Traced, pushed out of geometry"},
          {Vec3(0.03f, 0.12f, 1.00f), "Filled from the nearest traced probe"},
          {Vec3(0.45f, 0.10f, 1.00f), "Blended with the coarser level"},
          {Vec3(1.00f, 0.25f, 0.00f), "Dropped: against a surface"},
          {Vec3(0.80f, 0.01f, 0.01f), "Dropped: inside geometry"},
          {Vec3(1.00f, 0.80f, 0.00f), "Dropped: walled off from traced probes"},
          {Vec3(0.80f, 0.80f, 0.80f), "Has a value (old bake, no status)"},
          {Vec3(0.10f, 0.00f, 0.00f), "Dropped (old bake, no status)"},
          {UnbakedProbeColor, "Not baked"}
      };

      constexpr uint RecordedStatusStyles = (uint) ProbeBakeStatus::DroppedWalledOff + 1;
      constexpr uint OldCoveredStyle      = RecordedStatusStyles;
      constexpr uint OldDroppedStyle      = RecordedStatusStyles + 1;
      constexpr uint UnbakedStyle         = RecordedStatusStyles + 2;
      constexpr uint StatusStyleCount     = RecordedStatusStyles + 3;

      /** Index in ProbeStatusStyles of a baked probe. */
      uint ProbeStatusStyleOf(ProbeBakeStatus status, bool coverage)
      {
        if (status == ProbeBakeStatus::Unknown)
        {
          return coverage ? OldCoveredStyle : OldDroppedStyle;
        }

        return (uint) status;
      }

      /** A level marker's radius at most this share of its own spacing. */
      constexpr float LevelMarkerFraction = 0.3f;

      /** Radius of the line from a pushed probe to its lattice position, over its marker's radius. */
      constexpr float PushLineFraction    = 0.15f;

      /** LevelSplit to the power `level`: how much finer a level's lattice is than the base. */
      uint ProbeLevelScale(uint level)
      {
        uint scale = 1;
        for (uint i = 0; i < level; ++i)
        {
          scale *= ProbeBrickPool::LevelSplit;
        }

        return scale;
      }

      /**
       * Colour of a baked probe: the DC term of its spherical harmonics, read back out of the pool.
       *
       * The coefficients are stored already convolved with the clamped cosine and divided by pi, so
       * the DC term is the omnidirectional irradiance at that point. 0.282095 is the Y00 basis
       * value, the constant probeGI.shader applies for the same term, and the volume's intensity
       * scales it the way the forward pass scales the ambient it contributes. This is the default
       * colour the point view draws with: the light the probe holds, not where it came from.
       */
      Vec3 ProbeSampleColor(const ProbeBrickPool& pool, const UVec3& probe, float intensity)
      {
        Vec3 dc(0.0f);
        bool coverage = false;
        ReadProbeBrickPoolProbe(pool, probe, dc, coverage);

        return glm::clamp(dc * (0.282095f * intensity), Vec3(0.0f), Vec3(1.0f));
      }

    } // namespace

    namespace
    {
      /** Chunks whose voxels are made together, on the worker pool, while the view fills its table. */
      constexpr size_t VoxelChunkBatch = 512;

      /** Most voxels the view draws in a frame, the nearest chunks in view first. */
      constexpr size_t MaxVoxelMarkers = 300000;

      /** Marker half edge over the voxel edge: a hair under a half, so the grid reads as voxels. */
      constexpr float VoxelMarkerScale = 0.45f;

      /** Camera movement, in voxels, and turn below which the voxel table is not rebuilt. */
      constexpr float VoxelRefreshMove = 2.0f;
      constexpr float VoxelRefreshTurn = 0.999f;

      const Vec3 VoxelSurfaceColor     = Vec3(0.55f);
      const Vec3 VoxelInteriorColor    = Vec3(0.9f, 0.12f, 0.08f);
    } // namespace

    void EditorRenderer::GatherProbeVoxels(const ScenePtr& scene)
    {
      using LightProbeBake::VoxelState;

      std::vector<Vec4>& samples = m_voxelVisual->m_params.Samples;

      // The first volume that shows its grid.
      LightProbeBake::ProbeVoxelGridPtr grid;
      int layers = 0;
      if (scene != nullptr && m_camera != nullptr)
      {
        for (const EntityPtr& ntt : scene->GetEntities())
        {
          LightProbe* probe = ntt->As<LightProbe>();
          if (probe == nullptr || probe->GetProbeVolume() == nullptr)
          {
            continue;
          }

          const auto* editorVolume = probe->GetProbeVolume()->As<EditorLightProbeVolumeComponent>();
          if (editorVolume == nullptr)
          {
            continue;
          }

          layers =
              (editorVolume->GetVisualizeVoxelsVal() ? 1 : 0) | (editorVolume->GetVisualizeVoxelInteriorVal() ? 2 : 0);
          if (layers == 0)
          {
            continue;
          }

          grid = editorVolume->GetVoxels();
          if (grid != nullptr && !grid->Empty())
          {
            break;
          }
          grid = nullptr;
        }
      }

      if (grid == nullptr)
      {
        samples.clear();
        m_voxelVisual->m_params.Dirty = true;
        m_voxelGrid                   = nullptr;
        m_voxelChunks.clear();
        return;
      }

      // The chunks with something to draw: the blocks a surface passes through, and the interior blocks
      // beside one that is not all interior.
      const bool rebuilt = grid != m_voxelGrid;
      if (rebuilt)
      {
        m_voxelGrid           = grid;
        const UVec3 dims      = grid->BlockDims();
        const float blockEdge = grid->VoxelSize() * (float) LightProbeBake::ProbeVoxelGrid::BlockSize;
        m_voxelChunks.clear();

        const auto isShown = [&](const UVec3& block) -> bool
        {
          VoxelState state = VoxelState::Open;
          if (!grid->IsUniformBlock(block, state))
          {
            return true;
          }

          for (int face = 0; face < 6 && state == VoxelState::Interior; ++face)
          {
            const int axis = face / 2;
            const bool up  = (face & 1) != 0;
            if (up ? block[axis] + 1 >= dims[axis] : block[axis] == 0)
            {
              continue;
            }

            UVec3 next           = block;
            next[axis]           = up ? block[axis] + 1 : block[axis] - 1;
            VoxelState nextState = VoxelState::Open;
            if (!grid->IsUniformBlock(next, nextState) || nextState != state)
            {
              return true;
            }
          }
          return false;
        };

        for (uint z = 0; z < dims.z; ++z)
        {
          for (uint y = 0; y < dims.y; ++y)
          {
            for (uint x = 0; x < dims.x; ++x)
            {
              if (isShown(UVec3(x, y, z)))
              {
                VoxelChunk chunk;
                chunk.block   = UVec3(x, y, z);
                chunk.box.min = grid->Origin() + Vec3(chunk.block) * blockEdge;
                chunk.box.max = chunk.box.min + Vec3(blockEdge);
                m_voxelChunks.push_back(std::move(chunk));
              }
            }
          }
        }
      }

      // The table is rebuilt only when the view moved enough to change what is nearest.
      const Vec3 eye   = m_camera->Position();
      const Vec3 dir   = m_camera->Direction();
      const bool moved = glm::distance(eye, m_voxelEye) > VoxelRefreshMove * grid->VoxelSize() ||
                         glm::dot(dir, m_voxelDir) < VoxelRefreshTurn;
      if (!rebuilt && !moved && layers == m_voxelLayers && !samples.empty())
      {
        m_voxelVisual->m_params.Dirty = false;
        return;
      }

      m_voxelEye                    = eye;
      m_voxelDir                    = dir;
      m_voxelLayers                 = layers;
      m_voxelVisual->m_params.Dirty = true;
      samples.clear();

      const Frustum frustum = ExtractFrustum(m_camera->GetProjectViewMatrix(), false);
      std::vector<std::pair<float, size_t>> visible;
      for (size_t index = 0; index < m_voxelChunks.size(); ++index)
      {
        const VoxelChunk& chunk = m_voxelChunks[index];
        if (FrustumBoxIntersection(frustum, chunk.box) == IntersectResult::Outside)
        {
          continue;
        }

        const Vec3 toCentre = chunk.box.GetCenter() - eye;
        visible.push_back({glm::dot(toCentre, toCentre), index});
      }
      std::sort(visible.begin(), visible.end());

      // Two table entries a voxel.
      constexpr size_t MaxEntries = MaxVoxelMarkers * 2;
      for (size_t first = 0; first < visible.size() && samples.size() < MaxEntries; first += VoxelChunkBatch)
      {
        const size_t last = glm::min(first + VoxelChunkBatch, visible.size());

        using poolstl::iota_iter;
        std::for_each(TKExecByConditional(true, WorkerManager::BulkPool),
                      iota_iter<size_t>(first),
                      iota_iter<size_t>(last),
                      [&](size_t index) { BuildVoxelChunk(*grid, m_voxelChunks[visible[index].second]); });

        for (size_t index = first; index < last && samples.size() < MaxEntries; ++index)
        {
          const VoxelChunk& chunk = m_voxelChunks[visible[index].second];
          if ((layers & 1) != 0)
          {
            samples.insert(samples.end(), chunk.surface.begin(), chunk.surface.end());
          }
          if ((layers & 2) != 0)
          {
            samples.insert(samples.end(), chunk.interior.begin(), chunk.interior.end());
          }
        }
      }
    }

    void EditorRenderer::BuildVoxelChunk(const LightProbeBake::ProbeVoxelGrid& grid, VoxelChunk& chunk)
    {
      using LightProbeBake::VoxelState;

      if (chunk.built)
      {
        return;
      }
      chunk.built       = true;

      // A surface voxel with an open neighbour, and an interior voxel with one that is not interior: both
      // are the skins the eye reads, the voxels behind them would only cost the cap.
      const auto isSkin = [&](const UVec3& voxel, VoxelState self) -> bool
      {
        for (int face = 0; face < 6; ++face)
        {
          const int axis = face / 2;
          const bool up  = (face & 1) != 0;
          if (up ? voxel[axis] + 1 >= grid.Dims()[axis] : voxel[axis] == 0)
          {
            continue;
          }

          UVec3 next             = voxel;
          next[axis]             = up ? voxel[axis] + 1 : voxel[axis] - 1;
          const VoxelState other = grid.At(next.x, next.y, next.z);
          if (self == VoxelState::Surface ? other == VoxelState::Open : other != VoxelState::Interior)
          {
            return true;
          }
        }
        return false;
      };

      const float radius = grid.VoxelSize() * VoxelMarkerScale;
      const UVec3 from   = chunk.block * LightProbeBake::ProbeVoxelGrid::BlockSize;
      const UVec3 to     = from + UVec3(LightProbeBake::ProbeVoxelGrid::BlockSize);
      for (uint z = from.z; z < to.z; ++z)
      {
        for (uint y = from.y; y < to.y; ++y)
        {
          for (uint x = from.x; x < to.x; ++x)
          {
            const VoxelState self = grid.At(x, y, z);
            if (self == VoxelState::Open || !isSkin(UVec3(x, y, z), self))
            {
              continue;
            }

            std::vector<Vec4>& list = self == VoxelState::Surface ? chunk.surface : chunk.interior;
            list.push_back(Vec4(grid.Centre(x, y, z), radius));
            list.push_back(Vec4(self == VoxelState::Surface ? VoxelSurfaceColor : VoxelInteriorColor, 1.0f));
          }
        }
      }
    }

    void EditorRenderer::GatherLightProbeSamples(const ScenePtr& scene)
    {
      std::vector<Vec4>& samples = m_probeVisual->m_params.Samples;
      samples.clear();
      m_showProbeDensity = false;
      m_probeStatusRows.clear();

      if (scene == nullptr || m_camera == nullptr)
      {
        return;
      }

      /** What one shown volume needs to place and colour its markers. */
      struct VolumeView
      {
        const ProbeBrickPool* bricks = nullptr;
        bool baked                   = false;
        bool showStatus              = false;
        UVec3 resolution;
        Mat4 world;
        Vec3 boxMin;
        Vec3 size;
        float intensity    = 1.0f;
        float markerRadius = 0.05f;
      };

      /** A brick in view, and how far its centre is from the camera. */
      struct BrickView
      {
        size_t volume = 0;
        UVec3 brick;
        float distance2 = 0.0f;
        /** 0 for the base lattice; a level brick is read by its table value. */
        uint level      = 0;
        uint slot       = 0;
      };

      std::vector<VolumeView> volumes;
      std::vector<BrickView> visible;

      const Frustum frustum   = ExtractFrustum(m_camera->GetProjectViewMatrix(), false);
      const Vec3 eye          = m_camera->Position();
      const UVec3 brickProbes = UVec3(ProbeBrickPool::BrickProbes);

      for (const EntityPtr& ntt : scene->GetEntities())
      {
        LightProbe* probe = ntt->As<LightProbe>();
        if (probe == nullptr)
        {
          continue;
        }

        // The volume's own toggle, not the selection: a level keeps the points on for the volume it
        // is lighting, and several volumes can be shown at once. The flag lives on the editor
        // component, the half a viewport view belongs to.
        LightProbeVolumeComponentPtr volume = probe->GetProbeVolume();
        if (volume == nullptr)
        {
          continue;
        }

        const auto* editorVolume = volume->As<EditorLightProbeVolumeComponent>();
        if (editorVolume != nullptr && editorVolume->GetVisualizeProbeDensityVal() && !m_showProbeDensity)
        {
          m_showProbeDensity         = true;

          // The legend names each level's spacing: the base lattice's, divided by LevelSplit a level.
          const ProbeBrickPool& pool = volume->GetBrickPool();
          Vec3 bakedMin, bakedMax;
          Mat4 bakedTransform;
          if (volume->IsBaked() && pool.probeGrid.x > 0 && volume->GetBakedBox(bakedMin, bakedMax, bakedTransform))
          {
            m_probeDensitySpacing = (bakedMax.x - bakedMin.x) / (float) pool.probeGrid.x;
            m_probeDensityLevels  = pool.levelCount;
          }
          else
          {
            m_probeDensitySpacing = 0.0f;
            m_probeDensityLevels  = 0;
          }
        }

        if (editorVolume == nullptr || !editorVolume->GetVisualizeProbeVal())
        {
          continue;
        }

        VolumeView view;
        view.bricks             = &volume->GetBrickPool();
        view.baked              = volume->IsBaked();

        // A baked volume keeps the grid the pool was packed from while the box follows the entity,
        // which is the pairing the forward pass interpolates. Before a bake the grid is the one the
        // volume would bake, so the point layout can be inspected ahead of it. A grid the capacity
        // refuses is not drawn: it cannot be baked.
        view.resolution         = view.baked ? view.bricks->probeGrid : volume->ComputeBakeResolution();
        const size_t probeCount = (size_t) view.resolution.x * view.resolution.y * view.resolution.z;
        if (probeCount == 0 || !volume->ProbeGridFits(view.resolution))
        {
          continue;
        }

        // Drawn where the shader reads them: in the box the bake was traced in once there is one,
        // otherwise in the box the next bake would cover.
        Vec3 bakedMin, bakedMax;
        Mat4 bakedTransform;
        if (view.baked && volume->GetBakedBox(bakedMin, bakedMax, bakedTransform))
        {
          view.world  = bakedTransform;
          view.size   = bakedMax - bakedMin;
          view.boxMin = bakedMin;
        }
        else
        {
          // The grid the next bake would trace spans whole bricks, grown around the drawn box's
          // centre (ComputeBakeSize); spreading it over Size would draw the probes closer than the
          // spacing they will have. The lattice is world aligned, whichever way the node is turned.
          view.world  = Mat4(1.0f);
          view.size   = volume->ComputeBakeSize();
          view.boxMin = Vec3(volume->GetBoundingBox().GetCenter()) - view.size * 0.5f;
        }
        view.intensity           = volume->GetIntensityVal();
        view.markerRadius        = editorVolume->GetVisualizeProbeSizeVal();
        view.showStatus          = editorVolume->GetVisualizeProbeStatusVal();

        const size_t volumeIndex = volumes.size();
        volumes.push_back(view);

        // A baked volume is walked brick by brick and only the slotted bricks are candidates. A
        // brick without a slot holds no probe at all - the bake traced nothing in it, the shader
        // never reads it and the pixel there takes the sky - so it is neither light nor a hole worth
        // a marker. Before a bake every brick of the grid is a candidate.
        const UVec3 brickGrid = (view.resolution + brickProbes - UVec3(1)) / brickProbes;
        for (uint bz = 0; bz < brickGrid.z; ++bz)
        {
          for (uint by = 0; by < brickGrid.y; ++by)
          {
            for (uint bx = 0; bx < brickGrid.x; ++bx)
            {
              if (view.baked)
              {
                const ProbeBrickPool& pool = *view.bricks;
                const size_t brickIndex    = ((size_t) bz * pool.brickGrid.y + by) * pool.brickGrid.x + bx;
                if (brickIndex >= pool.indirection.size() || pool.indirection[brickIndex] == ProbeBrickPool::SlotNone)
                {
                  continue;
                }
              }

              // The brick's probes in world space: its first and last cell centres, through the
              // volume's transform, which may rotate it.
              const UVec3 first = UVec3(bx, by, bz) * brickProbes;
              const UVec3 last  = glm::min(first + brickProbes, view.resolution) - UVec3(1);
              const Vec3 lo     = view.boxMin + (Vec3(first) + Vec3(0.5f)) / Vec3(view.resolution) * view.size;
              const Vec3 hi     = view.boxMin + (Vec3(last) + Vec3(0.5f)) / Vec3(view.resolution) * view.size;

              BoundingBox box;
              for (int corner = 0; corner < 8; ++corner)
              {
                const Vec3 local((corner & 1) ? hi.x : lo.x, (corner & 2) ? hi.y : lo.y, (corner & 4) ? hi.z : lo.z);
                box.UpdateBoundary(Vec3(view.world * Vec4(local, 1.0f)));
              }

              // Grown by the marker so a probe whose sphere pokes into the view is not culled.
              box.min -= Vec3(view.markerRadius);
              box.max += Vec3(view.markerRadius);

              if (FrustumBoxIntersection(frustum, box) == IntersectResult::Outside)
              {
                continue;
              }

              const Vec3 toCentre = box.GetCenter() - eye;
              visible.push_back({volumeIndex, UVec3(bx, by, bz), glm::dot(toCentre, toCentre)});
            }
          }
        }

        // The levels' bricks, on their own finer lattices. A base brick that is refined keeps its
        // own probes too: the lookup still reads them in the cells no finer brick covers.
        if (view.baked)
        {
          for (const ProbeLevelBrickRef& level : ListProbeLevelBricks(*view.bricks))
          {
            const uint scale       = ProbeLevelScale(level.level);
            const UVec3 resolution = view.resolution * scale;
            const UVec3 first      = level.brick * brickProbes;
            const Vec3 lo          = view.boxMin + (Vec3(first) + Vec3(0.5f)) / Vec3(resolution) * view.size;
            const Vec3 hi = view.boxMin + (Vec3(first + brickProbes) - Vec3(0.5f)) / Vec3(resolution) * view.size;

            BoundingBox box;
            for (int corner = 0; corner < 8; ++corner)
            {
              const Vec3 local((corner & 1) ? hi.x : lo.x, (corner & 2) ? hi.y : lo.y, (corner & 4) ? hi.z : lo.z);
              box.UpdateBoundary(Vec3(view.world * Vec4(local, 1.0f)));
            }

            box.min -= Vec3(view.markerRadius);
            box.max += Vec3(view.markerRadius);
            if (FrustumBoxIntersection(frustum, box) == IntersectResult::Outside)
            {
              continue;
            }

            const Vec3 toCentre = box.GetCenter() - eye;
            visible.push_back({volumeIndex, level.brick, glm::dot(toCentre, toCentre), level.level, level.slot});
          }
        }
      }

      // Nearest first, whole bricks, until the budget is spent.
      std::sort(visible.begin(),
                visible.end(),
                [](const BrickView& a, const BrickView& b) { return a.distance2 < b.distance2; });

      bool styleSeen[StatusStyleCount] = {};
      const auto statusColor           = [&styleSeen](uint style) -> const Vec3&
      {
        styleSeen[style] = true;
        return ProbeStatusStyles[style].color;
      };

      for (const BrickView& brickView : visible)
      {
        if (samples.size() / 2 >= MaxProbeMarkers)
        {
          break;
        }

        const VolumeView& view = volumes[brickView.volume];

        // A level's lattice is LevelSplit^level times finer, and its markers shrink with it so the
        // points of a 0.1 m brick do not merge into one blob.
        const uint scale       = ProbeLevelScale(brickView.level);
        const UVec3 resolution = view.resolution * scale;
        const float markerRadius =
            brickView.level == 0
                ? view.markerRadius
                : glm::min(view.markerRadius, LevelMarkerFraction * view.size.x / (float) resolution.x);

        const auto pushPoint = [&](const UVec3& probe, const Vec3& color, const Vec3& push = Vec3(0.0f))
        {
          // The same cell centres the baker traces, so a point sits where its probe is. A pushed probe
          // is drawn where it was measured, tied to the lattice position the shader reads it at.
          const Vec3 uvw((probe.x + 0.5f) / (float) resolution.x,
                         (probe.y + 0.5f) / (float) resolution.y,
                         (probe.z + 0.5f) / (float) resolution.z);
          const Vec3 local   = view.boxMin + uvw * view.size;
          const Vec3 lattice = Vec3(view.world * Vec4(local, 1.0f));
          const Vec3 offset  = Vec3(view.world * Vec4(push / Vec3(resolution) * view.size, 0.0f));

          samples.push_back(Vec4(lattice + offset, markerRadius));
          samples.push_back(Vec4(color, 1.0f));

          if (push != Vec3(0.0f))
          {
            samples.push_back(Vec4(lattice, markerRadius * PushLineFraction));
            samples.push_back(Vec4(offset, LightProbeVisualPass::LineMark));
          }
        };

        if (brickView.level > 0)
        {
          const UVec3 first = brickView.brick * brickProbes;
          for (uint z = 0; z < brickProbes.z; ++z)
          {
            for (uint y = 0; y < brickProbes.y; ++y)
            {
              for (uint x = 0; x < brickProbes.x; ++x)
              {
                Vec3 dc(0.0f);
                bool coverage          = false;
                ProbeBakeStatus status = ProbeBakeStatus::Unknown;
                Vec3 push(0.0f);
                ReadProbeBrickPoolSlab(*view.bricks, brickView.slot, UVec3(x, y, z), dc, coverage, &status, &push);
                if (view.showStatus)
                {
                  pushPoint(first + UVec3(x, y, z), statusColor(ProbeStatusStyleOf(status, coverage)), push);
                }
                else if (coverage)
                {
                  pushPoint(first + UVec3(x, y, z),
                            glm::clamp(dc * (0.282095f * view.intensity), Vec3(0.0f), Vec3(1.0f)),
                            push);
                }
              }
            }
          }

          continue;
        }

        const UVec3 first = brickView.brick * brickProbes;
        const UVec3 last  = glm::min(first + brickProbes, view.resolution);

        for (uint z = first.z; z < last.z; ++z)
        {
          for (uint y = first.y; y < last.y; ++y)
          {
            for (uint x = first.x; x < last.x; ++x)
            {
              const UVec3 probe(x, y, z);
              if (!view.baked)
              {
                pushPoint(probe, view.showStatus ? statusColor(UnbakedStyle) : UnbakedProbeColor);
                continue;
              }

              Vec3 dc(0.0f);
              bool coverage          = false;
              ProbeBakeStatus status = ProbeBakeStatus::Unknown;
              Vec3 push(0.0f);
              ReadProbeBrickPoolProbe(*view.bricks, probe, dc, coverage, &status, &push);

              // The colour is the light the probe holds - that is what the view is for - and a probe
              // the shader drops is not drawn. The status palette is opt in, and it answers a
              // different question: what the bake did with every probe of a slotted brick.
              if (view.showStatus)
              {
                pushPoint(probe, statusColor(ProbeStatusStyleOf(status, coverage)), push);
              }
              else if (coverage)
              {
                pushPoint(probe, ProbeSampleColor(*view.bricks, probe, view.intensity), push);
              }
            }
          }
        }
      }

      const bool showsStatus =
          std::any_of(volumes.begin(), volumes.end(), [](const VolumeView& view) { return view.showStatus; });
      for (uint style = 0; showsStatus && style < StatusStyleCount; ++style)
      {
        if (style < RecordedStatusStyles || styleSeen[style])
        {
          // Encoded the way lightProbeVisFrag.shader encodes the marker.
          constexpr float InverseGamma = 1.0f / 2.2f;
          m_probeStatusRows.push_back(
              {glm::pow(ProbeStatusStyles[style].color, Vec3(InverseGamma)), ProbeStatusStyles[style].name});
        }
      }
    }

    void EditorRenderer::SetLitMode(Renderer* renderer, EditorLitMode mode)
    {
      switch (mode)
      {
        case EditorLitMode::EditorLit:
        case EditorLitMode::FullyLit:
        case EditorLitMode::Game:
          renderer->m_shadingMode = ShadingMode::None;
          break;
        case EditorLitMode::Lighing:
          renderer->m_shadingMode = ShadingMode::Lighting;
          break;
        case EditorLitMode::Albedo:
          renderer->m_shadingMode = ShadingMode::Albedo;
          break;
        case EditorLitMode::Normal:
          renderer->m_shadingMode = ShadingMode::Normal;
          break;
        case EditorLitMode::Metallic:
          renderer->m_shadingMode = ShadingMode::Metallic;
          break;
        case EditorLitMode::Roughness:
          renderer->m_shadingMode = ShadingMode::Roughness;
          break;
      }
    }

    void EditorRenderer::InitRenderer()
    {
      m_lightSystem   = MakeNewPtr<ThreePointLightSystem>();

      // Create render mode materials.
      m_unlitOverride = GetMaterialManager()->GetCopyOfUnlitMaterial();
      m_blackMaterial = GetMaterialManager()->GetCopyOfUnlitMaterial();
      m_unlitOverride->Init();
      m_blackMaterial->Init();

      m_billboardPass       = MakeNewPtr<BillboardPass>();
      m_sceneRenderPath     = MakeNewPtr<ForwardSceneRenderPath>();
      m_uiPass              = MakeNewPtr<ForwardRenderPass>();
      m_editorPass          = MakeNewPtr<ForwardRenderPass>();
      m_gizmoPass           = MakeNewPtr<GizmoPass>();
      m_outlinePass         = MakeNewPtr<OutlinePass>();
      m_probeVisual         = MakeNewPtr<LightProbeVisualPass>();
      m_voxelVisual         = MakeNewPtr<LightProbeVisualPass>(true);
      m_xrayBoxPass         = MakeNewPtr<XRayBoxPass>();
      m_skipFramePass       = MakeNewPtr<FullQuadPass>();
      m_resolvedFramebuffer = MakeNewPtr<Framebuffer>();
    }

    RenderTargetPtr EditorRenderer::PrepareViewportResolveTarget(RenderTargetPtr viewportColor)
    {
      using Attachment = Framebuffer::Attachment;

      if (viewportColor == nullptr || !viewportColor->IsMultiSampled())
      {
        return nullptr;
      }

      const int width  = viewportColor->m_width;
      const int height = viewportColor->m_height;

      // The frame the viewport just built, at the size the resolve has to write. Nothing here may replace the
      // color attachment once it exists: the handle ImGui already recorded names it, so a reconstruction
      // between the two would leave that handle pointing at a texture nothing writes.
      m_resolvedFramebuffer->ReconstructIfNeeded({width, height, false, true, MsaaSampleCount::x0});

      RenderTargetPtr resolvedRt = m_resolvedFramebuffer->GetColorAttachment(Attachment::ColorAttachment0);
      if (resolvedRt == nullptr)
      {
        // Same target the resolve builds for itself when it finds none: the viewport's format without the
        // samples. Built here, in the frame the image is recorded, it can be sampled above.
        TextureSettings rtSettings = viewportColor->Settings();
        rtSettings.msaaCount       = MsaaSampleCount::x0;

        resolvedRt                 = MakeNewPtr<RenderTarget>();
        resolvedRt->ReconstructIfNeeded(width, height, &rtSettings);

        m_resolvedFramebuffer->SetColorAttachment(Attachment::ColorAttachment0, resolvedRt);
      }

      viewportColor->m_resolvedTexture = resolvedRt;
      return resolvedRt;
    }

    void EditorRenderer::OutlineSelecteds(Renderer* renderer)
    {
      if (m_selecteds.empty())
      {
        return;
      }
      EntityPtrArray selecteds = m_selecteds; // Copy

      Viewport* viewport       = m_params.Viewport;
      CameraPtr viewportCamera = viewport->GetCamera();
      auto RenderFn            = [this, viewport, renderer, &viewportCamera](const EntityPtrArray& selection,
                                                                             const Vec4& color) -> void
      {
        if (selection.empty())
        {
          return;
        }

        EntityPtrArray highlightList = selection;

        // Extend the render jobs for prefabs.
        for (EntityPtr ntt : selection)
        {
          if (ntt->IsA<Prefab>())
          {
            auto addToSelectionFn = [&highlightList](Node* node) { highlightList.push_back(node->OwnerEntity()); };
            TraverseNodeHierarchyBottomUp(ntt->m_node, addToSelectionFn);
          }
        }

        RenderJobArray renderJobs;
        EntityRawPtrArray billboardNtties;
        for (EntityPtr entity : highlightList)
        {
          // Disable light gizmos
          if (Light* light = entity->As<Light>())
          {
            EnableLightGizmo(light, false);
          }

          // Add billboards to draw list
          EditorScenePtr scene = m_params.App->GetCurrentScene();
          EntityPtr billboard  = scene->GetBillboard(entity);

          if (billboard == nullptr)
          {
            // The map is filled lazily by the inspector, so a bulk selection holds entities
            // that never had a billboard made for them and their gizmo would never be
            // highlighted.
            scene->ValidateBillboard(entity);
            billboard = scene->GetBillboard(entity);
          }

          if (billboard)
          {
            static_cast<Billboard*>(billboard.get())->LookAt(viewportCamera, viewport->GetBillboardScale());
            billboardNtties.push_back(billboard.get());
          }
        }

        // A text is outlined by its box: around its glyphs the outline would trace every letter.
        for (EntityPtr& entity : highlightList)
        {
          if (EditorText* text = entity->As<EditorText>())
          {
            entity = text->GetSelectionProxy();
          }
        }

        EntityRawPtrArray rawNtties = ToEntityRawPtrArray(highlightList);
        RenderJobProcessor::CreateRenderJobs(renderJobs, rawNtties, true);

        // One call for the whole batch: CreateRenderJobs reuses its output array when the size
        // matches, so calling it once per billboard overwrites the previous job and only the
        // last billboard of a bulk selection ends up highlighted.
        RenderJobArray billboardJobs;
        RenderJobProcessor::CreateRenderJobs(billboardJobs, billboardNtties, true);

        FrustumCull(renderJobs, viewportCamera, m_unCulledRenderJobs);

        // Billboards are appended after the cull, not before it: they are camera facing gizmos
        // that the editor draws without a frustum test everywhere else, and a gizmo bounding box
        // taken before LookAt sits at the origin, so culling them drops the highlight of every
        // selected light.
        m_unCulledRenderJobs.insert(m_unCulledRenderJobs.end(), billboardJobs.begin(), billboardJobs.end());

        // Set parameters of pass
        m_outlinePass->m_params.Camera       = viewportCamera;
        m_outlinePass->m_params.FrameBuffer  = viewport->m_framebuffer;
        m_outlinePass->m_params.OutlineColor = color;
        m_outlinePass->m_params.RenderJobs   = &m_unCulledRenderJobs;

        m_passArray.clear();
        m_passArray.push_back(m_outlinePass);
        RenderPath::Render(renderer);

        // Enable light gizmos back
        for (EntityPtr entity : highlightList)
        {
          if (Light* light = entity->As<Light>())
          {
            EnableLightGizmo(light, true);
          }
        }
      };

      EntityPtr primary = selecteds.back();

      selecteds.pop_back();
      RenderFn(selecteds, g_selectHighLightSecondaryColor);

      selecteds.clear();
      selecteds.push_back(primary);

      RenderFn(selecteds, g_selectHighLightPrimaryColor);
    }

  } // namespace Editor
} // namespace ToolKit
