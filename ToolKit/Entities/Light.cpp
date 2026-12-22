/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "Light.h"

#include "AABBOverrideComponent.h"
#include "Camera.h"
#include "Component.h"
#include "DirectionComponent.h"
#include "EngineSettings.h"
#include "Material.h"
#include "MathUtil.h"
#include "Mesh.h"
#include "Pass.h"
#include "RenderSystem.h"
#include "Renderer.h"
#include "Scene.h"
#include "Shader.h"
#include "Stats.h"
#include "ToolKit.h"

#include <DebugNew.h>

namespace ToolKit
{

  // Light
  //////////////////////////////////////////

  TKDefineAbstractClass(Light, Entity);

  Light::Light()
  {
    m_shadowCamera      = MakeNewPtr<Camera>();

    float minShadowClip = GetEngineSettings().m_graphics->m_shadows->GetShadowMinDistanceVal();
    m_shadowCamera->SetNearClipVal(minShadowClip);
    m_shadowCamera->SetOrthographicScaleVal(1.0f);
  }

  Light::~Light() {}

  void Light::NativeConstruct() { Super::NativeConstruct(); }

  void Light::ParameterConstructor()
  {
    Super::ParameterConstructor();

    Color_Define(Vec3(1.0f), "Light", 0, true, true, Animatable({true}));
    Intensity_Define(1.0f, "Light", 90, true, true, Animatable({false, true, 0.0f, 100000.0f, 0.1f}));
    CastShadow_Define(false, "Light", 90, true, true, Animatable({true}));
    ShadowBias_Define(0.2f, "Light", 90, true, true, {false, true, 0.0f, 10.0f, 0.01f});
    BleedingReduction_Define(0.1f, "Light", 90, true, true, {false, true, 0.0f, 1.0f, 0.001f});
  }

  void Light::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    // A light edit invalidates the objects around it, not just its own cache entry. Their render job
    // keeps the light list it was assigned, and the light's place in the GPU light buffer is only
    // refreshed when a draw asks for it, so a light that changed while its objects were out of view
    // would otherwise keep the old value the next time they are drawn.
    const auto onLightEdited = [this](Value&, Value&) -> void { ParameterEdited(); };

