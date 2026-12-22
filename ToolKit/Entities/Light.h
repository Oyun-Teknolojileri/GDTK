/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "Entity.h"
#include "GenericBuffers.h"
#include "RHI.h"
#include "UniformBuffer.h"

namespace ToolKit
{
  // LightCacheItem
  //////////////////////////////////////////

  struct TK_API LightCacheItem : CacheItem
  {
    struct CommonData
    {
      Vec3 color;                //!< Color of the light.
      float intensity;           //!< Intensity of the light.
      Vec3 position;             //!< World position for light.
      int castShadow;            //!< States if the light casts shadow or not.
      float shadowBias;          //!< Bias for shadow map generation.
      float bleedingReduction;   //!< Reduces shadow bleeding artifacts.
      int shadowMode;            //!< PointShadowMode the map was rendered with. Takes an alignment slot.
      float pad0;                //!< Padding for alignment.
      Vec2 shadowAtlasCoord;     //!< Start coordinates of the shadow map in the texture.
      float shadowAtlasResRatio; //!< Shadow resolution ratio (resolution / atlasSize).
      int shadowAtlasLayer;      //!< Shows which index the shadow texture is in.
    };
  };

  // Light
  //////////////////////////////////////////

  class TK_API Light : public Entity, public ICacheable
  {
   public:
    TKDeclareClass(Light, Entity);

    Light();
    virtual ~Light();

    void NativeConstruct() override;

    virtual void UpdateShadowCamera();
    virtual float AffectDistance();
    bool HasValidShadowSlot() const;

    /** Marks all shadow atlas slots as invalid (-1). */
    void InvalidateShadowAtlasSlot();

    /**
     * Returns  0 to 3 number that helps to sort lights by type. DirectionalLight: 0, PointLight: 1, SpotLight: 3.
     * Required for fast iterations. IsA still valid option to use but slower if it will be called 10k or more times.
     */
    enum LightType
    {
      Directional,
      Point,
      Spot
    };

    virtual LightType GetLightType() const = 0;

    /** True when the light changed since it was last packed for the GPU. The render path uses it to
     *  upload edited lights on their own, instead of waiting for a draw that happens to use them: a
     *  light that is edited while nothing it reaches is on screen would otherwise keep the old value
     *  in the GPU buffer until something draws with it. */
    virtual bool IsCacheItemDirty() const = 0;

    /**
     * Re-assigns the objects around the light to it, ignoring the movement threshold that keeps a
     * light that inches forward from walking the scene every frame. A spot light that turns covers
     * different objects without moving, so the callers that notice a turn use this instead.
     */
    void InvalidateAssignment();

   protected:
    void InvalidateSpatialCaches() override;

    void UpdateShadowCameraTransform();
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;
    XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;
    XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;

    /** Sets volume meshes boundary as local bounding box. */
    void UpdateLocalBoundingBox() override;

    /** Fills cache items common light data. */
    void UpdateCommonLightData(LightCacheItem::CommonData* data);

    /**
     * Marks the light's cached gpu data and the objects around it stale. Bound to every parameter that
     * changes what the light looks like rather than where it is: the cache item only reaches the gpu
     * buffer when something invalidates it, and the objects already assigned to the light keep the
     * value they were drawn with.
     */
    void ParameterEdited();

   public:
    TKDeclareParam(Vec3, Color);
    TKDeclareParam(float, Intensity);
    TKDeclareParam(bool, CastShadow);
    TKDeclareParam(float, ShadowBias);
    TKDeclareParam(float, BleedingReduction);

    Mat4 m_shadowMapCameraProjectionViewMatrix;
    CameraPtr m_shadowCamera = nullptr;
    MeshPtr m_volumeMesh     = nullptr;

    /** Shadow resolution assigned by the shadow atlas layout. Set by ShadowPass. */
    float m_shadowResolution = 0.0f;

    IntArray m_shadowAtlasLayers;  //!< Layer index in the shadow atlas for each cascade.
    Vec2Array m_shadowAtlasCoords; //!< Coordinates for each cascade in the corresponding layer.

    /** World position the neighbourhood was last invalidated at. A light that moves changes which
     *  objects it reaches, and their light assignment is cached with their render jobs, so the
     *  entities around the old and the new position have to be invalidated. */
    Vec3 m_lastInvalidationPosition = Vec3(TK_FLT_MAX);

    /** Radius the neighbourhood was last invalidated with, so a radius change invalidates even when
     *  the light itself did not move. */
    float m_lastInvalidationRadius = -1.0f;

    /** Guards the neighbourhood invalidation against re-entry through another light. */
    bool m_invalidatingNeighbours = false;

    /** Set by the parameter callbacks that change what the light looks like rather than where it is.
     *  Such an edit has to invalidate the objects around the light even though neither the position
     *  nor the radius moved, or a light edited while its objects were out of view keeps the old value
     *  in their cached assignment. */
    bool m_forceNeighbourInvalidation = false;
  };

  // DirectionalLightCacheItem
  //////////////////////////////////////////

