/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "WorldSettingsWindow.h"

#include "App.h"
#include "CustomDataView.h"
#include "EditorScene.h"
#include "EditorTypes.h"
#include "UI.h"

#include <BloomPass.h>
#include <EngineSettings.h>
#include <LightmapSettings.h>

namespace ToolKit
{
  namespace Editor
  {
    namespace
    {
      /** Empty space under the last section, in pixels. */
      constexpr float BottomPadding = 20.0f;
    } // namespace

    TKDefineClass(WorldSettingsWindow, Window);

    WorldSettingsWindow::WorldSettingsWindow() { m_name = g_worldSettingsStr; }

    WorldSettingsWindow::~WorldSettingsWindow() {}

    bool WorldSettingsWindow::ShowSection(const char* label)
    {
      return ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen);
    }

    void WorldSettingsWindow::Show()
    {
      EngineSettings& engineSettings = GetEngineSettings();
      PostProcessingSettingsPtr pps  = engineSettings.m_postProcessing;

      ImGui::SetNextWindowSize(ImVec2(300, 600), ImGuiCond_Once);
      if (ImGui::Begin(m_name.c_str(), &m_visible))
      {
        HandleStates();

        ImVec2 avail = ImGui::GetContentRegionAvail();
        ImGui::BeginChild("WorldSettingsChild", ImVec2(0, avail.y), false, ImGuiWindowFlags_None);

      if (ShowSection("ToneMapping"))
      {
        bool tonemappingEnabled = pps->GetTonemappingEnabledVal();
        if (ImGui::Checkbox("Enable Tonemapping", &tonemappingEnabled))
        {
          pps->SetTonemappingEnabledVal(tonemappingEnabled);
        }
        CustomDataView::ShowVariant(&pps->ParamTonemapperMode(), nullptr);
      }

      if (ShowSection("Bloom"))
      {
        bool bloomEnabled = pps->GetBloomEnabledVal();
        if (ImGui::Checkbox("Bloom##1", &bloomEnabled))
        {
          pps->SetBloomEnabledVal(bloomEnabled);
        }

        float bloomIntensity = pps->GetBloomIntensityVal();
        if (ImGui::DragFloat("Bloom Intensity", &bloomIntensity, 0.01f, 0.0f, 100.0f))
        {
          pps->SetBloomIntensityVal(bloomIntensity);
        }

        float bloomThreshold = pps->GetBloomThresholdVal();
        if (ImGui::DragFloat("Bloom Threshold", &bloomThreshold, 0.01f, 0.0f, 100.0f))
        {
          pps->SetBloomThresholdVal(bloomThreshold);
        }

        // The pass clamps the count as well; the slider keeps the stored value inside the levels the
        // pyramid has, so a typed in value can not be saved out of range.
        int bloomIterationCount = pps->GetBloomIterationCountVal();
        if (ImGui::SliderInt("Bloom Iteration Count",
                             &bloomIterationCount,
                             1,
                             BloomPass::LevelCount,
                             "%d",
                             ImGuiSliderFlags_AlwaysClamp))
        {
          pps->SetBloomIterationCountVal(bloomIterationCount);
        }

        float bloomRadius = pps->GetBloomRadiusVal();
        if (ImGui::SliderFloat("Bloom Radius", &bloomRadius, 0.0f, 1.0f, "%.2f"))
        {
          pps->SetBloomRadiusVal(bloomRadius);
        }
      }

      if (ShowSection("Depth of Field"))
      {
        bool dofEnabled = pps->GetDepthOfFieldEnabledVal();
        if (ImGui::Checkbox("Depth of Field##1", &dofEnabled))
        {
          pps->SetDepthOfFieldEnabledVal(dofEnabled);
        }

        ImGui::BeginDisabled(!dofEnabled);

        float dofFocusPoint = pps->GetFocusPointVal();
        if (ImGui::DragFloat("Focus Point", &dofFocusPoint, 0.1f, 0.0f, 100.0f))
        {
          pps->SetFocusPointVal(dofFocusPoint);
        }

        float dofFocusScale = pps->GetFocusScaleVal();
        if (ImGui::DragFloat("Focus Scale", &dofFocusScale, 0.01f, 1.0f, 200.0f))
        {
          pps->SetFocusScaleVal(dofFocusScale);
        }

        const char* items[] = {"Low", "Normal", "High"};
        uint itemCount      = sizeof(items) / sizeof(items[0]);
        int blurQuality     = pps->GetDofBlurQualityVal();
        if (ImGui::BeginCombo("Blur Quality", items[blurQuality]))
        {
          for (uint itemIndx = 0; itemIndx < itemCount; itemIndx++)
          {
            bool isSelected      = false;
            const char* itemName = items[itemIndx];
            ImGui::Selectable(itemName, &isSelected);
            if (isSelected)
            {
              pps->SetDofBlurQualityVal(itemIndx);
            }
          }

          ImGui::EndCombo();
        }
        ImGui::EndDisabled();
      }

      if (ShowSection("Ambient Occlusion"))
      {
        bool ssaoEnabled = pps->GetSSAOEnabledVal();
        if (ImGui::Checkbox("SSAO##1", &ssaoEnabled))
        {
          pps->SetSSAOEnabledVal(ssaoEnabled);
        }
        ImGui::BeginDisabled(!ssaoEnabled);

        float ssaoRadius = pps->GetSSAORadiusVal();
        if (ImGui::DragFloat("Radius", &ssaoRadius, 0.001f, 0.0f, 1.0f))
        {
          pps->SetSSAORadiusVal(ssaoRadius);
        }

        float ssaoSpread = pps->GetSSAOSpreadVal();
        if (ImGui::DragFloat("Spread", &ssaoSpread, 0.001f, 0.0f, 1.0f))
        {
          pps->SetSSAOSpreadVal(ssaoSpread);
        }

        float ssaoBias = pps->GetSSAOBiasVal();
        if (ImGui::DragFloat("Bias", &ssaoBias, 0.001f, 0.0f, 1.0f))
        {
          pps->SetSSAOBiasVal(ssaoBias);
        }

        float ssaoStrength = pps->GetSSAOStrengthVal();
        if (ImGui::DragFloat("Strength", &ssaoStrength, 0.01f, 0.0f, 4.0f))
        {
          pps->SetSSAOStrengthVal(ssaoStrength);
        }
        UI::AddTooltipToLastItem("How much of the occlusion map the lighting takes.\n"
                                 "0: none, 1: the map as it is, 2 and up: darker.");

        CustomDataView::ShowVariant(&pps->ParamSSAOKernelSize(), nullptr);

        bool ssaoHalfRes = pps->GetSSAOHalfResolutionVal();
        if (ImGui::Checkbox("Half Resolution##ssao", &ssaoHalfRes))
        {
          pps->SetSSAOHalfResolutionVal(ssaoHalfRes);
        }

        ImGui::EndDisabled();
      }

      if (ShowSection("Screen Space Reflections"))
      {
        bool ssrEnabled = pps->GetSSREnabledVal();
        if (ImGui::Checkbox("SSR##1", &ssrEnabled))
        {
          pps->SetSSREnabledVal(ssrEnabled);
        }
        ImGui::BeginDisabled(!ssrEnabled);

        // The one control that changes how much the pass costs, so it sits next to the switch. Full
        // resolution keeps a mirror sharp and is what a desktop GPU can afford; half resolution traces and
        // resolves at a quarter of the pixels and is what makes the pass usable on a phone.
        static const char* ssrQualityItems[] = {"Low", "Mid", "High"};
        int ssrQuality = glm::clamp(pps->GetSSRQualityVal(), 0, 2);
        if (ImGui::Combo("Quality##ssr", &ssrQuality, ssrQualityItems, IM_ARRAYSIZE(ssrQualityItems)))
        {
          pps->SetSSRQualityVal(ssrQuality);
        }

        // Everything below tunes the look; the switch and the quality above decide the cost.
        ImGui::Separator();

        float ssrIntensity = pps->GetSSRIntensityVal();
        if (ImGui::DragFloat("Intensity", &ssrIntensity, 0.01f, 0.0f, 1.0f))
        {
          pps->SetSSRIntensityVal(ssrIntensity);
        }

        float ssrMaxDistance = pps->GetSSRMaxDistanceVal();
        if (ImGui::DragFloat("Max Distance", &ssrMaxDistance, 0.1f, 0.1f, 500.0f))
        {
          pps->SetSSRMaxDistanceVal(ssrMaxDistance);
        }

        float ssrThickness = pps->GetSSRThicknessVal();
        if (ImGui::DragFloat("Thickness", &ssrThickness, 0.01f, 0.01f, 5.0f))
        {
          pps->SetSSRThicknessVal(ssrThickness);
        }

        // The fragment shader is compiled with a loop bound from {8, 16, 32, 64}, so the setting is one
        // of those four. A dropdown keeps the two in step: a free value would be honoured by the march
        // but the loop could only be bounded by the next variant above it.
        static const char* ssrStepCountNames[] = {"8", "16", "32", "64"};
        static const int ssrStepCountValues[]  = {8, 16, 32, 64};

        int ssrStepCount = pps->GetSSRStepCountVal();
        int ssrStepIndex = 0;
        int ssrStepDelta = ssrStepCount > ssrStepCountValues[0] ? ssrStepCount - ssrStepCountValues[0]
                                                                : ssrStepCountValues[0] - ssrStepCount;
        for (int i = 1; i < IM_ARRAYSIZE(ssrStepCountValues); ++i)
        {
          const int delta = ssrStepCount > ssrStepCountValues[i] ? ssrStepCount - ssrStepCountValues[i]
                                                                 : ssrStepCountValues[i] - ssrStepCount;
          if (delta < ssrStepDelta)
          {
            ssrStepDelta = delta;
            ssrStepIndex = i;
          }
        }

        if (ImGui::Combo("Steps", &ssrStepIndex, ssrStepCountNames, IM_ARRAYSIZE(ssrStepCountNames)))
        {
          pps->SetSSRStepCountVal(ssrStepCountValues[ssrStepIndex]);
        }

        float ssrRoughnessCutoff = pps->GetSSRRoughnessCutoffVal();
        if (ImGui::DragFloat("Roughness Cutoff", &ssrRoughnessCutoff, 0.01f, 0.0f, 1.0f))
        {
          pps->SetSSRRoughnessCutoffVal(ssrRoughnessCutoff);
        }

        // The three fades the composite applies. Each one is where a reflection stop being trustworthy, so
        // they trade reflection area for the artifacts at the edges of that area.
        float ssrEdgeFade = pps->GetSSREdgeFadeVal();
        if (ImGui::DragFloat("Edge Fade", &ssrEdgeFade, 0.005f, 0.0f, 0.5f))
        {
          pps->SetSSREdgeFadeVal(ssrEdgeFade);
        }

        float ssrScreenFadeStart = pps->GetSSRScreenFadeStartVal();
        if (ImGui::DragFloat("Screen Fade Start", &ssrScreenFadeStart, 0.01f, 0.0f, 0.95f))
        {
          pps->SetSSRScreenFadeStartVal(ssrScreenFadeStart);
        }

        float ssrRangeFadeStart = pps->GetSSRRangeFadeStartVal();
        if (ImGui::DragFloat("Range Fade Start", &ssrRangeFadeStart, 0.01f, 0.0f, 0.95f))
        {
          pps->SetSSRRangeFadeStartVal(ssrRangeFadeStart);
        }

        // How far the sampled lobe is bent towards the mirror direction: a high bias is quieter, a low one
        // keeps the blur a rough surface needs.
        //
        // The two response bounds a scene still carries are no longer shown: the accumulation is driven by
        // how many samples a pixel holds now, not by a fixed share of the history, and a control that does
        // nothing is worse than one that is not there. The parameters stay in the settings so existing
        // scenes keep loading and the pass keeps accepting them.
        // How the reflection trades a still frame against a moving one: the history response is the length of
        // the accumulation window, the hold is how long a pixel the ray no longer answers keeps its reflection,
        // and the blur is how much of the roughness blur the mip gather carries instead of the sampled rays.
        float ssrHistoryResponse = pps->GetSSRHistoryResponseVal();
        if (ImGui::SliderFloat("History Response", &ssrHistoryResponse, 0.5f, 0.99f, "%.2f"))
        {
          pps->SetSSRHistoryResponseVal(ssrHistoryResponse);
        }

        float ssrHistoryHold = pps->GetSSRHistoryHoldVal();
        if (ImGui::SliderFloat("History Hold", &ssrHistoryHold, 0.0f, 0.98f, "%.2f"))
        {
          pps->SetSSRHistoryHoldVal(ssrHistoryHold);
        }

        float ssrLobeWidth = pps->GetSSRLobeWidthVal();
        if (ImGui::SliderFloat("Lobe Width", &ssrLobeWidth, 0.5f, 4.0f, "%.2f"))
        {
          pps->SetSSRLobeWidthVal(ssrLobeWidth);
        }

        float ssrReflectionBlur = pps->GetSSRReflectionBlurVal();
        if (ImGui::SliderFloat("Reflection Blur", &ssrReflectionBlur, 0.0f, 1.0f, "%.2f"))
        {
          pps->SetSSRReflectionBlurVal(ssrReflectionBlur);
        }

        float ssrBrdfBias = pps->GetSSRBRDFBiasVal();
        if (ImGui::DragFloat("BRDF Bias", &ssrBrdfBias, 0.01f, 0.0f, 1.0f))
        {
          pps->SetSSRBRDFBiasVal(ssrBrdfBias);
        }

        bool ssrDebugView = pps->GetSSRDebugViewVal();
        if (ImGui::Checkbox("Debug View##ssr", &ssrDebugView))
        {
          pps->SetSSRDebugViewVal(ssrDebugView);
        }

        if (ssrDebugView)
        {
          // Each mode isolates one stage of the pass: an artifact that looks the same in the composite can
          // be told apart here instead of guessed at. The index is the mode the shader switches on, so this
          // list and the SSR_DEBUG_* defines in ssrFrag.shader have to stay aligned and equally long.
          static const char* ssrDebugModes[] = {"Reflection",
                                               "Confidence",
                                               "Mip Level",
                                               "Scene Depth",
                                               "Hit UV",
                                               "Ray Length",
                                               "Hit Error",
                                               "March Cost",
                                               "Sample"};

          int ssrDebugMode = pps->GetSSRDebugViewModeVal();
          ImGui::SameLine();
          if (ImGui::Combo("##ssrDebugMode", &ssrDebugMode, ssrDebugModes, IM_ARRAYSIZE(ssrDebugModes)))
          {
            pps->SetSSRDebugViewModeVal(ssrDebugMode);
          }
        }

        ImGui::EndDisabled();
      }

      if (ShowSection("Anti Aliasing"))
      {
        bool fxaaEnabled = pps->GetFXAAEnabledVal();
        if (ImGui::Checkbox("FXAA##1", &fxaaEnabled))
        {
          pps->SetFXAAEnabledVal(fxaaEnabled);
        }
      }

      if (ShowSection("Lightmap"))
      {
        // Its own ID scope: the parameter widgets take the parameter name as their label, and the
        // lightmap "Intensity" collided with the SSR one in this window.
        ImGui::PushID("Lightmap");
        ShowLightmapSection();
        ImGui::PopID();
      }

        ImGui::EndChild();
      }

      ImGui::End();
    }