    ParamColor().m_onValueChangedFn.push_back(onLightEdited);
    ParamIntensity().m_onValueChangedFn.push_back(onLightEdited);
    ParamCastShadow().m_onValueChangedFn.push_back(onLightEdited);
    ParamShadowBias().m_onValueChangedFn.push_back(onLightEdited);
    ParamBleedingReduction().m_onValueChangedFn.push_back(onLightEdited);
  }

  void Light::ParameterEdited()
  {
    InvalidateCacheItem();
    m_forceNeighbourInvalidation = true;
    InvalidateSpatialCaches();
  }

  void Light::UpdateShadowCamera() { m_shadowMapCameraProjectionViewMatrix = m_shadowCamera->GetProjectViewMatrix(); }

  float Light::AffectDistance() { return 1000.0f; }

  bool Light::HasValidShadowSlot() const
  {
    for (int shadowAtlasLayer : m_shadowAtlasLayers)
    {
      if (shadowAtlasLayer >= 0)
      {
        return true;
      }
    }
    return false;
  }

  void Light::InvalidateShadowAtlasSlot()
  {
    for (size_t i = 0; i < m_shadowAtlasLayers.size(); i++)
    {
      m_shadowAtlasLayers[i] = -1;
      m_shadowAtlasCoords[i] = Vec2(-1.0f);
    }
    m_shadowResolution = 0.0f;
  }

  void Light::InvalidateSpatialCaches()
  {
    Super::InvalidateSpatialCaches();
    InvalidateCacheItem();

    // A light that moves changes which objects it reaches. An object's light assignment is cached
    // with its render job, so the objects around the light have to be invalidated with it, at the
    // position it is now and at the one it left, or an object it walked away from keeps the light
    // and an object it walked up to never receives it.
    //
    // A directional light reaches everything from any position, so there is nothing positional to
    // invalidate and the walk is skipped. So is a re-entry through another light, which would
    // otherwise ping pong between two lights that sit close together.
    const LightType type = GetLightType();
    if (type == LightType::Directional || m_invalidatingNeighbours || m_node == nullptr)
    {
      return;
    }

    ScenePtr scene = m_scene.lock();
    if (scene == nullptr)
    {
      return;
    }

    float radius = 0.0f;
    if (type == LightType::Point)
    {
      radius = static_cast<PointLight*>(this)->GetRadiusVal();
    }
    else
    {
      radius = static_cast<SpotLight*>(this)->GetRadiusVal();
    }

    if (radius <= 0.0f)
    {
      return;
    }

    m_invalidatingNeighbours = true;

    const Vec3 now = m_node->GetTranslation(TransformationSpace::TS_WORLD);

    // A light that inches forward does not change which objects it reaches, and the walk below is
    // the expensive part of a moving light. The step is relative to the radius so it scales with
    // the light, and a radius change invalidates on its own even when the light stayed put.
    constexpr float kInvalidationStep = 0.05f;
    const bool radiusChanged          = m_lastInvalidationRadius != radius;
    const bool forced                 = m_forceNeighbourInvalidation;
    m_forceNeighbourInvalidation      = false;
    if (!forced && m_lastInvalidationPosition != Vec3(TK_FLT_MAX) && !radiusChanged)
    {
      const float moved = glm::distance(now, m_lastInvalidationPosition);
      if (moved < radius * kInvalidationStep)
      {
        m_invalidatingNeighbours = false;
        return;
      }
    }

    // The tree query is a box, which covers about 1.7 times the volume of the sphere the light
    // actually reaches, and the objects near the corners were invalidated for nothing.
    BoundingBox query(now - Vec3(radius), now + Vec3(radius));
    BoundingSphere nowSphere;
    nowSphere.pos    = now;
    nowSphere.radius = radius;
    const bool hasPrevious = m_lastInvalidationPosition != Vec3(TK_FLT_MAX);

    // The previous sphere is built with the previous radius, not the current one. Shrinking a light is
    // the case that needs it: the objects it just lost sit outside the new sphere, so with the new
    // radius they are never visited, they keep the light in their cached assignment, and nothing else
    // would ever correct them because they do not move.
    const float previousRadius = m_lastInvalidationRadius > 0.0f ? m_lastInvalidationRadius : radius;
    BoundingSphere previousSphere;
    previousSphere.pos    = m_lastInvalidationPosition;
    previousSphere.radius = previousRadius;
    if (hasPrevious)
    {
      query = BoundingBox::Union(query,
                                 BoundingBox(m_lastInvalidationPosition - Vec3(previousRadius),
                                             m_lastInvalidationPosition + Vec3(previousRadius)));
    }

    EntityRawPtrArray touched = scene->m_aabbTree.VolumeQuery(query, false);
    for (Entity* ntt : touched)
    {
      if (ntt == this || ntt->As<Light>() != nullptr)
      {
        continue;
      }

      // An object has to be refreshed when it is in reach now, and also when it was in reach before
      // this move: the light walked away from it and its light list still has to lose it.
      const BoundingBox& box = ntt->GetBoundingBox(true);
      if (!SphereBoxIntersection(nowSphere, box) &&
          !(hasPrevious && SphereBoxIntersection(previousSphere, box)))
      {
        continue;
      }

      ntt->InvalidateLightAssignment();
    }

    m_lastInvalidationPosition = now;
    m_lastInvalidationRadius   = radius;
    m_invalidatingNeighbours   = false;
  }

  void Light::InvalidateAssignment()
  {
    // The walk below skips itself when the light did not move far enough, which is exactly the case a
    // turn is: the light stands still while its cone covers different objects.
    m_forceNeighbourInvalidation = true;
    InvalidateSpatialCaches();
  }

  void Light::UpdateShadowCameraTransform()
  {
    Mat4 lightTs = m_node->GetTransform();
    m_shadowCamera->m_node->SetTransform(lightTs);
  }

  XmlNode* Light::SerializeImp(XmlDocument* doc, XmlNode* parent) const
  {
    XmlNode* root = Super::SerializeImp(doc, parent);
    XmlNode* node = CreateXmlNode(doc, StaticClass()->Name, root);

    return node;
  }

  XmlNode* Light::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
  {
    ClearComponents(); // Read from file.
    XmlNode* nttNode = Super::DeSerializeImp(info, parent);
    return nttNode->first_node(StaticClass()->Name.c_str());
  }

  void Light::UpdateLocalBoundingBox()
  {
    if (m_volumeMesh != nullptr)
    {
      m_localBoundingBoxCache = m_volumeMesh->m_boundingBox;
    }
    else
    {
      m_localBoundingBoxCache = infinitesimalBox;
    }
  }

  void Light::UpdateCommonLightData(LightCacheItem::CommonData* data)
  {
    data->color               = GetColorVal();
    data->intensity           = GetIntensityVal();
    data->position            = m_node->GetTranslation(TransformationSpace::TS_WORLD);
    data->castShadow          = GetCastShadowVal() && HasValidShadowSlot();
    data->shadowBias          = GetShadowBiasVal() * RHIConstants::ShadowBiasMultiplier;
    data->bleedingReduction   = GetBleedingReductionVal();

    // Only a point light has a choice of shadow map layout; the shader reads the field from a point
    // light's data only, and PointLight::GetCacheItem overwrites it with the resolved mode.
    data->shadowMode          = (int) PointShadowMode::DualParaboloid;
    data->pad0                = 0.0f;

    float atlasSize           = (float) GetEngineSettings().m_graphics->m_shadows->GetShadowAtlasResolution();
    data->shadowAtlasResRatio = m_shadowResolution / atlasSize;
    data->shadowAtlasLayer    = m_shadowAtlasLayers[0];
    data->shadowAtlasCoord    = m_shadowAtlasCoords[0];
  }

  // DirectionalLightBuffer
  //////////////////////////////////////////

  DirectionalLightBuffer::DirectionalLightBuffer()
  {
    m_lightDataSize = RHIConstants::DirectionalLightCacheItemCount * sizeof(DirectionalLightCacheItem::Data);
    m_lightData     = new byte[m_lightDataSize];
    memset(m_lightData, 0, m_lightDataSize);
  }

  DirectionalLightBuffer::~DirectionalLightBuffer() { SafeDelArray(m_lightData); }

  void DirectionalLightBuffer::Init()
  {
    m_lightDataBuffer.Init(m_lightDataSize);
    m_lightDataBuffer.m_slot = ReservedUniformBufferSlots::DirectionalLightBuffer;

    m_shadowDataBuffer.Init(sizeof(m_shadowData));
    m_shadowDataBuffer.m_slot = ReservedUniformBufferSlots::DirectionalShadowBuffer;
  }

  void DirectionalLightBuffer::Map(const LightRawPtrArray& lights)
  {
    int lightCount = (int) lights.size();
    for (int i = 0; i < lightCount; i++)
    {
      DirectionalLight* dl                  = static_cast<DirectionalLight*>(lights[i]);
      const DirectionalLightCacheItem& item = dl->GetCacheItem();
      memcpy(m_lightData + (i * sizeof(DirectionalLightCacheItem::Data)),
             &item.data,
             sizeof(DirectionalLightCacheItem::Data));

      m_shadowData[i] = dl->GetShadowData();
    }

    m_lightDataBuffer.Map(m_lightData, m_lightDataSize);
    m_shadowDataBuffer.Map(m_shadowData.data(), sizeof(m_shadowData));

    Stats::AddStat(FrameStatType::DirectionalLightUpdate, 2); // Includes the shadow data.
  }

  // DirectionalLight
  //////////////////////////////////////////

  TKDefineClass(DirectionalLight, Light);

  DirectionalLight::DirectionalLight()
  {
    m_shadowCamera->SetOrthographicVal(true);
    for (int i = 0; i < RHIConstants::MaxCascadeCount; i++)
    {
      CameraPtr cam = MakeNewPtr<Camera>();
      cam->SetOrthographicVal(true);
      cam->SetOrthographicScaleVal(1.0f);
      cam->InvalidateSpatialCaches();
      m_cascadeShadowCameras.push_back(cam);

      m_cascadeCullCameras.push_back(Cast<Camera>(cam->Copy()));

      m_shadowAtlasLayers.push_back(-1);
      m_shadowAtlasCoords.push_back(Vec2(-1.0f));
    }

    m_shadowMapCascadeCameraProjectionViewMatrices.resize(RHIConstants::MaxCascadeCount);
  }

  DirectionalLight::~DirectionalLight()
  {
    m_cascadeShadowCameras.clear();
    m_shadowMapCascadeCameraProjectionViewMatrices.clear();
  }

  void DirectionalLight::ParameterConstructor()
  {
    Super::ParameterConstructor();

    // The sun subtends about half a degree, so 0.265 is its angular radius. The specular lobe widens by
    // this angle, which is what keeps a mirror like surface from carrying a highlight narrower than the
    // emitter that produces it.
    SourceAngle_Define(0.265f, "Light", 90, true, true, {false, true, 0.0f, 45.0f, 0.01f});
  }

  void DirectionalLight::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    // The emitter size is baked into the light's gpu data, so an edit has to reach the cache item the
    // buffer is filled from, exactly like a colour or an intensity change does.
    ParamSourceAngle().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { ParameterEdited(); });
  }

  void DirectionalLight::NativeConstruct()
  {
    Super::NativeConstruct();
    AddComponent<DirectionComponent>();
  }

  Vec2 DirectionalLight::GetCascadeViewRange(int cascade)
  {
    const ShadowSettingsPtr shadows  = GetEngineSettings().m_graphics->m_shadows;
    const Vec4 splits                = shadows->GetCascadeDistancesVal();

    // Prevents light leaking when view near is far away. Don't use shadowMinDistance here. It does
    // not provide float precision since the projection is orthogonal.
    constexpr float FirstCascadeNear = 0.001f;
    if (cascade == 0)
    {
      return Vec2(FirstCascadeNear, splits[0]);
    }

    const float start = splits[cascade - 1];
    if (!shadows->GetCascadeBlendVal())
    {
      return Vec2(start, splits[cascade]);
    }

    // With CascadeBlend the shader samples cascade i + 1 across the far end of cascade i (lighting.shader,
    // CascadeBlendBand: the last 15% of cascade i's depth span). Those fragments sit in front of cascade
    // i + 1's own slice, so a tight fit over [split_i, split_i+1] does not cover them and the blend reads
    // outside the map: a dark smear along the split. The stable fit hid it because its sphere has slack.
    // Each cascade therefore starts where the band that blends into it does.
    // Keep in sync with CascadeBlendBand in lighting.shader.
    constexpr float CascadeBlendBand = 0.15f;
    const float previousStart        = cascade > 1 ? splits[cascade - 2] : 0.0f; // The shader measures from 0.
    const float bandStart            = start - CascadeBlendBand * (start - previousStart);

    return Vec2(glm::max(FirstCascadeNear, bandStart), splits[cascade]);
  }

  void DirectionalLight::UpdateShadowFrustum(CameraPtr cameraView, ScenePtr scene)
  {
    ShadowSettingsPtr shadows  = GetEngineSettings().m_graphics->m_shadows;
    const int cascades         = shadows->GetCascadeCountVal();

    const float lastCameraNear = cameraView->Near();
    const float lastCameraFar  = cameraView->Far();

    for (int i = 0; i < cascades; i++)
    {
      const Vec2 range = GetCascadeViewRange(i);

      // Setting near far to cascade z boundaries for calculating tight cascade frustum.
      cameraView->SetNearClipVal(range.x);
      cameraView->SetFarClipVal(range.y);

      FitViewFrustumIntoLightFrustum(m_cascadeShadowCameras[i],
                                     cameraView,
                                     range.x,
                                     range.y,
                                     shadows->GetStableShadowMapVal(),
                                     i);
      FitViewFrustumIntoLightFrustum(m_cascadeCullCameras[i], cameraView, range.x, range.y, false, i);
    }

    // Setting back the original view distances.
    cameraView->SetNearClipVal(lastCameraNear);
    cameraView->SetFarClipVal(lastCameraFar);

    UpdateShadowCamera();
    InvalidateCacheItem();
  }

  void DirectionalLight::UpdateShadowCamera()
  {
    for (int i = 0; i < RHIConstants::MaxCascadeCount; i++)
    {
      m_shadowMapCascadeCameraProjectionViewMatrices[i] = m_cascadeShadowCameras[i]->GetProjectViewMatrix();
    }
  }

  const DirectionalLightCacheItem& DirectionalLight::GetCacheItem()
  {
    if (m_lightCacheItem.isValid)
    {
      return m_lightCacheItem;
    }

    m_lightCacheItem.id = GetIdVal();
    UpdateCommonLightData(&m_lightCacheItem.data);

    m_lightCacheItem.data.direction   = GetComponentFast<DirectionComponent>()->GetDirection();
    // GetSourceAngleVal() is already the emitter's angular radius, which is the width the specular lobe
    // widens by. Halving it here as well would put half of the sun in the shader for a full one.
    m_lightCacheItem.data.sourceAngle = glm::radians(GetSourceAngleVal());

    m_lightCacheItem.Validate();

    return m_lightCacheItem;
  }

  DirectionalShadowData DirectionalLight::GetShadowData() const
  {
    DirectionalShadowData data = {};
    if (!HasValidShadowSlot())
    {
      return data;
    }

    // Bleeding reduction cuts the Chebyshev tail, which is where a leak lives, but it also hardens and darkens the
    // penumbra. The blur kernel is fixed in texels, so it spreads over a larger world area in a wider cascade and mixes
    // more depths into the moments there; that is where the tail needs cutting, while the first cascade keeps the soft
    // edge the light was tuned for. So the unreduced range (1 - reduction) shrinks by (depth of the first cascade /
    // depth of this one) ^ exponent: a cascade four times deeper than the first turns 0.2 into about 0.43. An exponent
    // of 0 gives every cascade the light's own value, a larger one tightens the wider cascades harder.
    constexpr float bleedingReductionExponent = 0.25f;
    constexpr float minUnreducedRange         = 1e-4f;

    const ShadowSettingsPtr shadows           = GetEngineSettings().m_graphics->m_shadows;
    const int cascadeCount                    = shadows->GetCascadeCountVal();
    const float atlasSize                     = (float) shadows->GetShadowAtlasResolution();
    const float mapSize                       = m_shadowResolution / atlasSize;
    const float halfTexel                     = 0.5f / atlasSize;

    for (int i = 0; i < cascadeCount; i++)
    {
      // The rows of the projection. x and y go on from clip space to the slot of the map in the atlas.
      const Mat4 rows = glm::transpose(m_shadowMapCascadeCameraProjectionViewMatrices[i]);
      const Vec2 slot = m_shadowAtlasCoords[i] / atlasSize;
      Vec4 toMap[3]   = {rows[0], rows[1], rows[2]};
      for (int axis = 0; axis < 2; axis++)
      {
        toMap[axis]   *= 0.5f * mapSize;
        toMap[axis].w += 0.5f * mapSize + slot[axis];
      }

      if (i == 0)
      {
        std::copy(std::begin(toMap), std::end(toMap), data.worldToFirstCascade);
      }

      DirectionalShadowData::Cascade& cascade = data.cascades[i];
      for (int axis = 0; axis < 3; axis++)
      {
        const Vec4& first            = data.worldToFirstCascade[axis];
        const float scale            = glm::length(Vec3(toMap[axis])) / glm::length(Vec3(first));
        cascade.scaleAndLayer[axis]  = scale;
        cascade.offsetAndRange[axis] = toMap[axis].w - scale * first.w;
      }

      // The z scale of an orthographic projection is one over the depth it covers.
      const float depthRatio     = glm::clamp(cascade.scaleAndLayer.z, 0.0f, 1.0f);
      const float unreducedRange = (1.0f - GetBleedingReductionVal()) * glm::pow(depthRatio, bleedingReductionExponent);

      cascade.scaleAndLayer.w    = (float) m_shadowAtlasLayers[i];
      cascade.offsetAndRange.w   = 1.0f / glm::max(unreducedRange, minUnreducedRange);
      cascade.uvRect             = Vec4(slot + halfTexel, slot + mapSize - halfTexel);
    }

    return data;
  }

  void DirectionalLight::InvalidateCacheItem() { m_lightCacheItem.Invalidate(); }
  bool DirectionalLight::IsCacheItemDirty() const { return !m_lightCacheItem.isValid; }

  XmlNode* DirectionalLight::SerializeImp(XmlDocument* doc, XmlNode* parent) const
  {
    XmlNode* root = Super::SerializeImp(doc, parent);
    XmlNode* node = CreateXmlNode(doc, StaticClass()->Name, root);

    return node;
  }

  void DirectionalLight::FitViewFrustumIntoLightFrustum(CameraPtr lightCamera,
                                                        CameraPtr viewCamera,
                                                        float near,
                                                        float far,
                                                        bool stableFit,
                                                        int cascade)
  {
    // View camera has near far distances coming from i'th cascade boundaries.
    // Shadow camera is aligned with light direction, and positioned to the view camera frustum's center.
    // Now we can calculate a bounding box that tightly fits to the i'th cascade.
    Vec3Array frustum = viewCamera->ExtractFrustumCorner(); // World space frustum.

    Vec3 center       = ZERO;
    for (int i = 0; i < 8; i++)
    {
      center += frustum[i];
    }
    center /= 8.0f;

    if (stableFit)
    {
      // Derive the light camera from the light direction and a fixed world up instead of copying the
      // light node orientation. The node may carry roll, and any roll rotates the shadow map in world
      // space, which is the motion the stable fit exists to remove. Falling back to +X when the light
      // points straight up or down keeps the cross product out of its degenerate case.
      Vec3 forward = m_node->GetOrientation() * Vec3(0.0f, 0.0f, 1.0f);
      Vec3 upRef   = Vec3(0.0f, 1.0f, 0.0f);
      if (glm::abs(glm::dot(forward, upRef)) > 0.999f)
      {
        upRef = Vec3(1.0f, 0.0f, 0.0f);
      }

      Vec3 right = glm::normalize(glm::cross(upRef, forward));
      Vec3 up    = glm::cross(forward, right);
      lightCamera->m_node->SetOrientation(glm::quat_cast(Mat3(right, up, forward)));
    }
    else
    {
      lightCamera->m_node->SetOrientation(m_node->GetOrientation()); // shadow camera direction aligned with light.
    }
    lightCamera->m_node->SetTranslation(center);                   // shadow camera is at the frustum center.

    EngineSettings& settings = GetEngineSettings();

    // Calculate tight shadow volume, in light's view.
    BoundingBox tightShadowVolume;
    if (stableFit)
    {
      // Fit a sphere around the view frustum to prevent swimming when rotating the view camera.
      // Sphere fit will prevent size / center changes of the frustum, which will yield the same shadow map
      // after the camera is rotated.
      // Additional shadow map resolution will be wasted due to bounding box / bounding sphere difference.
      float radius = 0.0f;
      for (int i = 0; i < 8; i++)
      {
        radius = glm::max(radius, glm::distance(center, frustum[i]));
      }

      // Quantize the radius so that float noise in the centroid can not change the volume. The step has to
      // stay fine: the near cascade is only a few units wide, so a coarse step (half a unit) would spend a
      // double digit percentage of its extent on slack and blur the cascade the player looks at most.
      //
      // Crossing a step changes the world size of a shadow texel, and with it the scale of the projection,
      // so a radius that hovers on a step alternates between two scales and every shadow edge slides with
      // it. The value therefore keeps what it has and only takes a new quantized value when the fit needs
      // more room, or when it is clearly oversized; growing late would clip a shadow, so growth is prompt
      // and the dead band sits on the way down.
      constexpr float SHADOW_RADIUS_STEP   = 1.0f / 16.0f;
      constexpr float SHADOW_RADIUS_SHRINK = 0.9f;
      float& quantized                     = m_cascadeShadowRadii[cascade];

      const float snapped = glm::ceil(radius / SHADOW_RADIUS_STEP) * SHADOW_RADIUS_STEP;
      if (quantized <= 0.0f || radius > quantized || quantized > radius / SHADOW_RADIUS_SHRINK)
      {
        quantized = snapped;
      }

      radius                = glm::max(quantized, snapped);
      quantized             = radius;
      tightShadowVolume.min = Vec3(-radius);
      tightShadowVolume.max = Vec3(radius);
    }
    else
    {
      // Tight fit a bounding box to the view frustum in light space.
      Mat4 lightView = lightCamera->GetViewMatrix();
      for (int i = 0; i < 8; i++)
      {
        Vec4 vertex = lightView * Vec4(frustum[i], 1.0f); // Move the view camera frustum to light's view.
        tightShadowVolume.UpdateBoundary(vertex);         // Calculate its boundary.
      }

      // Pad X and Y so the filter footprint stays inside the map. Only this branch pads: the stable
      // branch already carries slack from the sphere, and padding it as well would spend resolution
      // twice for the same reason.
      const float mapSize   = glm::max(1.0f, float(m_shadowResolution));
      const float kernelPad = (mapSize + 9.0f) / mapSize;
      tightShadowVolume.min.x *= kernelPad;
      tightShadowVolume.max.x *= kernelPad;
      tightShadowVolume.min.y *= kernelPad;
      tightShadowVolume.max.y *= kernelPad;
    }

    // Now frustum is sitting at the origin in light's view. Since the light was placed at the frustum center,
    // half of the volume is behind the camera.

    // Push the tighShadowVolume just in front of the camera by pulling the camera backwards from the center
    // exactly max z units. If we not perform this, frustum center will be placed to origin, from 0 to max.z will stay
    // behind the camera.
    lightCamera->m_node->SetTranslation(center - lightCamera->Direction() * tightShadowVolume.max.z);

    // Set the lens such that it only captures everything inside the frustum.
    float tightFar = tightShadowVolume.max.z - tightShadowVolume.min.z;
    lightCamera->SetLens(tightShadowVolume.min.x,
                         tightShadowVolume.max.x,
                         tightShadowVolume.min.y,
                         tightShadowVolume.max.y,
                         0.0f,
                         tightFar);

    // Allow camera to only make texel size movements.
    // To do this, find the camera origin in projection space and calculate the offset that
    // puts the camera origin on to a texel, prevent sub pixel movements and shimmering in shadow map.
    float shadowMapRes                     = m_shadowResolution;
    Mat4 shadowMatrix                      = lightCamera->GetProjectViewMatrix();
    Vec4 shadowOrigin                      = Vec4(0.0f, 0.0f, 0.0f, 1.0f);
    shadowOrigin                           = shadowMatrix * shadowOrigin;
    shadowOrigin                           = shadowOrigin * shadowMapRes / 2.0f;

    Vec4 roundedOrigin                     = glm::round(shadowOrigin);
    Vec4 roundOffset                       = roundedOrigin - shadowOrigin;
    roundOffset                            = roundOffset * 2.0f / shadowMapRes;
    roundOffset.z                          = 0.0f;
    roundOffset.w                          = 0.0f;

    lightCamera->GetProjectionMatrix()[3] += roundOffset;
  }

  // PointLightCache
  //////////////////////////////////////////

  PointLightCache::PointLightCache()
      : LRUCache(RHIConstants::PointLightCacheItemCount * sizeof(PointLightCacheItem::Data))
  {
  }

  PointLightCache::~PointLightCache() {}

  void PointLightCache::Init()
  {
    m_gpuBuffer.Init(m_cacheSize);
    m_gpuBuffer.m_slot = ReservedUniformBufferSlots::PointLightCache;
  }

  bool PointLightCache::Map()
  {
    return LRUCache::Map([this](const void* data, uint64 size) { m_gpuBuffer.Map(data, size); });
  }

  // PointLight
  //////////////////////////////////////////

  TKDefineClass(PointLight, Light);

  PointLight::PointLight()
  {
    for (int i = 0; i < 6; i++)
    {
      m_shadowAtlasLayers.push_back(-1);
      m_shadowAtlasCoords.push_back(Vec2(-1.0f));
    }
  }

  PointLight::~PointLight() {}

  void PointLight::UpdateShadowCamera()
  {
    m_shadowCamera->SetLens(glm::half_pi<float>(), 1.0f, 0.01f, AffectDistance());

    Light::UpdateShadowCamera();

    UpdateShadowCameraTransform();

    m_boundingSphereCache = {m_node->GetTranslation(), GetRadiusVal()};
  }

  const PointLightCacheItem& PointLight::GetCacheItem()
  {
    if (m_lightCacheItem.isValid)
    {
      return m_lightCacheItem;
    }

    UpdateCommonLightData(&m_lightCacheItem.data);

    m_lightCacheItem.id                = GetIdVal();
    m_lightCacheItem.data.radius       = GetRadiusVal();
    m_lightCacheItem.data.sourceRadius = GetSourceRadiusVal();

    // The layout the shadow pass renders this light with, and therefore the sampler path the shading
    // shader has to take. Resolved here, so the render side and the sample side cannot disagree.
    m_lightCacheItem.data.shadowMode =
        GetEngineSettings().m_graphics->m_shadows->GetResolvedPointShadowMode(GetForceCubemapShadowVal());

    m_lightCacheItem.Validate();

    return m_lightCacheItem;
  }

  void PointLight::InvalidateCacheItem() { m_lightCacheItem.Invalidate(); };
  bool PointLight::IsCacheItemDirty() const { return !m_lightCacheItem.isValid; }

  float PointLight::AffectDistance() { return GetRadiusVal(); }

  XmlNode* PointLight::SerializeImp(XmlDocument* doc, XmlNode* parent) const
  {
    XmlNode* root = Super::SerializeImp(doc, parent);
    XmlNode* node = CreateXmlNode(doc, StaticClass()->Name, root);

    return node;
  }

  void PointLight::ParameterConstructor()
  {
    Super::ParameterConstructor();

    Radius_Define(3.0f, "Light", 90, true, true, {false, true, 0.1f, 100000.0f, 0.3f});
    SourceRadius_Define(0.0f, "Light", 90, true, true, {false, true, 0.0f, 1000.0f, 0.01f});

    // Off by default, so a light follows the project's PointShadowMode until someone asks otherwise.
    ForceCubemapShadow_Define(false, "Light", 90, true, true, Animatable({true}));
  }

  bool PointLight::IsCubemapShadow() const
  {
    return GetEngineSettings().m_graphics->m_shadows->PointShadowUsesCubemap(GetForceCubemapShadowVal());
  }

  void PointLight::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    ParamRadius().m_onValueChangedFn.push_back([this](Value& oldVal, Value& newVal) -> void
                                               { InvalidateSpatialCaches(); });

    // Radius decides which objects the light reaches, the emitter size only decides how wide its
    // highlight is, so this one goes through the edit path: the cache item has to be rebuilt before the
    // next draw reads it.
    ParamSourceRadius().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { ParameterEdited(); });

    // Switching the layout changes both what the shader samples and how many atlas slots the light
    // holds, so it takes the edit path: the cache item is rebuilt with the new shadowMode and the
    // shadow pass allocates a different sized run on the next frame.
    ParamForceCubemapShadow().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { ParameterEdited(); });
  }

  void PointLight::UpdateLocalBoundingBox()
  {
    float radius            = GetRadiusVal();
    m_localBoundingBoxCache = BoundingBox(Vec3(-radius), Vec3(radius));
  }

  // SpotLightCache
  //////////////////////////////////////////

  SpotLightCache::SpotLightCache() : LRUCache(RHIConstants::SpotLightCacheItemCount * sizeof(SpotLightCacheItem::Data))
  {
  }

  SpotLightCache::~SpotLightCache() {}

  void SpotLightCache::Init()
  {
    m_gpuBuffer.Init(m_cacheSize);
    m_gpuBuffer.m_slot = ReservedUniformBufferSlots::SpotLightCache;
  }

  bool SpotLightCache::Map()
  {
    return LRUCache::Map([this](const void* data, uint64 size) { m_gpuBuffer.Map(data, size); });
  }

  // SpotLight
  //////////////////////////////////////////

  TKDefineClass(SpotLight, Light);

  SpotLight::SpotLight()
  {
    m_shadowAtlasLayers.push_back(-1);
    m_shadowAtlasCoords.push_back(Vec2(-1.0f));
  }

  SpotLight::~SpotLight() {}

  void SpotLight::UpdateShadowCamera()
  {
    m_shadowCamera->SetLens(glm::radians(GetOuterAngleVal()), 1.0f, 0.01f, AffectDistance());

    UpdateShadowCameraTransform();

    Light::UpdateShadowCamera();

    // A turn moves the cone over different objects while the light itself stands still, so the objects
    // it now covers only get the light if their assignment is refreshed. Measured once a frame here and
    // not in the invalidation: that runs from inside the node's transform update, and asking the node
    // for its orientation from there forces the update to run again.
    const Quaternion orientation = m_node->GetOrientation(TransformationSpace::TS_WORLD);
    if (glm::abs(glm::dot(orientation, m_lastAssignmentOrientation)) < 0.9999f)
    {
      m_lastAssignmentOrientation = orientation;
      InvalidateAssignment();
    }

    // Calculate frustum.
    m_frustumCache           = ExtractFrustum(m_shadowMapCameraProjectionViewMatrix, false);

    // Calculate bounding box for the frustum.
    Vec3Array frustumCorners = m_shadowCamera->ExtractFrustumCorner();
    m_boundingBoxCache       = BoundingBox();
    for (int i = 0; i < 8; i++)
    {
      m_boundingBoxCache.UpdateBoundary(frustumCorners[i]);
    }
  }

  float SpotLight::AffectDistance() { return GetRadiusVal(); }

  const SpotLightCacheItem& SpotLight::GetCacheItem()
  {
    if (m_lightCacheItem.isValid)
    {
      return m_lightCacheItem;
    }

    UpdateCommonLightData(&m_lightCacheItem.data);

    m_lightCacheItem.id                        = GetIdVal();
    m_lightCacheItem.data.radius               = GetRadiusVal();
    m_lightCacheItem.data.outerAngle           = glm::cos(glm::radians(GetOuterAngleVal() * 0.5f));
    m_lightCacheItem.data.sourceRadius         = GetSourceRadiusVal();
    m_lightCacheItem.data.innerAngle           = glm::cos(glm::radians(GetInnerAngleVal() * 0.5f));
    m_lightCacheItem.data.direction            = GetComponentFast<DirectionComponent>()->GetDirection();
    m_lightCacheItem.data.projectionViewMatrix = m_shadowMapCameraProjectionViewMatrix;

    m_lightCacheItem.Validate();

    return m_lightCacheItem;
  }

  void SpotLight::InvalidateCacheItem() { m_lightCacheItem.Invalidate(); }
  bool SpotLight::IsCacheItemDirty() const { return !m_lightCacheItem.isValid; }

  XmlNode* SpotLight::SerializeImp(XmlDocument* doc, XmlNode* parent) const
  {
    XmlNode* root = Super::SerializeImp(doc, parent);
    XmlNode* node = CreateXmlNode(doc, StaticClass()->Name, root);
    return node;
  }

  XmlNode* SpotLight::DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent)
  {
    XmlNode* node = Super::DeSerializeImp(info, parent);
    MeshGenerator::GenerateConeMesh(m_volumeMesh, GetRadiusVal(), 32, GetOuterAngleVal());
    return node;
  }

  void SpotLight::NativeConstruct()
  {
    Super::NativeConstruct();

    AddComponent<DirectionComponent>();
    m_volumeMesh = MakeNewPtr<Mesh>();

    MeshGenerator::GenerateConeMesh(m_volumeMesh, GetRadiusVal(), 32, GetOuterAngleVal());
  }

  void SpotLight::ParameterConstructor()
  {
    Super::ParameterConstructor();

    Radius_Define(10.0f, "Light", 90, true, true, {false, true, 0.1f, 100000.0f, 0.5f});
    SourceRadius_Define(0.0f, "Light", 90, true, true, {false, true, 0.0f, 1000.0f, 0.01f});
    OuterAngle_Define(35.0f, "Light", 90, true, true, {false, true, 1.0f, 179.8f, 1.0f});
    InnerAngle_Define(30.0f, "Light", 90, true, true, {false, true, 0.5f, 179.8f, 1.0f});
  }

  void SpotLight::ParameterEventConstructor()
  {
    Super::ParameterEventConstructor();

    ParamSourceRadius().m_onValueChangedFn.push_back([this](Value&, Value&) -> void { ParameterEdited(); });

    ParamOuterAngle().m_onValueChangedFn.push_back(
        [this](Value& oldVal, Value& newVal) -> void
        {
          float outer = std::get<float>(newVal);
          float inner = GetInnerAngleVal();

          if (outer < 1.0f)
          {
            outer             = 1.0f;
            ParamOuterAngle() = outer;
          }

          // provide a minimal falloff by pushing inner.
          float falloff = outer * 0.95f;
          if (inner > falloff)
          {
            ParamInnerAngle() = falloff;
          }

          MeshGenerator::GenerateConeMesh(m_volumeMesh, GetRadiusVal(), 32, outer);
          InvalidateSpatialCaches();
        });

    ParamInnerAngle().m_onValueChangedFn.push_back(
        [this](Value& oldVal, Value& newVal) -> void
        {
          float outer   = GetOuterAngleVal();
          float inner   = std::get<float>(newVal);

          // provide a minimal falloff by pushing outer.
          float falloff = outer * 0.95f;
          if (inner > falloff)
          {
            ParamOuterAngle() = inner * 1.05f;
          }

          InvalidateSpatialCaches();
        });

    ParamRadius().m_onValueChangedFn.push_back(
        [this](Value& oldVal, Value& newVal) -> void
        {
          const float radius = std::get<float>(newVal);
          MeshGenerator::GenerateConeMesh(m_volumeMesh, radius, 32, GetOuterAngleVal());
          m_forceNeighbourInvalidation = true;
          InvalidateSpatialCaches();
        });
  }

} // namespace ToolKit
