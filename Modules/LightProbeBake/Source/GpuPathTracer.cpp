/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#include "GpuPathTracer.h"

#include <SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <DebugNew.h>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
#ifdef _WIN32
  #define TK_GPUBAKE_APIENTRY __stdcall
#else
  #define TK_GPUBAKE_APIENTRY
#endif

      // The GL values the tracer uses, spelled out so this file does not depend on a loader header.
      constexpr uint GlComputeShader             = 0x91B9;
      constexpr uint GlCompileStatus             = 0x8B81;
      constexpr uint GlLinkStatus                = 0x8B82;
      constexpr uint GlInfoLogLength             = 0x8B84;
      constexpr uint GlShaderStorageBuffer       = 0x90D2;
      constexpr uint GlStaticDraw                = 0x88E4;
      constexpr uint GlDynamicCopy               = 0x88EA;
      constexpr uint GlShaderStorageBarrierBit   = 0x00002000;
      constexpr uint GlBufferUpdateBarrierBit    = 0x00000200;
      constexpr uint GlRenderer                  = 0x1F01;
      constexpr uint GlVersion                   = 0x1F02;
      constexpr uint GlMaxShaderStorageBlockSize = 0x90DE;
      constexpr uint GlNoError                   = 0;
      constexpr uint GlTimeElapsed               = 0x88BF;
      constexpr uint GlQueryResult               = 0x8866;

      /**
       * Invocations per work group; the shader's local_size_x and the stack interleave. 32 matches
       * a warp, and on RDNA it makes the driver pick wave32, which divergent BVH traversal runs about
       * 25% faster than wave64 (measured on a Radeon 660M).
       */
      constexpr uint GroupSize                   = 32;

      /** Texels per dispatch the tracer starts with, before it has timed one. */
      constexpr size_t InitialChunk              = 16384;
      constexpr size_t MinChunk                  = 1024;
      constexpr size_t MaxChunk                  = 262144;

      /**
       * Wall time one dispatch should take. Windows resets a GPU whose command runs for two
       * seconds (TDR), and a desktop that stalls for that long is unusable anyway, so a dispatch
       * is kept far below it and the work is spread over many.
       */
      constexpr double TargetDispatchSeconds     = 0.1;

      /** Samples one invocation takes per dispatch. */
      constexpr int SamplesPerPass               = 4;

      /**
       * Most samples a probe dispatch may take. A refinement region is a few thousand probes, too few
       * to fill the GPU, so its dispatches would each be a fraction of a millisecond with a wait
       * behind every one; TraceProbes grows the samples per dispatch instead, up to this.
       */
      constexpr int MaxProbeSamplesPerPass       = 256;

      /** Scene buffer slots, the shader's binding points. */
      enum Binding : uint
      {
        NodeBinding     = 0,
        TriangleBinding = 1,
        NormalBinding   = 2,
        MaterialBinding = 3,
        LightBinding    = 4,
        SkyBinding      = 5,
        TexelBinding    = 6,
        AccumBinding    = 7,
        ShBinding       = 8,
        BindingCount    = 9
      };

      /** Floats a probe accumulates: nine spherical harmonic coefficients, three channels each. */
      constexpr uint ProbeShFloats = 27;

      /**
       * Compiled three times: VALIDITY_PASS 1 runs the inside-geometry test once per texel and seeds
       * the accumulator, VALIDITY_PASS 0 adds samples. Keeping the test out of the trace kernel keeps
       * the latter's register count, and with it the occupancy, down. PROBE_PASS 1 is the probe
       * bake's kernel: the item is a probe, the directions cover the whole sphere and the radiance is
       * projected onto spherical harmonics as it is traced, so only the coefficients come back.
       */
      const char* TraceShaderSource = R"(
layout(local_size_x = 32) in;

struct NodeData { vec4 leftMin; vec4 leftMax; vec4 rightMin; vec4 rightMax; };
struct MaterialData { vec4 albedo; vec4 emissive; };
struct LightData { vec4 position; vec4 direction; vec4 radiance; vec4 cone; };
struct TexelData { vec4 origin; vec4 normal; vec4 geoNormal; };

layout(std430, binding = 0) readonly buffer NodeBuffer { NodeData nodes[]; };
layout(std430, binding = 1) readonly buffer TriangleBuffer { vec4 triangles[]; };
layout(std430, binding = 2) readonly buffer NormalBuffer { vec4 normals[]; };
layout(std430, binding = 3) readonly buffer MaterialBuffer { MaterialData materials[]; };
layout(std430, binding = 4) readonly buffer LightBuffer { LightData lights[]; };
layout(std430, binding = 5) readonly buffer SkyBuffer { float hdri[]; };
layout(std430, binding = 6) readonly buffer TexelBuffer { TexelData texels[]; };
layout(std430, binding = 7) buffer AccumBuffer { vec4 accum[]; };
#if PROBE_PASS
layout(std430, binding = 8) buffer ShBuffer { float shAccum[]; };
#endif

uniform uint u_texelCount;
uniform uint u_sampleBase;
uniform uint u_sampleCount;
uniform int u_bounces;
uniform uint u_lightCount;
uniform uint u_materialCount;
uniform uint u_nodeCount;
uniform int u_validityRays;
uniform float u_backfaceThreshold;
uniform int u_skyMode;
uniform vec3 u_skyTop;
uniform vec3 u_skyMiddle;
uniform vec3 u_skyBottom;
uniform float u_skyExponent;
uniform ivec2 u_hdriSize;
uniform mat3 u_skyRotation;
uniform uint u_coefficientCount;

const float Pi = 3.14159265359;
const float ShadowEpsilon = 1e-3;
const float MaxRadiance = 1.0e5;
const float RayFar = 1.0e7;
const float ShadowRayShrink = 2.0 * ShadowEpsilon;
const int MaxPassThroughs = 16;
const int StackSize = 32;

// Traversal stack in shared memory, lane interleaved. A local array of this size spills to
// scratch memory on most GPUs, which was the bulk of the trace time.
shared uint s_stack[StackSize * 32];
#define STACK(i) s_stack[uint(i) * 32u + gl_LocalInvocationIndex]

uint g_rng;

uint Hash(uint v)
{
  uint state = v * 747796405u + 2891336453u;
  uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}

float NextFloat()
{
  g_rng = g_rng * 747796405u + 2891336453u;
  uint word = ((g_rng >> ((g_rng >> 28u) + 4u)) ^ g_rng) * 277803737u;
  word = (word >> 22u) ^ word;
  return float(word >> 8u) * (1.0 / 16777216.0);
}

vec3 SampleUniformSphere()
{
  float z = 1.0 - 2.0 * NextFloat();
  float r = sqrt(max(0.0, 1.0 - z * z));
  float phi = 6.28318530718 * NextFloat();
  return vec3(r * cos(phi), r * sin(phi), z);
}

vec3 SampleCosineHemisphere(vec3 normal)
{
  float u1 = NextFloat();
  float u2 = NextFloat();
  float r = sqrt(u1);
  float phi = 6.28318530718 * u2;
  vec3 tangent;
  if (abs(normal.z) < 0.999)
  {
    tangent = normalize(cross(vec3(0.0, 0.0, 1.0), normal));
  }
  else
  {
    tangent = normalize(cross(vec3(0.0, 1.0, 0.0), normal));
  }
  vec3 bitangent = cross(normal, tangent);
  vec3 direction = tangent * (r * cos(phi)) + bitangent * (r * sin(phi)) + normal * sqrt(max(0.0, 1.0 - u1));
  return normalize(direction);
}

float SafeInverse(float v)
{
  if (abs(v) > 1e-8)
  {
    return 1.0 / v;
  }
  return v < 0.0 ? -1e8 : 1e8;
}

