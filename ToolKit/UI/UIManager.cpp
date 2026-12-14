/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "UIManager.h"

#include "Canvas.h"
#include "Dpad.h"
#include "Events.h"
#include "MathUtil.h"
#include "Scene.h"
#include "ToolKit.h"

#include "DebugNew.h"

namespace ToolKit
{

  UILayer::UILayer() { m_id = GetObjectRegistry()->GenerateId(); }

  UILayer::UILayer(const String& file) : UILayer() { m_scene = GetSceneManager()->Create<Scene>(file); }

  UILayer::UILayer(ScenePtr scene) : UILayer()
  {
    m_scene = scene;
    m_scene->Load();
  }

  UILayer::~UILayer()
  {
    // While a layer is registered the viewport's layer array holds the last reference, so nothing
    // is keyed by this id by the time the destructor runs.
    if (ObjectRegistry* registry = GetObjectRegistry())
    {
      registry->ReleaseId(m_id);
    }
  }

  void UILayer::Init() {}

  void UILayer::Uninit() {}

  void UILayer::Update(float deltaTime) {}

  void UILayer::ResizeUI(const Vec2& size)
  {
    // Sanity checks.
    if (m_scene == nullptr)
    {
      return;
    }

    // Apply sizing only when the resolution has changed.
    if (VecAllEqual<Vec2>(m_size, size))
    {
      return;
    }

    m_size                    = size;

    const EntityPtrArray& arr = m_scene->GetEntities();
    for (EntityPtr ntt : arr)
    {
      if (Canvas* canvasPanel = ntt->As<Canvas>())
      {
        // Resize only root canvases.
        if (canvasPanel->m_node->m_parent == nullptr)
        {
          canvasPanel->ApplyRecursiveResizePolicy(m_size.x, m_size.y);
        }
      }
    }
  }

  bool UIManager::CheckMouseClick(Surface* surface, Event* e, Viewport* vp)
  {
    if (CheckMouseOver(surface, e, vp))
    {
      if (e->m_type == Event::EventType::Mouse)
      {
        MouseEvent* me = static_cast<MouseEvent*>(e);
        return me->m_action == EventAction::LeftClick;
      }
      else if (e->m_type == Event::EventType::Touch)
      {
        TouchEvent* te = static_cast<TouchEvent*>(e);
        return te->m_action == EventAction::Touch;
      }
    }
    return false;
  }

  bool UIManager::CheckMouseOver(Surface* surface, Event* e, Viewport* vp)
  {
    if (e->m_type == Event::EventType::Mouse || e->m_type == Event::EventType::Touch)

    {
      BoundingBox box = surface->GetBoundingBox(true);

      // The part of a surface its parent clips away is not drawn, so it does not take the mouse either.
      BoundingBox clipBox;
      if (surface->GetRenderClipBox(clipBox))
      {
        box.min.x = glm::max(box.min.x, clipBox.min.x);
        box.min.y = glm::max(box.min.y, clipBox.min.y);
        box.max.x = glm::min(box.max.x, clipBox.max.x);
        box.max.y = glm::min(box.max.y, clipBox.max.y);
        if (box.min.x >= box.max.x || box.min.y >= box.max.y)
        {
          return false;
        }
      }

      Ray ray = vp->RayFromMousePosition(); // Game viewport sets the mouse location at its update.

      float t = 0.0f;
      if (RayBoxIntersection(ray, box, t))
      {
        return true;
      }
    }
    return false;
  }

  CameraPtr UIManager::GetUICamera() { return m_uiCamera; }

  FontAtlasPtr UIManager::GetFontAtlas(const String& file, float pixelHeight)
  {
    const int pixels = glm::max(1, (int) std::round(pixelHeight));
    const String key = file + "|" + std::to_string(pixels);

    // Texts deserialized by a scene loading in the background ask for their atlas from a worker thread.
    LockGuard lock(m_fontAtlasMutex);

    auto cached = m_fontAtlases.find(key);
    if (cached != m_fontAtlases.end())
    {
      if (FontAtlasPtr atlas = cached->second.lock())
      {
        return atlas;
      }
    }

    // Drop the entries whose atlas is gone, so the map does not grow with every size ever used.
    for (auto entry = m_fontAtlases.begin(); entry != m_fontAtlases.end();)
    {
      entry = entry->second.expired() ? m_fontAtlases.erase(entry) : std::next(entry);
    }

    FontAtlasPtr atlas = MakeNewPtr<FontAtlas>();
    if (!atlas->Load(file, (float) pixels))
    {
      return nullptr;
    }

    m_fontAtlases[key] = atlas;
    return atlas;
  }

