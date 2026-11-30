/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

/**
 * @file LightProbeVolumeComponent.h
 *
 * Owns one baked probe brick pool and the two 3D textures the forward pass samples.
 *
 * The component is data and upload only: the bake itself lives in `Modules/LightProbeBake`, and
 * a component that has never been baked (no file, or a file that fails to load) contributes
 * nothing, so a scene without a bake renders exactly as it did before the feature existed.
 *
 * The probe path is a sparse brick pool and nothing else. The dense `.pgi` array the engine used
 * to upload is retired; `ProbeBrickPool` is the only representation the GPU ever sees.
 */

#include "Component.h"
#include "ProbeBrickPool.h"

namespace ToolKit
{
  typedef std::shared_ptr<class LightProbeVolumeComponent> LightProbeVolumeComponentPtr;
  typedef std::weak_ptr<class LightProbeVolumeComponent> LightProbeVolumeComponentWeakPtr;
  typedef std::vector<LightProbeVolumeComponentPtr> LightProbeVolumeComponentPtrArray;

  static VariantCategory LightProbeVolumeCategory {"Light Probe Volume", 91};

  class TK_API LightProbeVolumeComponent : public Component
  {
   public:
    TKDeclareClass(LightProbeVolumeComponent, Component);

    LightProbeVolumeComponent();
    ~LightProbeVolumeComponent() override;

    ComponentPtr Copy(EntityPtr ntt) override;

    void Init(bool flushClientSideArray);
    void UnInit();

    /**
     * Called once per frame for every volume in the scene's cache, next to Init.
     *
     * Nothing in the engine needs it - the volume is data and upload only - but a host that runs
     * work around the volume (the editor's bake) needs a per frame tick, and this is the one the
     * scene already provides without a task that has to re-schedule itself.
     */
    virtual void Update();

    const BoundingBox& GetBoundingBox();
    void InvalidateSpatialCaches();

    /** Reads `BakeFile` into m_bricks. Safe to call repeatedly; a missing file clears the bake. */
    bool LoadBake();
    void UnloadBake();

    /**
     * Sets the bake file from a finished bake and loads it once.
     *
     * The BakeFile callback normally skips a reload when the value already matches m_loadedBakeFile,
     * which is what keeps an entity mirroring its parameters from re-reading a multi million probe
     * bake on every slider tick. A re-bake writes a new file at the same path, so that guard would
     * swallow the reload and the editor kept showing the previous bake until the scene was reopened;
     * this path sets the value with the guard suppressed and loads the file exactly once.
     */
    void ApplyBakeFile(const String& file);

    /** True when the component holds a brick pool with at least one slotted brick. */
    bool IsBaked() const { return m_baked; }

    /**
     * Creates or refreshes the pool and indirection 3D textures from the loaded brick pool.
     * Has to run on the render thread, because it creates GPU textures. The pool is uploaded
     * before the indirection table: a frame that reads the table must already have the bricks it
     * names.
     * @return False when there is nothing to upload.
     */
    bool EnsureShaderTextures();

    const ProbeBrickPool& GetBrickPool() const { return m_bricks; }

    /** The RGBA16F brick pool texture, or null before EnsureShaderTextures. */
    DataTexturePtr GetPoolTexture() const { return m_poolTexture; }

    /** The R32F brick indirection texture, or null before EnsureShaderTextures. */
    DataTexturePtr GetIndirectionTexture() const { return m_indirectionTexture; }

    /**
     * Probe grid a bake would produce for the current box and spacing, rounded up to whole bricks.
     *
     * Whether it fits the chosen ProbeCapacity is a separate question, answered by ProbeGridFits:
     * the bake refuses a grid that does not, instead of silently covering a smaller one.
     */
    UVec3 ComputeBakeResolution() const;

    /** Largest texture side the selected ProbeCapacity allows, in texels. */
    int ProbeCapacityTexels() const;

    /**
     * True when the pool and indirection textures this grid needs are within the selected
     * capacity on every axis.
     */
    bool ProbeGridFits(const UVec3& resolution) const;

    /** Grid a spacing produces: the box divided by it, rounded and clamped per axis. */
    UVec3 GridForSpacing(float spacing) const;

    /**
     * Smallest spacing whose grid fits the selected capacity, or -1 when none does.
     *
     * Bisected over GridForSpacing rather than estimated: the rounding and the per axis clamp make
     * the grid a step function of the spacing, so an estimate recommends a value that still does
     * not fit and the author ends up bisecting it by hand.
     */
    float SmallestFittingSpacing() const;

    /**
     * One line naming what does not fit and what to set instead.
     *
     * Either a larger capacity that would hold the grid, or - when no preset is large enough - the
     * smallest ProbeSpacing that shrinks it into the selected one. Naming the number is the point:
     * a warning that only says "over budget" leaves the author bisecting the spacing by hand.
     */
    String ProbeGridAdvice(const UVec3& resolution) const;

    /**
     * Bake file relative to the resource root, including the default it would be baked to.
     * An empty BakeFile resolves to `LightProbes/<scene name>.pbs`, which is what the editor's
     * Bake button writes and the pack step then finds.
     */
    String ResolveBakeFile();

    /**
     * Resizes the volume to the scene bounds, padded the way the ProbeBake tool pads when it is
     * given no box: 2% of the largest extent, at least 10 cm. The box is written in local space,
     * so an offset or rotated node keeps its own frame.
     */
    void FitToScene();