bool Slab(vec3 bmin, vec3 bmax, vec3 origin, vec3 invDir, float tMax, out float tNear)
{
  vec3 t0 = (bmin - origin) * invDir;
  vec3 t1 = (bmax - origin) * invDir;
  vec3 tNear3 = min(t0, t1);
  vec3 tFar3 = max(t0, t1);
  tNear = max(max(tNear3.x, tNear3.y), max(tNear3.z, 0.0));
  float tFar = min(min(tFar3.x, tFar3.y), min(tFar3.z, tMax));
  return tFar >= tNear;
}

bool IntersectTriangle(uint slot, vec3 origin, vec3 direction, out float t, out float u, out float v)
{
  t = 0.0;
  u = 0.0;
  v = 0.0;
  vec3 p0 = triangles[slot * 3u].xyz;
  vec3 edge1 = triangles[slot * 3u + 1u].xyz;
  vec3 edge2 = triangles[slot * 3u + 2u].xyz;
  vec3 pvec = cross(direction, edge2);
  float det = dot(edge1, pvec);
  if (abs(det) < 1e-9)
  {
    return false;
  }
  float invDet = 1.0 / det;
  vec3 tvec = origin - p0;
  u = dot(tvec, pvec) * invDet;
  if (u < 0.0 || u > 1.0)
  {
    return false;
  }
  vec3 qvec = cross(tvec, edge1);
  v = dot(direction, qvec) * invDet;
  if (v < 0.0 || u + v > 1.0)
  {
    return false;
  }
  t = dot(edge2, qvec) * invDet;
  return t > 1e-5;
}

uint MaterialOf(uint slot)
{
  return min(floatBitsToUint(triangles[slot * 3u].w), u_materialCount - 1u);
}

bool PassesLight(uint material)
{
  return materials[material].albedo.w > 0.5;
}

// Every node carries the boxes of its two children; a child with a non zero count is a leaf whose
// triangles are the slots [first, first + count), otherwise `first` is the child's node index.
// Both children are tested at once and the nearer one is entered first, so the closest hit
// shrinks the ray early and the farther subtree is usually culled when it comes off the stack.

bool Intersect(vec3 origin, vec3 direction, float tMax, out float tHit, out uint slotHit, out float uHit, out float vHit)
{
  tHit = tMax;
  slotHit = 0u;
  uHit = 0.0;
  vHit = 0.0;
  if (u_nodeCount == 0u)
  {
    return false;
  }

  vec3 invDir = vec3(SafeInverse(direction.x), SafeInverse(direction.y), SafeInverse(direction.z));
  bool found = false;
  float best = tMax;
  int stackSize = 0;
  uint node = 0u;

  while (true)
  {
    NodeData data = nodes[node];
    float tLeft;
    float tRight;
    bool hitLeft = Slab(data.leftMin.xyz, data.leftMax.xyz, origin, invDir, best, tLeft);
    bool hitRight = Slab(data.rightMin.xyz, data.rightMax.xyz, origin, invDir, best, tRight);
    uint leftFirst = floatBitsToUint(data.leftMin.w);
    uint leftCount = floatBitsToUint(data.leftMax.w);
    uint rightFirst = floatBitsToUint(data.rightMin.w);
    uint rightCount = floatBitsToUint(data.rightMax.w);

    if (hitLeft && leftCount > 0u)
    {
      for (uint i = leftFirst; i < leftFirst + leftCount; ++i)
      {
        float t;
        float u;
        float v;
        if (IntersectTriangle(i, origin, direction, t, u, v) && t < best)
        {
          best = t;
          tHit = t;
          slotHit = i;
          uHit = u;
          vHit = v;
          found = true;
        }
      }
      hitLeft = false;
    }

    if (hitRight && rightCount > 0u)
    {
      for (uint i = rightFirst; i < rightFirst + rightCount; ++i)
      {
        float t;
        float u;
        float v;
        if (IntersectTriangle(i, origin, direction, t, u, v) && t < best)
        {
          best = t;
          tHit = t;
          slotHit = i;
          uHit = u;
          vHit = v;
          found = true;
        }
      }
      hitRight = false;
    }

    if (hitLeft && hitRight)
    {
      uint nearNode = leftFirst;
      uint farNode = rightFirst;
      if (tRight < tLeft)
      {
        nearNode = rightFirst;
        farNode = leftFirst;
      }
      if (stackSize < StackSize)
      {
        STACK(stackSize) = farNode;
        ++stackSize;
      }
      node = nearNode;
    }
    else if (hitLeft)
    {
      node = leftFirst;
    }
    else if (hitRight)
    {
      node = rightFirst;
    }
    else
    {
      if (stackSize == 0)
      {
        break;
      }
      --stackSize;
      node = STACK(stackSize);
    }
  }

  return found;
}

bool OccludedLeaf(uint first, uint count, vec3 origin, vec3 direction, float tMax)
{
  for (uint i = first; i < first + count; ++i)
  {
    float t;
    float u;
    float v;
    if (IntersectTriangle(i, origin, direction, t, u, v) && t < tMax)
    {
      uint material = floatBitsToUint(triangles[i * 3u].w);
      if (material < u_materialCount && PassesLight(material))
      {
        continue;
      }
      return true;
    }
  }
  return false;
}

bool Occluded(vec3 origin, vec3 direction, float tMax)
{
  if (u_nodeCount == 0u)
  {
    return false;
  }

  vec3 invDir = vec3(SafeInverse(direction.x), SafeInverse(direction.y), SafeInverse(direction.z));
  int stackSize = 0;
  uint node = 0u;

  while (true)
  {
    NodeData data = nodes[node];
    float tLeft;
    float tRight;
    bool hitLeft = Slab(data.leftMin.xyz, data.leftMax.xyz, origin, invDir, tMax, tLeft);
    bool hitRight = Slab(data.rightMin.xyz, data.rightMax.xyz, origin, invDir, tMax, tRight);
    uint leftFirst = floatBitsToUint(data.leftMin.w);
    uint leftCount = floatBitsToUint(data.leftMax.w);
    uint rightFirst = floatBitsToUint(data.rightMin.w);
    uint rightCount = floatBitsToUint(data.rightMax.w);

    if (hitLeft && leftCount > 0u)
    {
      if (OccludedLeaf(leftFirst, leftCount, origin, direction, tMax))
      {
        return true;
      }
      hitLeft = false;
    }

    if (hitRight && rightCount > 0u)
    {
      if (OccludedLeaf(rightFirst, rightCount, origin, direction, tMax))
      {
        return true;
      }
      hitRight = false;
    }

    if (hitLeft && hitRight)
    {
      if (stackSize < StackSize)
      {
        STACK(stackSize) = rightFirst;
        ++stackSize;
      }
      node = leftFirst;
    }
    else if (hitLeft)
    {
      node = leftFirst;
    }
    else if (hitRight)
    {
      node = rightFirst;
    }
    else
    {
      if (stackSize == 0)
      {
        break;
      }
      --stackSize;
      node = STACK(stackSize);
    }
  }

  return false;
}

vec3 HdriTexel(int x, int y)
{
  x = ((x % u_hdriSize.x) + u_hdriSize.x) % u_hdriSize.x;
  y = clamp(y, 0, u_hdriSize.y - 1);
  int base = (y * u_hdriSize.x + x) * 3;
  return vec3(hdri[base], hdri[base + 1], hdri[base + 2]);
}