  struct TK_API DirectionalLightCacheItem : LightCacheItem
  {
    struct Data : LightCacheItem::CommonData
    {
      Vec3 direction; //<! Direction for directional and spot lights.
      float sourceAngle; //!< Angular radius of the emitter, in radians. Widens the specular lobe.
    } data;

    void* GetData() override { return &data; }
  };

  // DirectionalShadowData
  //////////////////////////////////////////

  /**
   * What the lighting shader needs to look a surface up in the shadow maps of a directional light: everything about it
   * that is the same for all pixels. std140, mirrored by DirectionalShadowData in drawDataInc.shader.
   *
   * The maps of all cascades look along the same axes, so they differ in scale and offset alone. The shader takes a
   * world position to the map of the first cascade once, and from there to the one it needs.
   */
  struct DirectionalShadowData
  {
    struct Cascade
    {
      Vec4 scaleAndLayer;  //!< .xyz = scale from the first cascade to this one, .w = atlas layer.
      Vec4 offsetAndRange; //!< .xyz = offset after the scale, .w = 1 / (1 - bleeding reduction).
      Vec4 uvRect;         //!< .xy = lowest and .zw = highest uv to read: the slot of the map, half a texel in.
    };

    /** Rows that take a world position to the atlas uv (x, y) and the clip space depth (z) of the first cascade. */
    Vec4 worldToFirstCascade[3];
    Cascade cascades[RHIConstants::MaxCascadeCount];
  };

  // DirectionalLightBuffer
  //////////////////////////////////////////

  /**
   * This class holds the data of all active directional lights, and what the shader needs to read their shadow maps.
   * Require tobe updated once per frame. Its not a cache because it suppose to contain all active light data.
   */
  class TK_API DirectionalLightBuffer
  {
   public:
    DirectionalLightBuffer();
    virtual ~DirectionalLightBuffer();

    void Init();
    void Map(const LightRawPtrArray& lights);

   public:
    /** All data containing directional light properties. */
    UniformBuffer m_lightDataBuffer;

    /** A DirectionalShadowData for each light, in the same order. */
    UniformBuffer m_shadowDataBuffer;

   private:
    byte* m_lightData;
    int m_lightDataSize;

    std::array<DirectionalShadowData, RHIConstants::DirectionalLightCacheItemCount> m_shadowData = {};
  };

  // DirectionalLight
  //////////////////////////////////////////

  class TK_API DirectionalLight : public Light
  {
   public:
    TKDeclareClass(DirectionalLight, Light);

    DirectionalLight();
    virtual ~DirectionalLight();

    void NativeConstruct() override;
    void UpdateShadowFrustum(CameraPtr cameraView, ScenePtr scene);

    void UpdateShadowCamera() override;

    LightType GetLightType() const override { return LightType::Directional; }

    /**
     * The distances along the view axis between which a surface reads a cascade. With ShadowSettings::CascadeBlend on
     * a cascade starts inside the one in front of it, where the shader already mixes it in.
     */
    static Vec2 GetCascadeViewRange(int cascade);

    const DirectionalLightCacheItem& GetCacheItem() override;

    /** How the shader reads the maps as they were last fitted and placed in the atlas. All zero without a slot. */
    DirectionalShadowData GetShadowData() const;

    void InvalidateCacheItem() override;
    bool IsCacheItemDirty() const override;

   protected:
    XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;

   private:
    /** Adjust the light frustum such that, it covers entire view camera frustum. */
    void FitViewFrustumIntoLightFrustum(CameraPtr lightCamera,
                                        CameraPtr viewCamera,
                                        float near,
                                        float far,
                                        bool stableFit,
                                        int cascade);

   public:
    /** Angular radius of the emitter, in degrees. The sun is 0.265, which keeps its highlight physical. */
    TKDeclareParam(float, SourceAngle);

    /** Cascades are rendered with these cameras, due to stable fit, frustum can be larger than actual coverage. */
    CameraPtrArray m_cascadeShadowCameras;

    /**
     * Fitted radius of each cascade, held across frames. The stable fit keeps the value it has while the
     * frustum fits inside it, so the scale of the projection - and with it the world size of a shadow texel
     * - does not change while the camera moves inside the slack.
     */
    float m_cascadeShadowRadii[RHIConstants::MaxCascadeCount] = {0.0f};

    /** Scene is culled with these tightly fit cameras to create render jobs for shadow map generation. */
    CameraPtrArray m_cascadeCullCameras;

    /** Cascade camera projection matrices, what GetShadowData is worked out from. */
    Mat4Array m_shadowMapCascadeCameraProjectionViewMatrices;

   private:
    /** Gpu representation of the light. */
    DirectionalLightCacheItem m_lightCacheItem;
  };

  typedef std::shared_ptr<DirectionalLight> DirectionalLightPtr;

  // PointLightCacheItem
  //////////////////////////////////////////

  struct TK_API PointLightCacheItem : LightCacheItem
  {
    struct Data : LightCacheItem::CommonData
    {
      float radius;
      float sourceRadius; //!< Radius of the emitting sphere, in world units. Feeds the specular lobe width.
      float pad1, pad2;
    } data;