    // The bake itself lives in `Modules/LightProbeBake`, which the engine does not depend on, so
    // the volume only offers the hooks and a host that links the baker (the editor) overrides
    // them. A game answers "not baking" and the bake buttons do nothing.
    //////////////////////////////////////////

    /** Starts a bake. The engine base never bakes. */
    virtual void RequestBake() {}

    /** Asks a running bake to stop. */
    virtual void RequestCancelBake() {}

    virtual bool IsBaking() const { return false; }

    /** Fractions of the probes traced, 0 to 1. */
    virtual float GetBakeProgress() const { return 0.0f; }

    /** One line the inspector shows under the bake button. */
    virtual String GetBakeStatus() const { return "Not baked."; }

   protected:
    void ParameterConstructor() override;
    void ParameterEventConstructor() override;

   private:
    void UpdateBoundingBoxCache();

    /**
     * Fits a world space box into the owner node's local space.
     *
     * Size and PositionOffset are local, while a bake traces and stores a world space box, so every
     * place that moves a box between the two goes through here.
     */
    BoundingBox WorldBoxToLocal(const BoundingBox& worldBox);

   public:
    TKDeclareParam(Vec3, Size);
    TKDeclareParam(Vec3, PositionOffset);

    /** Bake file, relative to the resource root. Empty means not baked. */
    TKDeclareParam(String, BakeFile);

    /** Distance between neighbouring probes in world units; the probe grid follows from it. */
    TKDeclareParam(float, ProbeSpacing);

    /**
     * Radius, in cells, around the scene in which probes are traced.
     *
     * Nothing samples a probe in open air directly: the shader interpolates for surfaces, and a
     * surface sits within a cell diagonal of the probes it reads. So only the probes within this
     * distance of some surface are traced; the rest are filled from their nearest traced neighbour
     * and keep a zero in the validity mask, which is what keeps them out of the point view. Tracing
     * every probe is what a bake spends its time on in an open scene. Zero traces every probe.
     */
    TKDeclareParam(float, ProbeTraceRadius);

    /**
     * Largest texture side the target device allows, in texels.
     *
     * The volume uploads as a 2D array of `res.x` by `res.y * res.z` texels, so a grid fits when
     * both of those are within the device's largest texture side. Picking it by device class is
     * what keeps a bake from being unusable on the machine it ships to: 2048 is the GL ES 3.0
     * minimum, 4096 a typical phone, 8192 a high end one, 16384 a desktop GPU and 32768 the
     * largest current desktop parts report.
     *
     * The bake does not scale a grid down to fit. A grid over this is refused, with the spacing
     * that would fit, because a bake that quietly covers less than it says is what makes the
     * lighting wrong in a way nobody can see from the settings.
     */
    TKDeclareParam(MultiChoiceVariant, ProbeCapacity);

    /** Paths traced per probe. More is smoother and slower. */
    TKDeclareParam(int, BakeSamples);

    /** Surface bounces per path. */
    TKDeclareParam(int, BakeBounces);

    /** Sampling seed, so the same settings reproduce the same bake. */
    TKDeclareParam(int, BakeSeed);

    /** Grid relaxation passes after tracing; 0 keeps the raw samples. */
    TKDeclareParam(int, BakeDenoise);

    /**
     * How much a probe that sees less than its neighbours do dims what it holds, 0 to 1; 0 keeps the
     * measurement.
     *
     * A contact term, not physics: the surface next to a probe is usually more enclosed than the
     * probe is, and a grid this coarse can not tell. Relative to the neighbouring probes, so a room
     * whose probes are all equally enclosed keeps the light its bake measured. See ProbeLeakParams.
     */
    TKDeclareParam(float, BakeVisibility);

    /** Fits Size and PositionOffset to the scene bounds. Also on the LightProbe entity. */
    TKDeclareParam(VariantCallback, FitToScene);

    TKDeclareParam(float, Intensity);
    TKDeclareParam(float, AmbientOcclusionStrength);

    /**
     * Shifts the probe lookup along the surface normal before sampling, in cells.
     *
     * The trilinear filter reaches one cell past the sample point, so a surface next to a wall
     * reads the probes on the far side of it. Moving the lookup into the side the pixel belongs to
     * keeps that footprint on one side; a wall of thickness t over a spacing s leaks about
     * max(0, 1 - t / s - scale) of the far side. Half a cell clears a wall half a cell thick, a
     * paper thin one needs a full cell.
     *
     * The scale is in cells, so the same value costs centimetres on a fine volume and metres on a
     * coarse one: keep a far field volume at half a cell. Zero reproduces the unshifted lookup.
     */
    TKDeclareParam(float, NormalOffset);

    bool m_spatialCachesInvalidated = true;

   private:
    BoundingBox m_boundingBoxCache;
    ProbeBrickPool m_bricks;

    /**
     * The BakeFile value the brick pool in m_bricks was read from.
     *
     * A parameter setter fires its callbacks whether or not the value changed, and a LightProbe
     * entity mirrors every one of its parameters into this component on any edit - so the BakeFile
     * callback used to unload and re-read the bake on every slider tick. On a five centimetre grid
     * that is two and a half million probes rebuilt for one drag of the intensity.
     */
    String m_loadedBakeFile;

    /** Set while ApplyBakeFile writes the new path, so the BakeFile callback does not load it. */
    bool m_suppressBakeFileReload = false;

    /** Pool first, then the indirection that addresses it; see EnsureShaderTextures. */
    DataTexturePtr m_poolTexture;
    DataTexturePtr m_indirectionTexture;
    bool m_texturesValid = false;
    bool m_baked         = false;
    bool m_initialized   = false;
  };

} // namespace ToolKit