vec3 SampleSky(vec3 direction)
{
  if (u_skyMode == 0)
  {
    return vec3(0.0);
  }

  vec3 dir = normalize(u_skyRotation * direction);
  if (u_skyMode == 2)
  {
    float u = atan(dir.z, dir.x) * 0.15915494 + 0.5;
    float v = asin(clamp(dir.y, -1.0, 1.0)) * 0.31830989 + 0.5;
    float x = u * float(u_hdriSize.x) - 0.5;
    float y = (1.0 - v) * float(u_hdriSize.y) - 0.5;
    int x0 = int(floor(x));
    int y0 = int(floor(y));
    float fx = x - float(x0);
    float fy = y - float(y0);
    vec3 bottomRow = mix(HdriTexel(x0, y0), HdriTexel(x0 + 1, y0), fx);
    vec3 topRow = mix(HdriTexel(x0, y0 + 1), HdriTexel(x0 + 1, y0 + 1), fx);
    return mix(bottomRow, topRow, fy);
  }

  float y = clamp(dir.y, -1.0, 1.0);
  if (y >= 0.0)
  {
    return mix(u_skyMiddle, u_skyTop, pow(y, u_skyExponent));
  }
  return mix(u_skyMiddle, u_skyBottom, pow(-y, u_skyExponent));
}

float DistanceAttenuation(float distanceSquared, float radius)
{
  float factor = clamp(distanceSquared / (radius * radius), 0.0, 1.0);
  float falloff = 1.0 - factor;
  return falloff * falloff;
}

float SpotAttenuation(float cosAngle, float cosInner, float cosOuter)
{
  float scale = 1.0 / max(cosInner - cosOuter, 1e-4);
  float offset = -cosOuter * scale;
  float atten = clamp(cosAngle * scale + offset, 0.0, 1.0);
  return atten * atten;
}

bool SampleLight(uint index, vec3 position, vec3 normal, out vec3 directionToLight, out float distance, out vec3 radiance)
{
  LightData light = lights[index];
  int kind = int(light.position.w);
  directionToLight = vec3(0.0);
  distance = 0.0;
  radiance = vec3(0.0);

  if (kind == 0)
  {
    directionToLight = -light.direction.xyz;
    distance = RayFar;
    radiance = light.radiance.rgb;
    return dot(normal, directionToLight) > 0.0;
  }

  float radius = light.direction.w;
  vec3 toLight = light.position.xyz - position;
  float distanceSquared = dot(toLight, toLight);
  if (radius <= 0.0 || distanceSquared >= radius * radius)
  {
    return false;
  }

  distance = sqrt(distanceSquared);
  directionToLight = toLight / max(distance, 1e-6);
  if (dot(normal, directionToLight) <= 0.0)
  {
    return false;
  }

  float attenuation = DistanceAttenuation(distanceSquared, radius);
  if (kind == 2)
  {
    float cosAngle = dot(-directionToLight, light.direction.xyz);
    attenuation *= SpotAttenuation(cosAngle, light.cone.x, light.cone.y);
  }

  if (attenuation <= 1e-6)
  {
    return false;
  }

  radiance = light.radiance.rgb * attenuation;
  return true;
}

vec3 TraceRadiance(vec3 origin, vec3 direction)
{
  vec3 radiance = vec3(0.0);
  vec3 throughput = vec3(1.0);
  vec3 rayOrigin = origin;
  vec3 rayDirection = normalize(direction);
  int passThroughs = 0;

  for (int bounce = 0; bounce <= u_bounces; ++bounce)
  {
    float t;
    uint slot;
    float u;
    float v;
    if (!Intersect(rayOrigin, rayDirection, RayFar, t, slot, u, v))
    {
      radiance += throughput * SampleSky(rayDirection);
      break;
    }

    uint material = MaterialOf(slot);
    vec3 albedo = materials[material].albedo.rgb;
    vec3 emissive = materials[material].emissive.rgb;
    vec3 position = rayOrigin + rayDirection * t;

    if (PassesLight(material))
    {
      radiance += throughput * emissive;
      if (++passThroughs > MaxPassThroughs)
      {
        break;
      }
      rayOrigin = position + rayDirection * ShadowEpsilon;
      --bounce;
      continue;
    }

    vec3 n0 = normals[slot * 3u].xyz;
    vec3 n1 = normals[slot * 3u + 1u].xyz;
    vec3 n2 = normals[slot * 3u + 2u].xyz;
    vec3 normal = n0 * (1.0 - u - v) + n1 * u + n2 * v;
    if (length(normal) < 1e-6)
    {
      normal = n0;
    }
    normal = normalize(normal);
    if (dot(normal, rayDirection) > 0.0)
    {
      normal = -normal;
    }

    radiance += throughput * emissive;

    for (uint l = 0u; l < u_lightCount; ++l)
    {
      vec3 directionToLight;
      float distance;
      vec3 lightRadiance;
      if (!SampleLight(l, position, normal, directionToLight, distance, lightRadiance))
      {
        continue;
      }

      float shadowTMax = min(distance - ShadowRayShrink, RayFar);
      if (shadowTMax > ShadowEpsilon && Occluded(position + normal * ShadowEpsilon, directionToLight, shadowTMax))
      {
        continue;
      }

      float cosTheta = max(dot(normal, directionToLight), 0.0);
      radiance += throughput * albedo * (cosTheta / Pi) * lightRadiance;
    }

    throughput *= albedo;
    rayOrigin = position + normal * ShadowEpsilon;
    rayDirection = SampleCosineHemisphere(normal);

    if (bounce >= 2)
    {
      float survival = clamp(max(max(throughput.x, throughput.y), throughput.z), 0.05, 0.95);
      if (NextFloat() > survival)
      {
        break;
      }
      throughput /= survival;
    }
  }

  if (any(isnan(radiance)) || any(isinf(radiance)))
  {
    return vec3(0.0);
  }

  float magnitude = max(max(radiance.x, radiance.y), radiance.z);
  if (magnitude > MaxRadiance)
  {
    radiance *= MaxRadiance / magnitude;
  }

  return max(radiance, vec3(0.0));
}

vec3 FaceNormal(uint slot)
{
  vec3 c = cross(triangles[slot * 3u + 1u].xyz, triangles[slot * 3u + 2u].xyz);
  vec3 n0 = normals[slot * 3u].xyz;
  float len = length(c);
  if (len <= 0.0)
  {
    return n0;
  }
  c /= len;
  vec3 sum = n0 + normals[slot * 3u + 1u].xyz + normals[slot * 3u + 2u].xyz;
  return dot(c, sum) < 0.0 ? -c : c;
}