  void UIManager::SetUICamera(CameraPtr cam) { m_uiCamera = cam; }

  void UIManager::UpdateSurfaces(ViewportPtr vp, const UILayerPtr layer)
  {
    EventPool& events = Main::GetInstance()->m_eventPool;
    if (events.empty())
    {
      return;
    }

    for (Event* e : events)
    {
      if (e->m_type == Event::EventType::Mouse)
      {
        if (e->m_action == EventAction::LeftClick)
        {
          MouseEvent* me  = static_cast<MouseEvent*>(e);
          m_mouseReleased = me->m_release;
        }
      }
      else if (e->m_type == Event::EventType::Touch)
      {
        if (e->m_action == EventAction::Touch)
        {
          TouchEvent* te  = static_cast<TouchEvent*>(e);
          m_mouseReleased = te->m_release;
        }
      }
    }

    const EntityPtrArray& entities = layer->m_scene->GetEntities();
    for (EntityPtr ntt : entities)
    {
      // Process events.
      for (Event* e : events)
      {
        if (!ntt->IsA<Surface>())
        {
          continue;
        }
        Surface* surface        = ntt->As<Surface>();
        bool mouseOverPrev      = surface->m_mouseOver;

        surface->m_mouseOver    = CheckMouseOver(surface, e, vp.get());
        surface->m_mouseClicked = CheckMouseClick(surface, e, vp.get());

        if (ntt->IsA<Button>())
        {
          Button* button        = ntt->As<Button>();
          MaterialPtr hoverMat  = button->GetHoverMaterialVal();
          MaterialPtr normalMat = button->GetButtonMaterialVal();

          button->SetMaterialVal(surface->m_mouseOver && hoverMat ? hoverMat : normalMat);
        }
        else if (ntt->IsA<Dpad>())
        {
          Dpad* dpad = ntt->As<Dpad>();
          if (m_mouseReleased)
          {
            dpad->Stop();
          }
          else
          {
            dpad->Start();
          }

          dpad->UpdateDpad(vp->TransformScreenToViewportSpace(vp->GetLastMousePosScreenSpace()));
        }

        if (surface->m_mouseOver && surface->m_onMouseOver)
        {
          surface->m_onMouseOver(e, ntt);
        }

        if (surface->m_mouseClicked && surface->m_onMouseClick)
        {
          surface->m_onMouseClick(e, ntt);
        }

        if (!mouseOverPrev && surface->m_mouseOver && surface->m_onMouseEnter)
        {
          surface->m_onMouseEnter(e, ntt);
        }

        if (mouseOverPrev && !surface->m_mouseOver && surface->m_onMouseExit)
        {
          surface->m_onMouseExit(e, ntt);
        }
      }
    }
  }

  UIManager::UIManager()
  {
    m_uiCamera = MakeNewPtr<Camera>();
    m_uiCamera->SetLens(-100.0f, 100.0f, -100.0f, 100.0f, 0.5f, 1000.0f);
    m_uiCamera->SetOrthographicScaleVal(1.0f);
  }

  UIManager::~UIManager() { ClearViewportsToUpdateLayers(); }

  void UIManager::Update(float deltaTime)
  {
    for (ViewportPtr viewport : m_viewportsToUpdateLayers)
    {
      GetUIManager()->UpdateLayers(deltaTime, viewport);
    }
  }

  void UIManager::RegisterViewport(ViewportPtr viewport) { m_viewportsToUpdateLayers.push_back(viewport); }