    void WorldSettingsWindow::ShowLightmapSection()
    {
      EditorScenePtr scene = GetApp()->GetCurrentScene();
      if (scene == nullptr || scene->m_lightmapSettings == nullptr)
      {
        ImGui::TextDisabled("No scene.");
        return;
      }

      // The scene's own bake settings, saved with the scene. What each entity got from the last bake
      // stays on its LightmapComponent.
      LightmapSettingsPtr settings = scene->m_lightmapSettings;
      LightmapBaker& baker         = GetApp()->m_lightmapBaker;
      const bool baking            = baker.IsBaking();

      // An empty BakeFile means Lightmaps/<scene>.lmp. Once the scene has a file, the field is filled with
      // that path, so it shows where the bake goes instead of an empty box.
      if (settings->GetBakeFileVal().empty() && !scene->GetFile().empty())
      {
        settings->SetBakeFileVal(settings->ResolveBakeFile(scene.get()));
      }

      ImGui::BeginDisabled(baking);
      CustomDataView::ShowVariant(&settings->ParamTexelsPerUnit(), nullptr);
      CustomDataView::ShowVariant(&settings->ParamAtlasSize(), nullptr);
      CustomDataView::ShowVariant(&settings->ParamMaxAtlases(), nullptr);
      CustomDataView::ShowVariant(&settings->ParamBakeSamples(), nullptr);
      CustomDataView::ShowVariant(&settings->ParamBakeBounces(), nullptr);
      CustomDataView::ShowVariant(&settings->ParamBakeDenoise(), nullptr);
      CustomDataView::ShowVariant(&settings->ParamBakeFile(), nullptr);
      UI::AddTooltipToLastItem("Relative to Resources. Empty writes Lightmaps/<scene>.lmp.");
      ImGui::EndDisabled();

      // Live: it scales the baked light every frame, so it stays editable during a bake too.
      CustomDataView::ShowVariant(&settings->ParamIntensity(), nullptr);

      ImGui::BeginDisabled(baking);
      CustomDataView::ShowVariant(&settings->ParamBakeOnGpu(), nullptr);
      ImGui::EndDisabled();

      // The same controls as the probe volume's bake: a bar while it runs, centred buttons around it.
      if (baking)
      {
        ImGui::ProgressBar(baker.GetProgress(), ImVec2(-1.0f, 0.0f), nullptr);
        ImGui::TextWrapped("%s", baker.GetStatus().c_str());

        if (UI::BeginCenteredTextButton("Cancel", "CancelLightmapBake"))
        {
          baker.RequestCancel();
        }
        UI::EndCenteredTextButton();
      }
      else
      {
        // Bake and Clear side by side, the pair centred in the section.
        const ImGuiStyle& style = ImGui::GetStyle();
        const float bakeWidth   = ImGui::CalcTextSize("Bake").x + style.FramePadding.x * 2.0f;
        const float clearWidth  = ImGui::CalcTextSize("Clear").x + style.FramePadding.x * 2.0f;
        const float pairWidth   = bakeWidth + style.ItemSpacing.x + clearWidth;
        const float available   = ImGui::GetContentRegionAvail().x;
        if (available > pairWidth)
        {
          ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (available - pairWidth) * 0.5f);
        }

        if (ImGui::Button("Bake##StartLightmapBake"))
        {
          baker.RequestBake(scene);
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear##ClearLightmapBake"))
        {
          ImGui::OpenPopup("Clear Lightmaps##lightmap");
        }
        UI::AddTooltipToLastItem("Unlinks every entity from its lightmap and deletes the bake file.");

        if (ImGui::BeginPopupModal("Clear Lightmaps##lightmap", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
          ImGui::TextUnformatted("Unlink every entity from its lightmap and delete the bake file?");
          if (ImGui::Button("OK##confirm"))
          {
            baker.ClearBake(scene);
            ImGui::CloseCurrentPopup();
          }
          ImGui::SameLine();
          if (ImGui::Button("Cancel##confirm"))
          {
            ImGui::CloseCurrentPopup();
          }
          ImGui::EndPopup();
        }

        ImGui::TextWrapped("%s", baker.GetStatus().c_str());
      }

      // The section is the last of the window; without the gap its last line sits on the bottom edge.
      ImGui::Dummy(ImVec2(0.0f, BottomPadding));
    }

  } // namespace Editor
} // namespace ToolKit