void main()
{
  uint item = gl_GlobalInvocationID.x;
  if (item >= u_texelCount)
  {
    return;
  }

  TexelData texel = texels[item];
  vec3 origin = texel.origin.xyz;
  vec3 normal = texel.normal.xyz;
  vec3 geoNormal = texel.geoNormal.xyz;
  uint seed = floatBitsToUint(texel.normal.w);

#if VALIDITY_PASS
  float valid = 0.0;
  if (u_validityRays > 0 && texel.origin.w > 0.0)
  {
    g_rng = Hash(seed ^ 0x9E3779B9u);
    int backfaces = 0;
    for (int r = 0; r < u_validityRays; ++r)
    {
      vec3 direction = SampleCosineHemisphere(geoNormal);
      float t;
      uint slot;
      float u;
      float v;
      if (Intersect(origin, direction, texel.origin.w, t, slot, u, v))
      {
        if (!PassesLight(MaterialOf(slot)) && dot(FaceNormal(slot), direction) > 0.0)
        {
          ++backfaces;
        }
      }
    }

    if (float(backfaces) > u_backfaceThreshold * float(u_validityRays))
    {
      valid = -1.0;
    }
  }

  accum[item] = vec4(0.0, 0.0, 0.0, valid);
#elif PROBE_PASS
  // Same basis and order as ShBasis on the CPU; the band factors and the 4 pi / N are applied
  // after the readback.
  float sh[27];
  uint base = item * 27u;
  for (int c = 0; c < 27; ++c)
  {
    sh[c] = u_sampleBase == 0u ? 0.0 : shAccum[base + uint(c)];
  }

  for (uint s = 0u; s < u_sampleCount; ++s)
  {
    g_rng = Hash(seed ^ Hash(u_sampleBase + s + 1u));
    vec3 d = SampleUniformSphere();
    vec3 radiance = TraceRadiance(origin, d);

    float basis[9];
    basis[0] = 0.282095;
    basis[1] = 0.488603 * d.y;
    basis[2] = 0.488603 * d.z;
    basis[3] = 0.488603 * d.x;
    basis[4] = 1.092548 * d.x * d.y;
    basis[5] = 1.092548 * d.y * d.z;
    basis[6] = 0.315392 * (3.0 * d.z * d.z - 1.0);
    basis[7] = 1.092548 * d.x * d.z;
    basis[8] = 0.546274 * (d.x * d.x - d.y * d.y);

    for (uint c = 0u; c < u_coefficientCount; ++c)
    {
      sh[c * 3u + 0u] += radiance.x * basis[c];
      sh[c * 3u + 1u] += radiance.y * basis[c];
      sh[c * 3u + 2u] += radiance.z * basis[c];
    }
  }

  for (int c = 0; c < 27; ++c)
  {
    shAccum[base + uint(c)] = sh[c];
  }
#else
  vec4 previous = accum[item];
  if (previous.w < 0.0)
  {
    return;
  }

  vec3 sum = vec3(0.0);
  for (uint s = 0u; s < u_sampleCount; ++s)
  {
    g_rng = Hash(seed ^ Hash(u_sampleBase + s + 1u));
    vec3 direction = SampleCosineHemisphere(normal);
    float below = dot(direction, geoNormal);
    if (below < 0.0)
    {
      direction = normalize(direction - 2.0 * below * geoNormal);
    }
    sum += TraceRadiance(origin, direction);
  }

  accum[item] = vec4(previous.xyz + sum, 0.0);
#endif
}
)";

      float BitsToFloat(uint value)
      {
        float result = 0.0f;
        std::memcpy(&result, &value, sizeof(result));
        return result;
      }

      /** The SDL attributes the context creation changes, saved and restored around it. */
      const SDL_GLattr SavedAttributes[] = {SDL_GL_CONTEXT_PROFILE_MASK,
                                            SDL_GL_CONTEXT_MAJOR_VERSION,
                                            SDL_GL_CONTEXT_MINOR_VERSION,
                                            SDL_GL_CONTEXT_FLAGS,
                                            SDL_GL_SHARE_WITH_CURRENT_CONTEXT,
                                            SDL_GL_DOUBLEBUFFER,
                                            SDL_GL_DEPTH_SIZE,
                                            SDL_GL_STENCIL_SIZE,
                                            SDL_GL_FRAMEBUFFER_SRGB_CAPABLE};

      /** Coordinate of the box padded into a node without a second child; far beyond RayFar. */
      constexpr float EmptyBoxCoordinate = 3.0e30f;

      constexpr int RequiredMajor        = 4;
      constexpr int RequiredMinor        = 3;
    } // namespace

    ////////////////////////////////////////
    // GpuBakeContext
    ////////////////////////////////////////

    GpuBakeContext::GpuBakeContext() {}

    GpuBakeContext::~GpuBakeContext() { Destroy(); }

    bool GpuBakeContext::Create(String& error)
    {
      Destroy();

      if (SDL_WasInit(SDL_INIT_VIDEO) == 0)
      {
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0)
        {
          error = String("SDL video could not start: ") + SDL_GetError();
          return false;
        }
        m_ownsVideo = true;
      }

      SDL_Window* previousWindow      = SDL_GL_GetCurrentWindow();
      SDL_GLContext previousContext   = SDL_GL_GetCurrentContext();

      constexpr size_t attributeCount = sizeof(SavedAttributes) / sizeof(SavedAttributes[0]);
      int saved[attributeCount]       = {};
      for (size_t i = 0; i < attributeCount; ++i)
      {
        SDL_GL_GetAttribute(SavedAttributes[i], &saved[i]);
      }

      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, RequiredMajor);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, RequiredMinor);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
      SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
      SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 0);
      SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
      SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
      SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 0);

      SDL_Window* window    = SDL_CreateWindow("GpuBake", 0, 0, 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
      SDL_GLContext context = nullptr;
      if (window == nullptr)
      {
        error = String("Hidden bake window could not be created: ") + SDL_GetError();
      }
      else
      {
        context = SDL_GL_CreateContext(window);
        if (context == nullptr)
        {
          error = String("OpenGL 4.3 core context could not be created: ") + SDL_GetError();
          SDL_DestroyWindow(window);
          window = nullptr;
        }
      }

      for (size_t i = 0; i < attributeCount; ++i)
      {
        SDL_GL_SetAttribute(SavedAttributes[i], saved[i]);
      }

      if (previousContext != nullptr)
      {
        SDL_GL_MakeCurrent(previousWindow, previousContext);
      }

      if (context == nullptr)
      {
        if (m_ownsVideo)
        {
          SDL_QuitSubSystem(SDL_INIT_VIDEO);
          m_ownsVideo = false;
        }
        return false;
      }

      m_window  = window;
      m_context = context;
      return true;
    }

    bool GpuBakeContext::MakeCurrent()
    {
      if (m_context == nullptr)
      {
        return false;
      }

      return SDL_GL_MakeCurrent((SDL_Window*) m_window, (SDL_GLContext) m_context) == 0;
    }

    void GpuBakeContext::ReleaseCurrent()
    {
      if (m_context != nullptr && SDL_GL_GetCurrentContext() == (SDL_GLContext) m_context)
      {
        SDL_GL_MakeCurrent((SDL_Window*) m_window, nullptr);
      }
    }

    void GpuBakeContext::Destroy()
    {
      if (m_context != nullptr)
      {
        SDL_GLContext current = SDL_GL_GetCurrentContext();
        SDL_Window* window    = SDL_GL_GetCurrentWindow();
        SDL_GL_DeleteContext((SDL_GLContext) m_context);

        // Deleting a current context leaves the thread without one; put back the host's.
        if (current != nullptr && current != (SDL_GLContext) m_context)
        {
          SDL_GL_MakeCurrent(window, current);
        }
        m_context = nullptr;
      }

      if (m_window != nullptr)
      {
        SDL_DestroyWindow((SDL_Window*) m_window);
        m_window = nullptr;
      }

      if (m_ownsVideo)
      {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        m_ownsVideo = false;
      }
    }

    ////////////////////////////////////////
    // GpuPathTracer
    ////////////////////////////////////////

    struct GpuPathTracer::Impl
    {
      // Function table, loaded from the current context.
      typedef void(TK_GPUBAKE_APIENTRY* GetIntegervFn)(uint, int*);
      typedef void(TK_GPUBAKE_APIENTRY* GetInteger64vFn)(uint, int64*);
      typedef const ubyte*(TK_GPUBAKE_APIENTRY* GetStringFn)(uint);
      typedef uint(TK_GPUBAKE_APIENTRY* GetErrorFn)();
      typedef uint(TK_GPUBAKE_APIENTRY* CreateShaderFn)(uint);
      typedef void(TK_GPUBAKE_APIENTRY* ShaderSourceFn)(uint, int, const char* const*, const int*);
      typedef void(TK_GPUBAKE_APIENTRY* CompileShaderFn)(uint);
      typedef void(TK_GPUBAKE_APIENTRY* GetShaderivFn)(uint, uint, int*);
      typedef void(TK_GPUBAKE_APIENTRY* GetShaderInfoLogFn)(uint, int, int*, char*);
      typedef void(TK_GPUBAKE_APIENTRY* DeleteShaderFn)(uint);
      typedef uint(TK_GPUBAKE_APIENTRY* CreateProgramFn)();
      typedef void(TK_GPUBAKE_APIENTRY* AttachShaderFn)(uint, uint);
      typedef void(TK_GPUBAKE_APIENTRY* LinkProgramFn)(uint);
      typedef void(TK_GPUBAKE_APIENTRY* GetProgramivFn)(uint, uint, int*);
      typedef void(TK_GPUBAKE_APIENTRY* GetProgramInfoLogFn)(uint, int, int*, char*);
      typedef void(TK_GPUBAKE_APIENTRY* DeleteProgramFn)(uint);
      typedef void(TK_GPUBAKE_APIENTRY* UseProgramFn)(uint);
      typedef int(TK_GPUBAKE_APIENTRY* GetUniformLocationFn)(uint, const char*);
      typedef void(TK_GPUBAKE_APIENTRY* Uniform1uiFn)(int, uint);
      typedef void(TK_GPUBAKE_APIENTRY* Uniform1iFn)(int, int);
      typedef void(TK_GPUBAKE_APIENTRY* Uniform1fFn)(int, float);
      typedef void(TK_GPUBAKE_APIENTRY* Uniform2iFn)(int, int, int);
      typedef void(TK_GPUBAKE_APIENTRY* Uniform3fFn)(int, float, float, float);
      typedef void(TK_GPUBAKE_APIENTRY* UniformMatrix3fvFn)(int, int, ubyte, const float*);
      typedef void(TK_GPUBAKE_APIENTRY* GenBuffersFn)(int, uint*);
      typedef void(TK_GPUBAKE_APIENTRY* DeleteBuffersFn)(int, const uint*);
      typedef void(TK_GPUBAKE_APIENTRY* BindBufferFn)(uint, uint);
      typedef void(TK_GPUBAKE_APIENTRY* BufferDataFn)(uint, intptr_t, const void*, uint);
      typedef void(TK_GPUBAKE_APIENTRY* BufferSubDataFn)(uint, intptr_t, intptr_t, const void*);
      typedef void(TK_GPUBAKE_APIENTRY* GetBufferSubDataFn)(uint, intptr_t, intptr_t, void*);
      typedef void(TK_GPUBAKE_APIENTRY* BindBufferBaseFn)(uint, uint, uint);
      typedef void(TK_GPUBAKE_APIENTRY* DispatchComputeFn)(uint, uint, uint);
      typedef void(TK_GPUBAKE_APIENTRY* MemoryBarrierFn)(uint);
      typedef void(TK_GPUBAKE_APIENTRY* GenQueriesFn)(int, uint*);
      typedef void(TK_GPUBAKE_APIENTRY* DeleteQueriesFn)(int, const uint*);
      typedef void(TK_GPUBAKE_APIENTRY* BeginQueryFn)(uint, uint);
      typedef void(TK_GPUBAKE_APIENTRY* EndQueryFn)(uint);
      typedef void(TK_GPUBAKE_APIENTRY* GetQueryObjectui64vFn)(uint, uint, uint64*);

      GetIntegervFn getIntegerv                 = nullptr;
      GetInteger64vFn getInteger64v             = nullptr;
      GetStringFn getString                     = nullptr;
      GetErrorFn getError                       = nullptr;
      CreateShaderFn createShader               = nullptr;
      ShaderSourceFn shaderSource               = nullptr;
      CompileShaderFn compileShader             = nullptr;
      GetShaderivFn getShaderiv                 = nullptr;
      GetShaderInfoLogFn getShaderInfoLog       = nullptr;
      DeleteShaderFn deleteShader               = nullptr;
      CreateProgramFn createProgram             = nullptr;
      AttachShaderFn attachShader               = nullptr;
      LinkProgramFn linkProgram                 = nullptr;
      GetProgramivFn getProgramiv               = nullptr;
      GetProgramInfoLogFn getProgramInfoLog     = nullptr;
      DeleteProgramFn deleteProgram             = nullptr;
      UseProgramFn useProgram                   = nullptr;
      GetUniformLocationFn getUniformLocation   = nullptr;
      Uniform1uiFn uniform1ui                   = nullptr;
      Uniform1iFn uniform1i                     = nullptr;
      Uniform1fFn uniform1f                     = nullptr;
      Uniform2iFn uniform2i                     = nullptr;
      Uniform3fFn uniform3f                     = nullptr;
      UniformMatrix3fvFn uniformMatrix3fv       = nullptr;
      GenBuffersFn genBuffers                   = nullptr;
      DeleteBuffersFn deleteBuffers             = nullptr;
      BindBufferFn bindBuffer                   = nullptr;
      BufferDataFn bufferData                   = nullptr;
      BufferSubDataFn bufferSubData             = nullptr;
      GetBufferSubDataFn getBufferSubData       = nullptr;
      BindBufferBaseFn bindBufferBase           = nullptr;
      DispatchComputeFn dispatchCompute         = nullptr;
      MemoryBarrierFn memoryBarrier             = nullptr;
      GenQueriesFn genQueries                   = nullptr;
      DeleteQueriesFn deleteQueries             = nullptr;
      BeginQueryFn beginQuery                   = nullptr;
      EndQueryFn endQuery                       = nullptr;
      GetQueryObjectui64vFn getQueryObjectui64v = nullptr;

      uint program                              = 0;
      uint validityProgram                      = 0;
      uint probeProgram                         = 0;
      uint timerQuery                           = 0;
      uint buffers[BindingCount]                = {};
      size_t texelCapacity                      = 0;
      size_t probeCapacity                      = 0;
      int64 maxBlockSize                        = 0;

      // Scene state the uniforms carry.
      uint nodeCount                            = 0;
      uint materialCount                        = 0;
      uint lightCount                           = 0;
      int skyMode                               = 0;
      Vec3 skyTop                               = Vec3(0.0f);
      Vec3 skyMiddle                            = Vec3(0.0f);
      Vec3 skyBottom                            = Vec3(0.0f);
      float skyExponent                         = 1.0f;
      IVec2 hdriSize                            = IVec2(1);
      Mat3 skyRotation                          = Mat3(1.0f);

      template <typename T>
      bool Load(T& function, const char* name, String& error)
      {
        function = (T) SDL_GL_GetProcAddress(name);
        if (function == nullptr)
        {
          error = String("Missing GL function ") + name + ".";
          return false;
        }
        return true;
      }

      bool LoadAll(String& error)
      {
        return Load(getIntegerv, "glGetIntegerv", error) && Load(getInteger64v, "glGetInteger64v", error) &&
               Load(getString, "glGetString", error) && Load(getError, "glGetError", error) &&
               Load(createShader, "glCreateShader", error) && Load(shaderSource, "glShaderSource", error) &&
               Load(compileShader, "glCompileShader", error) && Load(getShaderiv, "glGetShaderiv", error) &&
               Load(getShaderInfoLog, "glGetShaderInfoLog", error) && Load(deleteShader, "glDeleteShader", error) &&
               Load(createProgram, "glCreateProgram", error) && Load(attachShader, "glAttachShader", error) &&
               Load(linkProgram, "glLinkProgram", error) && Load(getProgramiv, "glGetProgramiv", error) &&
               Load(getProgramInfoLog, "glGetProgramInfoLog", error) && Load(deleteProgram, "glDeleteProgram", error) &&
               Load(useProgram, "glUseProgram", error) && Load(getUniformLocation, "glGetUniformLocation", error) &&
               Load(uniform1ui, "glUniform1ui", error) && Load(uniform1i, "glUniform1i", error) &&
               Load(uniform1f, "glUniform1f", error) && Load(uniform2i, "glUniform2i", error) &&
               Load(uniform3f, "glUniform3f", error) && Load(uniformMatrix3fv, "glUniformMatrix3fv", error) &&
               Load(genBuffers, "glGenBuffers", error) && Load(deleteBuffers, "glDeleteBuffers", error) &&
               Load(bindBuffer, "glBindBuffer", error) && Load(bufferData, "glBufferData", error) &&
               Load(bufferSubData, "glBufferSubData", error) && Load(getBufferSubData, "glGetBufferSubData", error) &&
               Load(bindBufferBase, "glBindBufferBase", error) && Load(dispatchCompute, "glDispatchCompute", error) &&
               Load(memoryBarrier, "glMemoryBarrier", error) && Load(genQueries, "glGenQueries", error) &&
               Load(deleteQueries, "glDeleteQueries", error) && Load(beginQuery, "glBeginQuery", error) &&
               Load(endQuery, "glEndQuery", error) && Load(getQueryObjectui64v, "glGetQueryObjectui64v", error);
      }

      /** Fills buffer `binding` with `bytes`; an empty array still gets a few bytes, GL wants a store. */
      bool Fill(uint binding, const void* data, size_t bytes, String& error)
      {
        static const float zeros[16] = {};
        if (bytes == 0)
        {
          data  = zeros;
          bytes = sizeof(zeros);
        }

        if (maxBlockSize > 0 && (int64) bytes > maxBlockSize)
        {
          error = "Scene buffer of " + std::to_string(bytes >> 20) + " MB exceeds the device's " +
                  std::to_string(maxBlockSize >> 20) + " MB storage block limit.";
          return false;
        }

        bindBuffer(GlShaderStorageBuffer, buffers[binding]);
        bufferData(GlShaderStorageBuffer, (intptr_t) bytes, data, GlStaticDraw);
        return true;
      }

      /** Compiles the shader with `prologue` (version line and defines) in front of it. */
      bool BuildProgram(const char* prologue, uint& out, String& error)
      {
        const uint shader      = createShader(GlComputeShader);
        const char* sources[2] = {prologue, TraceShaderSource};
        shaderSource(shader, 2, sources, nullptr);
        compileShader(shader);

        int status = 0;
        getShaderiv(shader, GlCompileStatus, &status);
        if (status == 0)
        {
          int length = 0;
          getShaderiv(shader, GlInfoLogLength, &length);
          String log((size_t) glm::max(length, 1), '\0');
          getShaderInfoLog(shader, length, nullptr, &log[0]);
          error = "Bake compute shader failed to compile: " + log;
          deleteShader(shader);
          return false;
        }

        out = createProgram();
        attachShader(out, shader);
        linkProgram(out);
        deleteShader(shader);

        getProgramiv(out, GlLinkStatus, &status);
        if (status == 0)
        {
          int length = 0;
          getProgramiv(out, GlInfoLogLength, &length);
          String log((size_t) glm::max(length, 1), '\0');
          getProgramInfoLog(out, length, nullptr, &log[0]);
          error = "Bake compute shader failed to link: " + log;
          return false;
        }
        return true;
      }

      /** Binds `target` and sets the uniforms that stay fixed for a whole trace. */
      void UseWithSceneUniforms(uint target, const GpuTraceParams& params)
      {
        useProgram(target);
        const auto location = [&](const char* name) -> int { return getUniformLocation(target, name); };
        uniform1i(location("u_bounces"), glm::max(params.bounces, 0));
        uniform1ui(location("u_lightCount"), lightCount);
        uniform1ui(location("u_materialCount"), materialCount);
        uniform1ui(location("u_nodeCount"), nodeCount);
        uniform1i(location("u_validityRays"), glm::max(params.validityRays, 0));
        uniform1f(location("u_backfaceThreshold"), params.backfaceThreshold);
        uniform1i(location("u_skyMode"), skyMode);
        uniform3f(location("u_skyTop"), skyTop.x, skyTop.y, skyTop.z);
        uniform3f(location("u_skyMiddle"), skyMiddle.x, skyMiddle.y, skyMiddle.z);
        uniform3f(location("u_skyBottom"), skyBottom.x, skyBottom.y, skyBottom.z);
        uniform1f(location("u_skyExponent"), skyExponent);
        uniform2i(location("u_hdriSize"), hdriSize.x, hdriSize.y);
        uniformMatrix3fv(location("u_skyRotation"), 1, 0, &skyRotation[0][0]);
      }
    };

    GpuPathTracer::GpuPathTracer() {}

    GpuPathTracer::~GpuPathTracer() { Release(); }

    bool GpuPathTracer::Init(String& error)
    {
      Release();

      if (SDL_GL_GetCurrentContext() == nullptr)
      {
        error = "No OpenGL context is current.";
        return false;
      }

      m_impl   = std::make_unique<Impl>();
      Impl& gl = *m_impl;
      if (!gl.LoadAll(error))
      {
        m_impl = nullptr;
        return false;
      }

      int major           = 0;
      int minor           = 0;
      const char* version = (const char*) gl.getString(GlVersion);
      if (version == nullptr || std::sscanf(version, "%d.%d", &major, &minor) != 2 ||
          major * 10 + minor < RequiredMajor * 10 + RequiredMinor)
      {
        error  = String("OpenGL 4.3 is required, the context reports ") + (version ? version : "nothing") + ".";
        m_impl = nullptr;
        return false;
      }

      const char* renderer = (const char*) gl.getString(GlRenderer);
      m_deviceName         = renderer != nullptr ? renderer : "unknown device";
      gl.getInteger64v(GlMaxShaderStorageBlockSize, &gl.maxBlockSize);

      if (!gl.BuildProgram("#version 430\n#define VALIDITY_PASS 1\n#define PROBE_PASS 0\n", gl.validityProgram, error) ||
          !gl.BuildProgram("#version 430\n#define VALIDITY_PASS 0\n#define PROBE_PASS 0\n", gl.program, error) ||
          !gl.BuildProgram("#version 430\n#define VALIDITY_PASS 0\n#define PROBE_PASS 1\n", gl.probeProgram, error))
      {
        Release();
        return false;
      }

      gl.genBuffers(BindingCount, gl.buffers);
      gl.genQueries(1, &gl.timerQuery);
      if (gl.getError() != GlNoError)
      {
        error = "GL error while creating the bake tracer.";
        Release();
        return false;
      }
      return true;
    }

    bool GpuPathTracer::Upload(const BakeScene& scene, String& error)
    {
      if (m_impl == nullptr)
      {
        error = "GPU tracer is not initialized.";
        return false;
      }

      Impl& gl                               = *m_impl;
      const std::vector<Bvh::Node>& nodes    = scene.bvh.Nodes();
      const std::vector<uint>& indices       = scene.bvh.Indices();
      const std::vector<Triangle>& triangles = scene.bvh.Triangles();

      // Nodes carry their children's boxes: (min, first) and (max, count) per child, the integers in
      // the w bits. A leaf child is entered by its triangle range, an interior one by its index; the
      // tree keeps the CPU numbering (left child at i + 1, right at node.first), so leaf entries of
      // the array stay unused. A root that is itself a leaf gets a parent of its own.
      std::vector<Vec4> nodeData;
      const auto pushChild = [&](uint child) -> void
      {
        const Bvh::Node& node = nodes[child];
        nodeData.push_back(Vec4(node.bmin, BitsToFloat(node.count > 0 ? node.first : child)));
        nodeData.push_back(Vec4(node.bmax, BitsToFloat(node.count)));
      };
      const auto pushEmpty = [&]() -> void
      {
        // A box no ray within RayFar reaches.
        nodeData.push_back(Vec4(Vec3(EmptyBoxCoordinate), BitsToFloat(0u)));
        nodeData.push_back(Vec4(Vec3(EmptyBoxCoordinate), BitsToFloat(0u)));
      };

      if (nodes.size() == 1)
      {
        nodeData.reserve(4);
        pushChild(0);
        pushEmpty();
      }
      else
      {
        nodeData.reserve(nodes.size() * 4);
        for (uint i = 0; i < (uint) nodes.size(); ++i)
        {
          if (nodes[i].count > 0)
          {
            pushEmpty();
            pushEmpty();
            continue;
          }
          pushChild(i + 1);
          pushChild(nodes[i].first);
        }
      }

      // Triangles in leaf order, so a leaf walks a contiguous range and needs no index buffer.
      std::vector<Vec4> triangleData;
      std::vector<Vec4> normalData;
      triangleData.reserve(indices.size() * 3);
      normalData.reserve(indices.size() * 3);
      for (uint index : indices)
      {
        const Triangle& tri = triangles[index];
        triangleData.push_back(Vec4(tri.p0, BitsToFloat(tri.material)));
        triangleData.push_back(Vec4(tri.p1 - tri.p0, 0.0f));
        triangleData.push_back(Vec4(tri.p2 - tri.p0, 0.0f));
        normalData.push_back(Vec4(tri.n0, 0.0f));
        normalData.push_back(Vec4(tri.n1, 0.0f));
        normalData.push_back(Vec4(tri.n2, 0.0f));
      }

      std::vector<Vec4> materialData;
      for (const SurfaceMaterial& material : scene.materials)
      {
        materialData.push_back(Vec4(material.albedo, material.passesLight ? 1.0f : 0.0f));
        materialData.push_back(Vec4(material.emissive, 0.0f));
      }
      if (materialData.empty())
      {
        SurfaceMaterial fallback;
        materialData.push_back(Vec4(fallback.albedo, 0.0f));
        materialData.push_back(Vec4(fallback.emissive, 0.0f));
      }

      std::vector<Vec4> lightData;
      for (const SceneLight& light : scene.lights)
      {
        const float kind = light.kind == LightKind::Directional ? 0.0f : (light.kind == LightKind::Point ? 1.0f : 2.0f);
        const Vec3 direction =
            glm::length(light.direction) > 0.0f ? glm::normalize(light.direction) : Vec3(0.0f, -1.0f, 0.0f);
        lightData.push_back(Vec4(light.position, kind));
        lightData.push_back(Vec4(direction, light.radius));
        lightData.push_back(Vec4(light.color * light.intensity, 0.0f));
        lightData.push_back(Vec4(light.cosInner, light.cosOuter, 0.0f, 0.0f));
      }

      if (!gl.Fill(NodeBinding, nodeData.data(), nodeData.size() * sizeof(Vec4), error) ||
          !gl.Fill(TriangleBinding, triangleData.data(), triangleData.size() * sizeof(Vec4), error) ||
          !gl.Fill(NormalBinding, normalData.data(), normalData.size() * sizeof(Vec4), error) ||
          !gl.Fill(MaterialBinding, materialData.data(), materialData.size() * sizeof(Vec4), error) ||
          !gl.Fill(LightBinding, lightData.data(), lightData.size() * sizeof(Vec4), error) ||
          !gl.Fill(SkyBinding, scene.sky.hdri.data(), scene.sky.hdri.size() * sizeof(float), error))
      {
        return false;
      }

      gl.nodeCount        = (uint) nodes.size();
      gl.materialCount    = (uint) (materialData.size() / 2);
      gl.lightCount       = (uint) scene.lights.size();

      const SkyModel& sky = scene.sky;
      gl.skyMode          = !sky.enabled ? 0 : (sky.hdri.empty() ? 1 : 2);
      gl.skyTop           = sky.top;
      gl.skyMiddle        = sky.middle;
      gl.skyBottom        = sky.bottom;
      gl.skyExponent      = sky.exponent;
      gl.hdriSize         = IVec2(glm::max(sky.hdriWidth, 1), glm::max(sky.hdriHeight, 1));
      gl.skyRotation      = sky.rotation;

      if (gl.getError() != GlNoError)
      {
        error = "GL error while uploading the bake scene.";
        return false;
      }
      return true;
    }

    bool GpuPathTracer::Trace(const std::vector<GpuTexel>& texels,
                              const GpuTraceParams& params,
                              std::vector<Vec4>& out,
                              String& error)
    {
      if (m_impl == nullptr)
      {
        error = "GPU tracer is not initialized.";
        return false;
      }

      Impl& gl = *m_impl;
      out.assign(texels.size(), Vec4(0.0f));
      if (texels.empty())
      {
        return true;
      }

      // Per dispatch buffers, sized once for the largest chunk the timing may grow to.
      const size_t capacity = glm::min(texels.size(), MaxChunk);
      if (capacity > gl.texelCapacity)
      {
        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[TexelBinding]);
        gl.bufferData(GlShaderStorageBuffer, (intptr_t) (capacity * sizeof(GpuTexel)), nullptr, GlDynamicCopy);
        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[AccumBinding]);
        gl.bufferData(GlShaderStorageBuffer, (intptr_t) (capacity * sizeof(Vec4)), nullptr, GlDynamicCopy);
        gl.texelCapacity = capacity;
      }

      for (uint binding = 0; binding <= AccumBinding; ++binding)
      {
        gl.bindBufferBase(GlShaderStorageBuffer, binding, gl.buffers[binding]);
      }

      gl.UseWithSceneUniforms(gl.validityProgram, params);
      gl.UseWithSceneUniforms(gl.program, params);

      const int validityCountLocation = gl.getUniformLocation(gl.validityProgram, "u_texelCount");
      const int texelCountLocation    = gl.getUniformLocation(gl.program, "u_texelCount");
      const int sampleBaseLocation    = gl.getUniformLocation(gl.program, "u_sampleBase");
      const int sampleCountLocation   = gl.getUniformLocation(gl.program, "u_sampleCount");

      const int samples               = glm::max(params.samples, 1);
      size_t chunk                    = glm::min(InitialChunk, capacity);
      std::vector<Vec4> readback;

      for (size_t offset = 0; offset < texels.size();)
      {
        const size_t count = glm::min(chunk, texels.size() - offset);

        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[TexelBinding]);
        gl.bufferSubData(GlShaderStorageBuffer, 0, (intptr_t) (count * sizeof(GpuTexel)), texels.data() + offset);

        const uint groups = (uint) ((count + GroupSize - 1) / GroupSize);
        double slowest    = 0.0;

        // Validity first: it also clears the accumulator for this chunk.
        gl.useProgram(gl.validityProgram);
        gl.uniform1ui(validityCountLocation, (uint) count);
        gl.dispatchCompute(groups, 1, 1);
        gl.memoryBarrier(GlShaderStorageBarrierBit);

        gl.useProgram(gl.program);
        gl.uniform1ui(texelCountLocation, (uint) count);
        for (int base = 0; base < samples; base += SamplesPerPass)
        {
          if (params.cancel != nullptr && params.cancel->load())
          {
            error = "Cancelled.";
            return false;
          }

          gl.uniform1ui(sampleBaseLocation, (uint) base);
          gl.uniform1ui(sampleCountLocation, (uint) glm::min(SamplesPerPass, samples - base));
          gl.beginQuery(GlTimeElapsed, gl.timerQuery);
          gl.dispatchCompute(groups, 1, 1);
          gl.endQuery(GlTimeElapsed);
          gl.memoryBarrier(GlShaderStorageBarrierBit);

          // Waiting for the result keeps the queue one dispatch deep, so no command runs long
          // enough to trip the driver's watchdog. The time is the GPU's own: wall time would also
          // count the frames of a host (the editor) rendering on the same GPU meanwhile, and the
          // chunks would shrink to nothing around them.
          uint64 nanoseconds = 0;
          gl.getQueryObjectui64v(gl.timerQuery, GlQueryResult, &nanoseconds);
          slowest = glm::max(slowest, (double) nanoseconds * 1.0e-9);
        }

        gl.memoryBarrier(GlBufferUpdateBarrierBit);
        readback.resize(count);
        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[AccumBinding]);
        gl.getBufferSubData(GlShaderStorageBuffer, 0, (intptr_t) (count * sizeof(Vec4)), readback.data());

        if (gl.getError() != GlNoError)
        {
          error = "GL error while tracing.";
          return false;
        }

        const float inverse = 1.0f / (float) samples;
        for (size_t i = 0; i < count; ++i)
        {
          const Vec4& value = readback[i];
          out[offset + i]   = value.w < 0.0f ? Vec4(0.0f) : Vec4(Vec3(value) * inverse, 1.0f);
        }

        offset += count;
        if (params.onProgress)
        {
          params.onProgress(offset);
        }

        // Grow or shrink the next chunk so its slowest dispatch lands near the target.
        if (slowest > 0.0)
        {
          const double scale = glm::clamp(TargetDispatchSeconds / slowest, 0.5, 2.0);
          chunk              = glm::clamp((size_t) ((double) chunk * scale), MinChunk, capacity);
        }
      }

      return true;
    }

    bool GpuPathTracer::TraceProbes(const std::vector<GpuTexel>& probes,
                                    const GpuTraceParams& params,
                                    uint coefficientCount,
                                    std::vector<float>& out,
                                    String& error)
    {
      if (m_impl == nullptr)
      {
        error = "GPU tracer is not initialized.";
        return false;
      }

      Impl& gl = *m_impl;
      out.assign(probes.size() * ProbeShFloats, 0.0f);
      if (probes.empty())
      {
        return true;
      }

      const size_t capacity = glm::min(probes.size(), MaxChunk);
      if (capacity > gl.texelCapacity)
      {
        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[TexelBinding]);
        gl.bufferData(GlShaderStorageBuffer, (intptr_t) (capacity * sizeof(GpuTexel)), nullptr, GlDynamicCopy);
        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[AccumBinding]);
        gl.bufferData(GlShaderStorageBuffer, (intptr_t) (capacity * sizeof(Vec4)), nullptr, GlDynamicCopy);
        gl.texelCapacity = capacity;
      }

      if (capacity > gl.probeCapacity)
      {
        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[ShBinding]);
        gl.bufferData(GlShaderStorageBuffer,
                      (intptr_t) (capacity * ProbeShFloats * sizeof(float)),
                      nullptr,
                      GlDynamicCopy);
        gl.probeCapacity = capacity;
      }

      for (uint binding = 0; binding < BindingCount; ++binding)
      {
        gl.bindBufferBase(GlShaderStorageBuffer, binding, gl.buffers[binding]);
      }

      gl.UseWithSceneUniforms(gl.probeProgram, params);
      gl.uniform1ui(gl.getUniformLocation(gl.probeProgram, "u_coefficientCount"),
                    glm::min(coefficientCount, ProbeShFloats / 3));

      const int texelCountLocation  = gl.getUniformLocation(gl.probeProgram, "u_texelCount");
      const int sampleBaseLocation  = gl.getUniformLocation(gl.probeProgram, "u_sampleBase");
      const int sampleCountLocation = gl.getUniformLocation(gl.probeProgram, "u_sampleCount");

      const int samples             = glm::max(params.samples, 1);
      size_t chunk                  = glm::min(InitialChunk, capacity);

      for (size_t offset = 0; offset < probes.size();)
      {
        const size_t count = glm::min(chunk, probes.size() - offset);

        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[TexelBinding]);
        gl.bufferSubData(GlShaderStorageBuffer, 0, (intptr_t) (count * sizeof(GpuTexel)), probes.data() + offset);

        const uint groups = (uint) ((count + GroupSize - 1) / GroupSize);
        double slowest    = 0.0;

        gl.uniform1ui(texelCountLocation, (uint) count);

        // The seeds follow the sample index, not the dispatch, so how the samples are split over
        // dispatches does not change the result.
        int perPass = SamplesPerPass;
        for (int base = 0; base < samples;)
        {
          if (params.cancel != nullptr && params.cancel->load())
          {
            error = "Cancelled.";
            return false;
          }

          const int taken = glm::min(perPass, samples - base);

          // Sample base zero clears the accumulator, so the buffer needs no separate reset.
          gl.uniform1ui(sampleBaseLocation, (uint) base);
          gl.uniform1ui(sampleCountLocation, (uint) taken);
          gl.beginQuery(GlTimeElapsed, gl.timerQuery);
          gl.dispatchCompute(groups, 1, 1);
          gl.endQuery(GlTimeElapsed);
          gl.memoryBarrier(GlShaderStorageBarrierBit);

          // One dispatch deep, timed on the GPU, for the same reasons as Trace.
          uint64 nanoseconds = 0;
          gl.getQueryObjectui64v(gl.timerQuery, GlQueryResult, &nanoseconds);
          const double seconds = (double) nanoseconds * 1.0e-9;
          slowest              = glm::max(slowest, seconds * (double) SamplesPerPass / (double) taken);
          base                += taken;

          // A short dispatch is mostly the wait behind it: take more samples in the next one.
          if (seconds < TargetDispatchSeconds * 0.25)
          {
            perPass = glm::min(perPass * 2, MaxProbeSamplesPerPass);
          }
        }

        gl.memoryBarrier(GlBufferUpdateBarrierBit);
        gl.bindBuffer(GlShaderStorageBuffer, gl.buffers[ShBinding]);
        gl.getBufferSubData(GlShaderStorageBuffer,
                            0,
                            (intptr_t) (count * ProbeShFloats * sizeof(float)),
                            out.data() + offset * ProbeShFloats);

        if (gl.getError() != GlNoError)
        {
          error = "GL error while tracing probes.";
          return false;
        }

        offset += count;
        if (params.onProgress)
        {
          params.onProgress(offset);
        }

        if (slowest > 0.0)
        {
          const double scale = glm::clamp(TargetDispatchSeconds / slowest, 0.5, 2.0);
          chunk              = glm::clamp((size_t) ((double) chunk * scale), MinChunk, capacity);
        }
      }

      return true;
    }

    void GpuPathTracer::Release()
    {
      if (m_impl == nullptr)
      {
        return;
      }

      Impl& gl = *m_impl;
      if (SDL_GL_GetCurrentContext() != nullptr)
      {
        gl.deleteBuffers(BindingCount, gl.buffers);
        if (gl.program != 0)
        {
          gl.deleteProgram(gl.program);
        }
        if (gl.validityProgram != 0)
        {
          gl.deleteProgram(gl.validityProgram);
        }
        if (gl.probeProgram != 0)
        {
          gl.deleteProgram(gl.probeProgram);
        }
        if (gl.timerQuery != 0)
        {
          gl.deleteQueries(1, &gl.timerQuery);
        }
      }

      m_impl = nullptr;
    }


    ////////////////////////////////////////
    // SharedGpuTracer
    ////////////////////////////////////////

    SharedGpuTracer::SharedGpuTracer() {}

    SharedGpuTracer::~SharedGpuTracer()
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_tracer != nullptr && m_context != nullptr && m_context->MakeCurrent())
      {
        // The tracer frees its GL objects, which needs the context current.
        m_tracer = nullptr;
        m_context->ReleaseCurrent();
      }
      m_tracer = nullptr;
    }

    bool SharedGpuTracer::Start(GpuBakeContext* context, const BakeScene& scene, String& error)
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (context == nullptr || !context->MakeCurrent())
      {
        error = "the GPU context could not be made current";
        return false;
      }

      m_context = context;
      m_tracer  = std::make_unique<GpuPathTracer>();
      bool ok   = m_tracer->Init(error) && m_tracer->Upload(scene, error);
      if (!ok)
      {
        m_tracer = nullptr;
      }
      else
      {
        m_deviceName = m_tracer->DeviceName();
      }

      m_context->ReleaseCurrent();
      return ok;
    }

    bool SharedGpuTracer::TraceProbes(const std::vector<GpuTexel>& probes,
                                      const GpuTraceParams& params,
                                      uint coefficientCount,
                                      std::vector<float>& out,
                                      String& error)
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_tracer == nullptr)
      {
        error = "GPU tracer is not started.";
        return false;
      }

      if (!m_context->MakeCurrent())
      {
        error = "the GPU context could not be made current";
        return false;
      }

      const bool ok = m_tracer->TraceProbes(probes, params, coefficientCount, out, error);
      m_context->ReleaseCurrent();
      return ok;
    }

  } // namespace LightProbeBake
} // namespace ToolKit