  void UIManager::UnRegisterViewport(ViewportPtr viewport)
  {
    for (auto it = m_viewportsToUpdateLayers.begin(); it != m_viewportsToUpdateLayers.end(); ++it)
    {
      if (*it == viewport)
      {
        m_viewportsToUpdateLayers.erase(it);
        break;
      }
    }
  }

  void UIManager::RemoveViewportLayers(ObjectId viewportId) { m_viewportIdLayerArrayMap.erase(viewportId); }

  void UIManager::ClearViewportsToUpdateLayers() { m_viewportsToUpdateLayers.clear(); }

  void UIManager::UpdateLayers(float deltaTime, ViewportPtr viewport)
  {
    GetUIManager()->ResizeLayers(viewport);

    // Swap viewport camera with ui camera.
    ObjectId attachmentSwap = NullHandle;
    viewport->SwapCamera(m_uiCamera, attachmentSwap);

    // Update viewports with ui camera.
    for (auto& viewLayerArray : m_viewportIdLayerArrayMap)
    {
      if (viewLayerArray.first == viewport->m_viewportId)
      {
        for (const UILayerPtr& layer : viewLayerArray.second)
        {
          // Check potential events than updates.
          UpdateSurfaces(viewport, layer);
          layer->Update(deltaTime);
        }
      }
    }

    viewport->SwapCamera(m_uiCamera, attachmentSwap);
  }

  void UIManager::ResizeLayers(ViewportPtr viewport)
  {
    // Make sure camera covers the whole viewport.
    Vec2 vpSize = viewport->m_wndContentAreaSize;
    m_uiCamera->SetOrthographicScaleVal(1.0f);
    m_uiCamera->SetLens(vpSize.x * -0.5f, vpSize.x * 0.5f, vpSize.y * -0.5f, vpSize.y * 0.5f, -100.0f, 100.0f);

    // Adjust camera location to match lower left corners.
    m_uiCamera->m_node->SetTranslation(Vec3(vpSize.x * 0.5f, vpSize.y * 0.5f, 1.0f));

    // Update viewports with ui camera.
    for (auto& viewLayerArray : m_viewportIdLayerArrayMap)
    {
      if (viewLayerArray.first == viewport->m_viewportId)
      {
        for (UILayerPtr layer : viewLayerArray.second)
        {
          // Check potential events than updates.
          layer->ResizeUI(vpSize);
        }
      }
    }
  }

  void UIManager::GetLayers(ObjectId viewportId, UILayerPtrArray& layers)
  {
    auto res = m_viewportIdLayerArrayMap.find(viewportId);
    if (res != m_viewportIdLayerArrayMap.end())
    {
      layers = res->second;
    }
  }

  void UIManager::AddLayer(ObjectId viewportId, const UILayerPtr layer)
  {
    if (Exist(viewportId, layer->m_id) == -1)
    {
      m_viewportIdLayerArrayMap[viewportId].push_back(layer);
    }
  }

  UILayerPtr UIManager::RemoveLayer(ObjectId viewportId, ObjectId layerId)
  {
    UILayerPtr layer = nullptr;
    int indx         = Exist(viewportId, layerId);
    if (indx != -1)
    {
      UILayerPtrArray& layers = m_viewportIdLayerArrayMap[viewportId];
      layer                   = layers[indx];
      layers.erase(layers.begin() + indx);
    }

    return layer;
  }

  int UIManager::Exist(ObjectId viewportId, ObjectId layerId)
  {
    auto vlArray = m_viewportIdLayerArrayMap.find(viewportId);
    if (vlArray == m_viewportIdLayerArrayMap.end())
    {
      return -1;
    }

    UILayerPtrArray& layers = vlArray->second;
    for (size_t i = 0; i < layers.size(); i++)
    {
      if (layers[i]->m_id == layerId)
      {
        return (int) i;
      }
    }

    return -1;
  }

  void UIManager::DestroyLayers()
  {
    for (auto vpLayerArray : m_viewportIdLayerArrayMap)
    {
      for (UILayerPtr layer : vpLayerArray.second)
      {
        layer->Uninit();
        layer->m_scene->UnInit();
      }
    }

    m_viewportIdLayerArrayMap.clear();
  }

} // namespace ToolKit
