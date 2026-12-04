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

  /**
   * Parameters the volume (and the LightProbe entity mirroring it) no longer declares. A scene saved
   * before they were removed still carries them, and deserialization keeps an unknown parameter as
   * custom data, so they are dropped on load instead of showing up there.
   * BakeVisibility: contact dimming by openness, replaced by the L1 term.
   */
  TK_API void DropRetiredProbeVolumeParams(ParameterBlock& block);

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

    /**
     * The box the loaded bake was traced in, and the transform that box is in (the bake's own, the
     * identity for a box traced in world space). The probes are read through this box, never
     * through Size and PositionOffset: those say what the next bake covers and can drift from the
     * file - a box edited or fitted after the bake, a bake that grew Size and was cancelled - and
     * mapping the grid through them slid every probe toward the box centre.
     * @return False when no bake with a valid box is loaded.
     */
    bool GetBakedBox(Vec3& boxMin, Vec3& boxMax, Mat4& transform) const;

    /**
     * World bounds of what the volume lights: the baked box once a bake is loaded, the bounding box
     * otherwise. Render jobs are assigned to a volume by this, so an object the bake covers gets
     * its probes even when Size has since shrunk, and one outside it does not.
     */
    BoundingBox GetSampledBoundingBox();

    /** The RGBA16F brick pool texture, or null before EnsureShaderTextures. */
    DataTexturePtr GetPoolTexture() const { return m_poolTexture; }

    /** The R32F brick indirection texture, or null before EnsureShaderTextures. */
    DataTexturePtr GetIndirectionTexture() const { return m_indirectionTexture; }

    /** The RGBA8 L1 texture, three slabs per slotted brick, or null before EnsureShaderTextures. */
    DataTexturePtr GetL1Texture() const { return m_l1Texture; }

    /**
     * Probe grid a bake would produce: the box covered at exactly ProbeSpacing, rounded up to whole
     * 8 probe bricks per axis (ProbeLatticeFor). ComputeBakeSize is the box that grid spans, which
     * the bake grows Size to, so the spacing the shader interpolates is the one that was typed.
     *
     * Whether a bake can hold it is a separate question, answered by ProbeGridFits: the bake refuses
     * a grid that does not, instead of silently covering a coarser one.
     */
    UVec3 ComputeBakeResolution() const;

    /** Box, in local units, the bake grid spans: ComputeBakeResolution times ProbeSpacing. */
    Vec3 ComputeBakeSize() const;

    /** MemoryBudget in bytes: the largest pool a bake of this volume may produce. */
    size_t MemoryBudgetBytes() const;

    /** True when the grid is within the probe count a bake can hold (MaxBakeProbes). */
    bool ProbeGridFits(const UVec3& resolution) const;

    /** Grid a spacing produces over the current box, per ProbeLatticeFor. */
    UVec3 GridForSpacing(float spacing) const;

    /**
     * Smallest spacing whose grid a bake can hold, or -1 when none does.
     *
     * Bisected over GridForSpacing rather than estimated: the ceiling and the round up to whole
     * bricks make the grid a step function of the spacing, so an estimate recommends a value that
     * still does not fit and the author ends up bisecting it by hand.
     */
    float SmallestFittingSpacing() const;

    /** One line naming what does not fit and the spacing that would. */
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

    /** Drops the bake settings an older scene still carries, see RetiredProbeVolumeParams. */
    XmlNode* DeSerializeImp(const SerializationFileInfo& info, XmlNode* parent) override;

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

    /**
     * Distance between neighbouring probes, in the volume's local units (metres on an unscaled
     * node). Kept exactly: a bake grows Size to a whole number of 8 probe bricks at this spacing
     * rather than shrinking the spacing to fit the box.
     */
    TKDeclareParam(float, ProbeSpacing);

    /**
     * Distance from a surface, in world units, within which probes are traced and bricks are kept.
     *
     * Nothing samples a probe in open air directly: the shader interpolates for surfaces, and a
     * surface reads the probes of the cell it is in. So only the probes this near some surface are
     * traced; the rest are filled from their nearest traced neighbour, and a brick with none of them
     * owns no pool memory. The bake never uses less than a cell diagonal, which is how far the
     * probes a surface reads can be, so a small value is safe at any spacing. Zero traces every probe.
     */
    TKDeclareParam(float, ProbeTraceDistance);

    /**
     * Largest brick pool a bake may produce, in megabytes.
     *
     * Checked before anything is traced, against exactly the bricks the pool will keep (those near a
     * surface), so a bake over it is refused in seconds with the number it needs instead of running
     * and producing a volume the target cannot hold.
     */
    TKDeclareParam(float, MemoryBudget);

    /** Paths traced per probe. More is smoother and slower. */
    TKDeclareParam(int, BakeSamples);

    /** Surface bounces per path. */
    TKDeclareParam(int, BakeBounces);

    /** Sampling seed, so the same settings reproduce the same bake. */
    TKDeclareParam(int, BakeSeed);

    /** Grid relaxation passes after tracing; 0 keeps the raw samples. */
    TKDeclareParam(int, BakeDenoise);

    /**
     * Finer levels the bake may add where the lattice reads a surface wrong, each a third of the
     * spacing above it: 3 takes a 2.7 m spacing down to 0.1 m around detail. 0 bakes the lattice
     * alone. Every level traces its candidate regions again, so it costs bake time.
     */
    TKDeclareParam(int, RefineLevels);

    /** Fits Size and PositionOffset to the scene bounds. Also on the LightProbe entity. */
    TKDeclareParam(VariantCallback, FitToScene);

    TKDeclareParam(float, Intensity);
    TKDeclareParam(float, AmbientOcclusionStrength);

    /**
     * How much of the baked directional (L1) term the lookup applies, 0 to 1. 0 reads the DC term
     * alone, the way the volume looked before L1 reached the GPU: a probe touching a wall then
     * lights the wall with an average that half sees the wall itself.
     */
    TKDeclareParam(float, DirectionalStrength);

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
    DataTexturePtr m_l1Texture;
    bool m_texturesValid = false;
    bool m_baked         = false;
    bool m_initialized   = false;
  };

} // namespace ToolKit