    void* GetData() override { return &data; }
  };

  // PointLightCache
  //////////////////////////////////////////

  class TK_API PointLightCache : public LRUCache<PointLightCacheItem, sizeof(PointLightCacheItem::Data)>
  {
   public:
    PointLightCache();
    virtual ~PointLightCache();

    void Init();
    bool Map();

   public:
    UniformBuffer m_gpuBuffer;
  };

  // PointLight
  //////////////////////////////////////////

  class TK_API PointLight : public Light
  {
   public:
    TKDeclareClass(PointLight, Light);

    PointLight();
    virtual ~PointLight();

    LightType GetLightType() const override { return LightType::Point; }

    void UpdateShadowCamera() override;
    float AffectDistance() override;

    const PointLightCacheItem& GetCacheItem() override;
    void InvalidateCacheItem() override;
    bool IsCacheItemDirty() const override;

   protected:
    XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;
    void UpdateLocalBoundingBox() override;

   public:
    TKDeclareParam(float, Radius);
    /** Radius of the emitting sphere, in world units. Zero keeps a point light and its sharp highlight. */
    TKDeclareParam(float, SourceRadius);

    /**
     * Renders this light's shadow as six cube faces even when the project asks for paraboloid maps.
     *
     * The project setting, ShadowSettings::PointShadowMode, is what every point light follows, so a
     * project can pick one layout for all of them. This is the per light exception: one light that
     * needs a sharper shadow - no rim, no projection stretch - asks for the cube on its own without
     * costing every other light in the scene the three extra atlas slots.
     *
     * It only raises the quality: in a project already set to Cube Map this adds nothing, and the
     * reverse (forcing paraboloid maps in a cube project) is deliberately not offered, so the project
     * setting stays the ceiling a game ships with.
     */
    TKDeclareParam(bool, ForceCubemapShadow);

    /** True when this light renders and samples its shadow as a cube map, project setting included. */
    bool IsCubemapShadow() const;

    /** World space Bounding volume, updated after call to UpdateShadowCamera(). */
    BoundingSphere m_boundingSphereCache;

   private:
    /** Gpu representation of the light. */
    PointLightCacheItem m_lightCacheItem;
  };

  typedef std::shared_ptr<PointLight> PointLightLightPtr;

  // SpotLightCacheItem
  //////////////////////////////////////////

  struct TK_API SpotLightCacheItem : LightCacheItem
  {
    struct Data : LightCacheItem::CommonData
    {
      Vec3 direction;
      float radius;

      float outerAngle; //!< Outer angle in degrees.
      float innerAngle; //!< Inner angle in degrees.
      float sourceRadius; //!< Radius of the emitting sphere, in world units. Feeds the specular lobe width.
      float pad1;

      Mat4 projectionViewMatrix;
    } data;

    void* GetData() override { return &data; }
  };

  // SpotLightCache
  //////////////////////////////////////////

  class TK_API SpotLightCache : public LRUCache<SpotLightCacheItem, sizeof(SpotLightCacheItem::Data)>
  {
   public:
    SpotLightCache();
    virtual ~SpotLightCache();

    void Init();
    bool Map();

   public:
    UniformBuffer m_gpuBuffer;
  };

  // SpotLight
  //////////////////////////////////////////

  class TK_API SpotLight : public Light
  {
   public:
    TKDeclareClass(SpotLight, Light);

    SpotLight();
    virtual ~SpotLight();

    void NativeConstruct() override;

    LightType GetLightType() const override { return LightType::Spot; }

    void UpdateShadowCamera() override;
    float AffectDistance() override;

    const SpotLightCacheItem& GetCacheItem() override;
    void InvalidateCacheItem() override;
    bool IsCacheItemDirty() const override;

   protected:
    XmlNode* SerializeImp(XmlDocument* doc, XmlNode* parent) const override;
    XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;

   public:
    TKDeclareParam(float, Radius);
    /** Radius of the emitting sphere, in world units. Zero keeps a point light and its sharp highlight. */
    TKDeclareParam(float, SourceRadius);
    TKDeclareParam(float, OuterAngle); //!< Outer angle in degrees.
    TKDeclareParam(float, InnerAngle); //!< Inner angle in degrees.

    /** Spot frustum, updated after call to UpdateShadowCamera(). */
    Frustum m_frustumCache;

    /**
     * Stores world space bounding box that encapsulates the spot frustum.
     * Used to cull against camera frustum.  Frustum vs Frustum would yield more prices results thus more
     * culled lights.
     */
    BoundingBox m_boundingBoxCache;

   private:
    /** Gpu representation of the light. */
    SpotLightCacheItem m_lightCacheItem;

    /** Orientation the objects around the light were last assigned with. A spot light reaches objects
     *  by direction, so turning it covers different ones while the light itself stands still, and the
     *  assignment walk is only entered on a change that this has to report. */
    Quaternion m_lastAssignmentOrientation = Quaternion(1.0f, 0.0f, 0.0f, 0.0f);
  };

  typedef std::shared_ptr<SpotLight> SpotLightPtr;

} // namespace ToolKit
