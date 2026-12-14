/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "Camera.h"
#include "FontAtlas.h"
#include "Surface.h"
#include "Types.h"
#include "Viewport.h"

namespace ToolKit
{

  typedef std::shared_ptr<class UILayer> UILayerPtr;
  typedef std::vector<UILayerPtr> UILayerPtrArray;
  typedef std::vector<class UILayer*> UILayerRawPtrArray;

  class TK_API UILayer
  {
   public:
    /** Default constructor. */
    UILayer();

    /** Construct the layer from a file. */
    UILayer(const String& file);

    /** Construct the layer from a scene. */
    UILayer(ScenePtr scene);

    /** Empty destructor. */
    virtual ~UILayer();

    /**
     * Layer initializations should be performed in this function. This may
     * include resource initializations, Surface event callback assignments ...
     */
    virtual void Init();

    /** Resource uninitializations and event callback resets should be performed in this function. */
    virtual void Uninit();

    /** Update routine of the layer. Any logic related the ui can be performed here. */
    virtual void Update(float deltaTime);

    /**
     * Sets the root Canvases size to the approximately to given sizes. Provided
     * sizes may changes due to adaptive sizing nature of the canvas.
     */
    void ResizeUI(const Vec2& size);

   public:
    ScenePtr m_scene = nullptr; //!< Scene that contains ui objects.
    ObjectId m_id;              //!< Unique layer id trough the runtime.
    Vec2 m_size;                //!< Size of the root Canvases.
  };

  class TK_API UIManager
  {
   public:
    /** Default constructor. Initiates a UI Camera. */
    UIManager();

    /** Default destructor. */
    virtual ~UIManager();

    /** Updates viewport that are registered. */
    void Update(float deltaTime);

    /** Register a viewport to update layers. */
    void RegisterViewport(ViewportPtr viewport);

    /** Unregister a viewport to stop update layers. */
    void UnRegisterViewport(ViewportPtr viewport);

    /**
     * Drops the layer array registered for a viewport that is going away.
     *
     * ViewportBase calls this from its destructor before it releases its id, so a viewport that
     * later reuses the id does not inherit the layers of the one that is gone.
     */
    void RemoveViewportLayers(ObjectId viewportId);

    /** Clears viewports to that updates layers. */
    void ClearViewportsToUpdateLayers();

    /**
     * Updates all of the layers and activates Surface callbacks based on
     * events.
     * @param deltaTime is the time past since the previous frame.
     * @param viewport is the Viewport to update layers of.
     */
    void UpdateLayers(float deltaTime, ViewportPtr viewport);

    /**
     * Resizes all the layers of the Viewport, based on the Viewport's size.
     * Only applies if layer needs resizing.
     * @param Viewport is the Viewport whose layers will be resized.
     */
    void ResizeLayers(ViewportPtr viewport);

    /**
     * Returns associated layers of the given viewport.
     * @param viewportId is the id of the viewport that the associated UILayers
     * will be quired for.
     * @param layers is the return array.
     */
    void GetLayers(ObjectId viewportId, UILayerPtrArray& layers);

    /**
     * Add a new layer to m_viewportLayerMap array.
     * @param viewport to add the layer to.
     * @param layer to be inserted.
     */
    void AddLayer(ObjectId viewportId, const UILayerPtr layer);

    /**
     * Removes the given layer from the m_viewportLayerMap. This function does
     * not deal with life time of the removed layer.
     * @param viewportId to remove layer from.
     * @param layerId to be removed.
     * @return UILayer that removed from the map.
     */
    UILayerPtr RemoveLayer(ObjectId viewportId, ObjectId layerId);

    /**
     * Checks if there is a map record with Viewport that contains Layer.
     * @param viewportId The id of the Viewport to be looked for.
     * @param layer Layer object to be search in Layers array in the map.
     * @return If it exist, returns array index of the layer within
     * corresponding Layer array of viewportId. If its not exist returns -1;
     */
    int Exist(ObjectId viewportId, ObjectId layerId);

    /** Destroys all layers, layer scenes of all viewports. Memories of the layers are cleared.*/
    void DestroyLayers();

    /**
     * Returns the UI camera that is used to render and update the layers.
     * @return The camera to update and render the Layers with.
     */
    CameraPtr GetUICamera();

    /**
     * Sets the UI camera which will be used for updating & rendering layers
     * with. Deletes the existing ui camera and take the ownership of the new
     * camera.
     * @param cam is the camera to be set as the ui camera for the manager.
     */
    void SetUICamera(CameraPtr cam);

    /**
     * Returns the glyph atlas of a font at a pixel height, building it on the first request. Text entities of the
     * same font and size share one atlas. The manager does not keep an atlas alive: it is released with the last
     * Text that uses it, so changing a font size does not pile up textures.
     * @param file Full path of the font file.
     * @param pixelHeight Font height in pixels, rounded to a whole pixel for the lookup.
     * @return The atlas, or nullptr if the font could not be loaded.
     */
    FontAtlasPtr GetFontAtlas(const String& file, float pixelHeight);

   private:
    /**
     * Update each layer with corresponding viewport.
     * @param vp is the Viewport to check updates with.
     * @param layer is the Layer to check.
     */
    void UpdateSurfaces(ViewportPtr vp, const UILayerPtr layer);

    /**
     * Checks if there is a mouse click event on the given surface in given
     * viewport.
     * @param surface is the Surface to check actions with.
     * @param e is the MouseEvent.
     * @param vp is the Viewport that the layout belongs to.
     * @return true if mouse is clicked on the surface.
     */
    bool CheckMouseClick(Surface* surface, Event* e, Viewport* vp);

    /**
     * Checks if there is a mouse is over the surface.
     * @param surface is the Surface to check actions with.
     * @param e is the MouseEvent.
     * @param vp is the Viewport that the layout belongs to.
     * @return true if mouse is over the surface.
     */
    bool CheckMouseOver(Surface* surface, Event* e, Viewport* vp);

   public:
    /**
     * Hash map that holds ViewportId, UILayerRawPtrArray map. There can be
     * multiple layer on a single Viewport, for this reason an array of
     * layers are stored for each Viewport.
     */
    std::unordered_map<ObjectId, UILayerPtrArray> m_viewportIdLayerArrayMap;

   private:
    CameraPtr m_uiCamera = nullptr; //!< Camera to render the UI and update the layers with.
    bool m_mouseReleased = true;

    ViewportPtrArray m_viewportsToUpdateLayers; //!< UIManager only updates the layers in these viewports.

    /** Atlases by "file|pixel height". Weak, see GetFontAtlas. */
    std::unordered_map<String, FontAtlasWeakPtr> m_fontAtlases;

    /** Guards m_fontAtlases: a scene loading on a worker thread creates the atlases of its texts there. */
    Mutex m_fontAtlasMutex;
  };

} // namespace ToolKit
