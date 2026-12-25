/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

#pragma once

#include "BloomPass.h"
#include "CubemapPass.h"
#include "DofPass.h"
#include "EngineSettings.h"
#include "ForwardPass.h"
#include "ForwardPreProcessPass.h"
#include "FullQuadPass.h"
#include "GammaTonemapFxaaPass.h"
#include "Pass.h"
#include "RenderSystem.h"
#include "ShadowPass.h"
#include "SsaoPass.h"
#include "SsrPass.h"

namespace ToolKit
{

  struct TK_API SceneRenderPathParams
  {
    SceneRenderPathParams()
    {
      MainFramebuffer     = nullptr;
      Cam                 = nullptr;
      Scene               = nullptr;
      grid                = nullptr;
      postProcessSettings = MakeNewPtr<PostProcessingSettings>();
    }

    LightPtrArray overrideLights;
    ScenePtr Scene;
    CameraPtr Cam;
    FramebufferPtr MainFramebuffer;
    EntityPtr grid;
    PostProcessingSettingsPtr postProcessSettings;

    /**
     * True when the host applies the last composite itself, after this path is done.
     *
     * The pass that turns the hdr buffer into a picture - tonemap, gamma, fxaa - then does not run here, and
     * the buffer is left as the bloom chain wrote it for the host to read. A host that scales the frame up on its
     * way to the window then gets one pass instead of two, and applies the tone curve after the scale, where it
     * belongs. A host that composites nothing - the editor - leaves this false and keeps the pass.
     */
    bool CompositeElsewhere = false;

    /**
     * True when the host's composite can add the bloom's glow to the frame, see GetPendingGlow.
     *
     * Only for a host that sets CompositeElsewhere, reads the frame with one sample per pixel and draws nothing into it
     * before that.
     */
    bool CompositeAddsGlow  = false;

    /**
     * True when the host draws nothing against the scene's depth once this path is done.
     *
     * The path then throws the depth away on the frames where the occlusion grid does not read it either, which
     * saves a tile based gpu from writing it to memory. A host that draws over the scene with a depth test - the
     * editor - leaves this false.
     */
    bool DiscardDepth       = false;
  };

  /** Forward scene render path. All objects are drawn in forward manner. Bandwidth optimized. */
  class TK_API ForwardSceneRenderPath : public RenderPath
  {
   public:
    ForwardSceneRenderPath();
    virtual ~ForwardSceneRenderPath();

    void Render(Renderer* renderer) override;
    void PreRender(Renderer* renderer) override;
    void PostRender(Renderer* renderer) override;

    /**
     * The framebuffer holding the frame's color when this path returns.
     *
     * The path does not always write the frame it is given. Screen space reflections composite into a
     * target of their own, and everything behind them - depth of field, the tone curve - follows that
     * target, so a host that composites the frame itself reads this instead of the viewport framebuffer,
     * which still holds the shaded frame from before the reflections. Null before the first frame, when
     * no pass has decided yet where the color lives.
     */
    FramebufferPtr GetOutputFramebuffer() const { return m_frameColorFb; }

    /**
     * The glow the host still has to add to the output before its tone curve. Null when there is none or when the bloom
     * pass has added it already.
     */
    RenderTargetPtr GetPendingGlow() const;

    /**
     * What the occlusion audit found in the last frame it ran. Every count is over the frame's culling
     * candidates, the meshes the depth grid test is allowed to drop.
     */
    struct OcclusionAuditResult
    {
      uint64 frame         = 0;  //!< Audited frames so far, so a reader can tell a new result from an old one.
      int candidates       = 0;  //!< Meshes the grid test was asked about.
      int hidden           = 0;  //!< Of those, hidden behind the depth of the frame they were drawn in.
      int dropped          = 0;  //!< Dropped by the culler this frame.
      int falseDrops       = 0;  //!< Dropped, but not hidden behind the frame's own depth: a visible mesh lost.
      int missNoGrid       = 0;  //!< Hidden, kept because no grid was in hand (startup, camera switch).
      int missUncovered    = 0;  //!< Hidden, kept because the footprint touched a cell the warp left unknown.
      int missDepth        = 0;  //!< Hidden, kept because a warped cell read as not nearer than the volume.
      int missProjection   = 0;  //!< Hidden, kept because a corner sat behind the near plane.
      int missStreak       = 0;  //!< Hidden and proven hidden by the grid, kept to build up its streak.
      int gridAge          = -1; //!< Frames between the frame that drew the grid's depth and the frame culled with it.
      int cells            = 0;  //!< Cells of the warped grid.
      int holeCellsEdge    = 0;  //!< Unknown cells connected to the screen border: view the old frame never saw.
      int holeCellsInner   = 0;  //!< Unknown cells enclosed by known ones: disocclusions and cracks of the warp.
      char falseNames[192] = {}; //!< Names of the first few meshes counted in falseDrops, for a reader to look at.
    };

    /**
     * Measurement and experiment switches for the depth grid culling. Not settings a game ships with: a
     * performance probe sets them so runs can be compared against each other. Process wide, because the probe
     * has no handle on the render path a game renderer owns, and they only hold plain values.
     */
    struct OcclusionDebugSettings
    {
      /**
       * Tests every candidate against the depth of the frame it was drawn in, at the end of that frame, and
       * fills lastAudit. The read is blocking, so this costs a pipeline stall per frame: measurement only.
       */
      bool audit             = false;

      /** With the audit on, whether it reads the frame's depth back to count the hidden meshes. Off, the audit
       *  only reports what costs nothing to know (drops, grid age), so the blocking read cannot drain the GPU and
       *  make the asynchronous grid read land sooner than it would in a real frame. */
      bool auditCompare      = true;

      /** Whether the depth grid also keeps the casters nobody sees the shadow of out of the shadow maps. */
      bool cullShadowCasters = true;

      /** Written by the audit, read by the probe. */
      OcclusionAuditResult lastAudit;
    };

    /** The process wide occlusion debug switches, see OcclusionDebugSettings. */
    static OcclusionDebugSettings& OcclusionDebug();

   protected:
    void SetPassParams(Renderer* renderer);
    bool RequiresForwardPreProcessPass();

   public:
    SceneRenderPathParams m_params;

   public:
    ShadowPassPtr m_shadowPass                       = nullptr;
    ForwardRenderPassPtr m_forwardRenderPass         = nullptr;
    ForwardPreProcessPassPtr m_forwardPreProcessPass = nullptr;
    CubeMapPassPtr m_skyPass                         = nullptr;
    SSAOPassPtr m_ssaoPass                           = nullptr;
    SsrPassPtr m_ssrPass                             = nullptr;
    SsrColorPassPtr m_ssrColorPass                   = nullptr;
    BloomPassPtr m_bloomPass                         = nullptr;
    DoFPassPtr m_dofPass                             = nullptr;
    GammaTonemapFxaaPassPtr m_gammaTonemapFxaaPass   = nullptr;
    FramebufferPtr m_resolvedFramebuffer             = nullptr;

    /**
     * The target the frame's color is in at this point of the frame, and the one every color pass behind
     * the reflections writes: the resolved frame by default, the reflections' debug view while that is
     * on. See GetOutputFramebuffer.
     */
    FramebufferPtr m_frameColorFb                    = nullptr;

   protected:
    /**
     * Whether the normal and depth target is built at half the frame's size.
     *
     * Driven by GraphicSettings::HalfResolutionForwardPreProcess, except that the highest quality of the screen
     * space reflections traces every pixel and forces it back off. Read from the settings rather
     * than cached, because the pass params are written before the buffers are sized and the two have
     * to agree.
     */
    bool PreProcessHalfResolution() const
    {
      const PostProcessingSettingsPtr& pps = m_params.postProcessSettings;
      const bool wanted                    = GetEngineSettings().m_graphics->GetHalfResolutionForwardPreProcessVal();
      return wanted && !(pps->GetSSREnabledVal() && SsrPass::TracesFullResolution(pps->GetSSRQualityVal()));
    }

    bool m_drawSky   = false;
    SkyBasePtr m_sky = nullptr;

    // Cached variables
    RenderData m_renderData;

    /**
     * Render jobs built once for the whole scene and reused until the scene's cache version moves.
     *
     * Building them is 1.8 ms on a city, 82 percent of SetPassParams, and it does not depend on
     * the camera: only which of them are visible does. The version covers entity add / remove and
     * spatial invalidation, which is how a transform or mesh change reports itself.
     */
    RenderJobArray m_cachedJobs;
    uint64 m_jobCacheVersion = ~0ull;

    /** Half open [begin, end) range of m_cachedJobs that belongs to an entity, with the spatial
     *  generation the jobs were built at. CreateRenderJobs lays the submeshes of one entity out
     *  contiguously, so this maps the entities the AABB tree query returns onto the cached jobs
     *  without a frustum test per job, and it is what makes a rebuild per entity possible. */
    struct JobSlot
    {
      uint64 generation      = 0;
      uint64 lightGeneration = 0;
      uint begin             = 0;
      uint end               = 0;
    };

    std::unordered_map<const Entity*, JobSlot> m_jobRanges;

    /**
     * Frames in a row the depth grid found an entity hidden.
     *
     * Keyed by entity and kept outside the job ranges on purpose: a range is a position in the cached job
     * array, so any rebuild of that array - a material edit, a prefab linked, an entity added - renumbers
     * every range while the entities themselves did not move a pixel. Holding the count in the slot reset
     * the whole scene's history on such a rebuild, and a cache that rebuilt every frame (the sky pass used
     * to bump the material revision each frame) could never reach the three frames in a row it takes to
     * drop anything. An entity that actually moved is erased from here by the rebuild that renumbers it.
     */
    std::unordered_map<const Entity*, int> m_entityOcclusionStreak;

    /** Scratch jobs for the entities that changed since the last frame. */
    RenderJobArray m_dirtyJobs;
    EntityRawPtrArray m_dirtyEntities;

    /** Entities whose light list is stale because a light moved over them, without any change to
     *  the entities themselves. */
    EntityRawPtrArray m_lightDirtyEntities;

    /** Signature of the positions the cached per object light and environment assignment was built
     *  with. It moves when a light or an environment volume does, and only then is the assignment
     *  recomputed: doing that every frame measured 3.5 ms on the city. */
    uint64 m_assignmentSignature = ~0ull;

    /** Signature of the set of lights the frame was built with. A different set - the editor switching
     *  between its own lights and the scene ones, a light added or removed - invalidates every object's
     *  light assignment, because the list they were assigned from no longer exists. */
    uint64 m_lightSetSignature   = ~0ull;

    /** Entities whose jobs have to be rebuilt every frame because their geometry moves without the
     *  entity moving: a skinned mesh deforms, an animated one can be driven through its clip. Their
     *  ranges are rebuilt while everything around them stays cached. */
    std::unordered_set<const Entity*> m_animatedJobEntities;

    //////////////////////////////////////////
    // Depth grid occlusion culling
    //
    // A coarse grid of the farthest depth per block is built from the depth buffer once a frame's passes are
    // done, and read back asynchronously; a later frame warps it into its own view and tests against it. A frame
    // that draws the depth the grid in hand was reduced from builds nothing, so a still scene costs no gpu work.
    // Anything the grid proves is behind the geometry already drawn contributes nothing to the picture, so it
    // is dropped from the frame: a local light leaves it entirely - no atlas slot and no shadow map - and a mesh
    // is left out of the visible job list, so it is neither culled, batched, nor drawn. The grid is at least a
    // frame behind by construction, so a light or a mesh has to stay hidden for a few frames before it is
    // dropped, and a camera switch invalidates it.

    /** Reduces the depth buffer to one value per block and starts its asynchronous read, on the frames
     *  DepthGridRefreshNeeded asked for one. */
    void BuildDepthGrid(Renderer* renderer);

    /**
     * Whether the frame can be culled by the grid at all: the setting is on and the camera is a perspective one.
     * The grid test reads the distance of a surface out of the perspective division, both from the depth and from
     * the projected boxes. An orthographic projection has none, so every volume would read as hidden.
     */
    bool OcclusionCullingEnabled() const;

    /**
     * Decides whether this frame's depth has to be reduced to a new grid: always while the camera or anything
     * that draws depth moves, and not while the grid in hand, or a read on its way, already describes the depth
     * the frame is about to draw. Taken before the passes run, because it also decides whether the forward pass
     * has to keep its depth.
     */
    bool DepthGridRefreshNeeded();

    /**
     * A value that changes with everything the frame's depth is made of: the view, the target's size and the
     * opaque jobs. Zero when the depth can change without any of them changing - a skinned or animated mesh, or a
     * shader material that places its own vertices - so it never counts as the same depth.
     */
    uint64 FrameDepthSignature(const Mat4& viewProj) const;

    /** Sizes a target the depth grid shader writes. Returns true when it had to be rebuilt. */
    static bool PrepareDepthGridTarget(RenderTargetPtr& target,
                                       FramebufferPtr& framebuffer,
                                       const UVec2& size,
                                       const String& name);

    /**
     * Draws the farthest depth of every block of @p depthBuffer into @p gridTarget, which has a texel per block.
     * The last pass is left open, because a pixel read takes the open pass's target: the caller reads the pixels
     * and then ends the pass with m_depthGridQuads[DepthGridLevelCount - 1]->PostRender().
     */
    void ReduceDepth(Renderer* renderer, const TexturePtr& depthBuffer, const FramebufferPtr& gridTarget);

    /**
     * Resolves a multisampled depth attachment into a single sample depth texture, the only form a
     * shader can read it in on GL ES 3.0 / WebGL 2, where a depth attachment that is multisampled is a
     * renderbuffer and there is no multisample sampler to fetch it with.
     * @param renderer is the renderer the blit goes through.
     * @param depthSource is the framebuffer whose depth attachment is resolved.
     * @param depthBuffer is that attachment, read for its size and its stencil flag.
     * @return The single sample depth texture, or null when the resolve is not possible.
     */
    TexturePtr ResolveDepthBuffer(Renderer* renderer, Framebuffer* depthSource, TexturePtr depthBuffer);

    /** Drops the local lights the grid proves are occluded. */
    void CullOccludedLights(LightRawPtrArray& lights);

    /** Drops the entities the grid proves are occluded, from this frame's visible entity list. */
    void CullOccludedEntities(EntityRawPtrArray& entities);

    /**
     * One entity the grid is about to test, with the box to test it against and where it sat in the frame's
     * entity list. The grid test is pure - it reads the grid and the stored camera and writes nothing - so
     * the verdicts are filled on the worker pool, while everything that writes (the streaks, the kept list)
     * stays on the calling thread and walks these in the same order the entities came in.
     */
    /** What the grid test answered for one volume, and when it could not prove it hidden, why not. */
    enum class GridVerdict : uint8
    {
      Hidden,     //!< Every block the footprint covers is nearer than the volume.
      Uncovered,  //!< The footprint touches a block the warp left unknown.
      Depth,      //!< A block the footprint covers is not nearer than the volume.
      Projection, //!< A corner is behind the near plane, so the volume has no footprint to test.
      Offscreen,  //!< No part of the footprint is on screen.
      NoGrid      //!< No grid was in hand to test against.
    };

    struct OcclusionCandidate
    {
      Entity* entity = nullptr;
      BoundingBox box;
      uint index          = 0;                   //!< Position in the entity list the frame started with.
      GridVerdict verdict = GridVerdict::NoGrid; //!< The grid's answer for this entity.
      bool dropped        = false;               //!< Left out of the frame.
    };

    std::vector<OcclusionCandidate> m_occlusionCandidates;

    /** Set when this frame's culling filled m_occlusionCandidates, so the audit never reads an older list. */
    bool m_occlusionCandidatesFresh = false;

    /** The grid test, on any grid. See IsOccludedByGrid. */
    static GridVerdict GridTest(const DepthGridView& grid, const Vec3& boxMin, const Vec3& boxMax, float nearestDepth);

    /** The nearest distance of a box from the camera along the view axis of @p view. */
    static float NearestBoxDepth(const BoundingBox& box, const Mat4& view);

    /**
     * Measures this frame's culling against the frame's own depth, see OcclusionDebugSettings::audit. Runs after
     * the passes, when the depth the frame drew is final.
     */
    void AuditOcclusion(Renderer* renderer);

    /** Grid of the frame's own depth for the audit, kept apart from the asynchronous grid's target. */
    RenderTargetPtr m_auditRt = nullptr;
    FramebufferPtr m_auditFb  = nullptr;
    std::vector<uint8> m_auditPixels;
    std::vector<int> m_auditFlood;
    std::vector<float> m_auditDepth;

    /**
     * What the grid test needs to project a volume into the frame the grid was reduced from. It travels as one
     * piece: a grid compared against a camera other than the one it was reduced with would place every block in
     * the wrong spot.
     */
    struct OcclusionCamera
    {
      Mat4 viewProj   = Mat4(1.0f);
      Mat4 view       = Mat4(1.0f);
      Mat4 projection = Mat4(1.0f);
      float nearClip  = 0.1f;
      uint64 id       = 0;
      uint64 frame    = 0; //!< The frame, counted by m_frameIndex, that was drawn with this view.
    };

    /** Reads a camera into the form the grid test projects with. */
    static OcclusionCamera CaptureOcclusionCamera(Camera* camera);

    /** Makes the grid test project into @p camera, which is what a grid install does. */
    void ApplyOcclusionCamera(const OcclusionCamera& camera);

    /**
     * True when the grid in hand holds depths that were reduced from the view this frame draws. A camera
     * change drops the grid and every streak, since a grid from another view proves nothing about this
     * one, and the frame after a change culls nothing.
     */
    bool OcclusionCullingReady();

    /**
     * Projects the world space box and tests the grid blocks it can cover. The volume counts as occluded
     * when every one of those blocks is entirely nearer than the volume's nearest point, which the caller
     * passes because the box can only ever enclose the volume it is asked about: a light's nearest point
     * is on its sphere, not on a corner of the box around it.
     * @param boxMin is the minimum corner of the world space box.
     * @param boxMax is the maximum corner of the world space box.
     * @param nearestDepth is the nearest distance of the volume from the camera along the view direction.
     * @return True only when the volume provably contributes no pixel to the frame.
     */
    bool IsOccludedByGrid(const Vec3& boxMin, const Vec3& boxMax, float nearestDepth) const;

    /** Same test for a box, using the box's own nearest point as the volume's, with the reason it failed. */
    GridVerdict TestBoxAgainstGrid(const BoundingBox& box) const;

    /**
     * The grid, carried into the frame's own view, and the blocks of it a source block actually landed on.
     *
     * The grid is reduced in the screen space of the frame that produced it, so a camera that moves between that
     * frame and this one slides the whole picture across the blocks: a block that held a near occluder can end up
     * under a volume that is in front of nothing. Reprojecting each block into this frame's view puts the depths
     * back where their geometry now is. The block is a square in the frame it was reduced from, and it is splatted
     * as the quad its four corners make, so the cells it covers are the cells its surface now covers - a point per
     * block left a gap wherever the grid stretched. A cell the blocks leave uncovered, or cover less than
     * DepthGridMinCoverage of, stays unknown: that is the region the old frame said nothing about, because whatever
     * used to be there has moved out of the way. A volume that lands on an unknown cell cannot be proven hidden.
     */
    std::vector<float> m_depthGridWarped;
    std::vector<uint8> m_depthGridCovered;

    /** How much of every cell of the warped grid the blocks' quads cover, in cells. Only used by the warp, kept
     *  so it does not allocate. */
    std::vector<float> m_depthGridWarpArea;

    /** Size of the warped pair above: the grid's own size, one cell per block, so the warp cannot lose a block
     *  to a coarser target. */
    UVec2 m_depthGridWarpSize        = UVec2(0);

    /** The view and projection the warped grid was built for, so the warp only runs when they have changed. */
    Mat4 m_depthGridWarpViewProj     = Mat4(1.0f);

    /** Which install of the grid the warp above was built from, so a new grid always rebuilds it. */
    uint64 m_depthGridWarpGeneration = 0;

    /** Bumped every time a read is installed, so the warp can tell a new grid from the one it already warped. */
    uint64 m_depthGridGeneration     = 0;

    /** The view and projection being culled. The grid carries the ones it was reduced with. */
    Mat4 m_occlusionTestView         = Mat4(1.0f);

    /**
     * Carries the grid into the frame's own view: one entry per block, in view space distance, and the mask of the
     * blocks a source block landed on. Cached against the view and the grid it was built from, so a still camera
     * pays nothing for it. Returns false when the grid is not in hand.
     */
    bool WarpDepthGrid();

    /** True when the warped grid in hand was built from the grid in hand, for the view being culled. */
    bool WarpedDepthGridReady() const
    {
      return m_depthGridWarpGeneration == m_depthGridGeneration && m_depthGridWarpViewProj == m_occlusionTestViewProj;
    }

    /** The warped grid in the form GridTest takes it. Holds no depths when there is none to test against. */
    DepthGridView WarpedGridView() const;

    /** Drops the grid and every streak: whatever the grid proved about the last frame is now worthless. */
    void InvalidateDepthGrid();

    /** Clears the per entity streak of every cached range. */
    void ResetEntityOcclusionStreaks();

    /**
     * A grid read the backend is still transferring.
     *
     * The pixels arrive a frame or two after the frame that asked for them, so the view they were reduced with
     * travels with them: comparing them against whichever camera happens to be current when they land would
     * compare two different views.
     */
    struct DepthGridRead
    {
      void* handle          = nullptr;    //!< Backend owned, null when the slot is free.
      bool pending          = false;      //!< Set when the pixels are still to be read on a backend without async.
      FramebufferPtr target = nullptr;    //!< The target a pending read takes its pixels from.
      UVec2 size            = UVec2(0);   //!< Blocks across and down.
      Vec2 blocksOnScreen   = Vec2(0.0f); //!< See m_depthGridBlocksOnScreen.
      uint64 signature      = 0;          //!< FrameDepthSignature of the frame that drew the depths.
      OcclusionCamera camera;             //!< The view those depths were reduced with.
      bool discard = false;               //!< Set when the grid was dropped while this read was in flight.
      uint64 issue = 0;                   //!< Read counter, so an older read cannot overwrite a newer grid.
    };

    /** Two slots: one transferring while the other is being consumed, which is what keeps a read in flight
     *  every frame the grid is refreshed instead of a read every other frame. */
    DepthGridRead m_depthGridReads[2];
    uint64 m_depthGridIssue     = 0;
    uint64 m_depthGridInstalled = 0;

    /**
     * Polls the reads in flight and installs the newest one that has landed as the grid in hand. Called before
     * the frame culls, so the depths are in hand for the frame that uses them.
     */
    void ConsumeDepthGridReads(Renderer* renderer);

    /** Levels of depthGridFrag.shader. Each has a quad of its own, which stays with the level's program. */
    static constexpr int DepthGridLevelCount = 2;
    FullQuadPassPtr m_depthGridQuads[DepthGridLevelCount];
    ShaderPtr m_depthGridShader        = nullptr;

    /** What the first level writes and the second one reads. */
    RenderTargetPtr m_depthGridLevelRt = nullptr;
    FramebufferPtr m_depthGridLevelFb  = nullptr;

    /** The grid itself. */
    RenderTargetPtr m_depthGridRt      = nullptr;
    FramebufferPtr m_depthGridFb       = nullptr;

    /** Holds the single sample copy of a multisampled frame depth, which is what the grid reduces while
     *  MSAA is on. Built on first use and kept, because the resolve happens on every read. */
    FramebufferPtr m_depthResolveFb    = nullptr;
    /** Size and depth format m_depthResolveFb was built for. The attachment is rebuilt when either moves,
     *  which is a viewport resize or a framebuffer that switched between stencil and depth only. */
    UVec2 m_depthResolveSize           = UVec2(0);
    bool m_depthResolveStencil         = false;

    /** Row major max depth per block, as read back from the grid. */
    std::vector<float> m_depthGrid;
    /** Read back pixels of the grid, four bytes per block. Kept so the read does not allocate. */
    std::vector<uint8> m_depthGridPixels;
    UVec2 m_depthGridSize          = UVec2(0);
    /** The screen's size in blocks. The last column and row are cut by the edge of a screen that is not a multiple
     *  of the block size, so this is a fraction there while m_depthGridSize counts the cut blocks whole. */
    Vec2 m_depthGridBlocksOnScreen = Vec2(0.0f);
    bool m_depthGridValid          = false;

    /** FrameDepthSignature of the frame the grid in hand was reduced from, and of the frame being drawn. */
    uint64 m_depthGridSignature    = 0;
    uint64 m_frameDepthSignature   = 0;

    /** View and projection of the last frame, to tell a still camera without a signature. */
    Mat4 m_lastFrameViewProj       = Mat4(0.0f);

    /** Whether this frame reduces its depth to a new grid, and the last frame that did. */
    bool m_depthGridDue            = false;
    uint64 m_depthGridBuildFrame   = 0;

    Mat4 m_occlusionViewProj       = Mat4(1.0f);
    Mat4 m_occlusionView           = Mat4(1.0f);
    Mat4 m_occlusionProjection     = Mat4(1.0f);
    float m_occlusionNear          = 0.1f;

    /** Frames this path has rendered, and the frame the grid in hand was drawn in. */
    uint64 m_frameIndex            = 0;
    uint64 m_occlusionFrame        = 0;

    /** Camera the grid in m_depthGrid was rendered with. A grid from another view says nothing about
     *  this one, so culling waits for the grid to catch up after a camera change. */
    uint64 m_occlusionCameraId     = 0;

    /**
     * The camera the depth in the frame buffer was drawn with. It travels with the grid read, which lands a frame
     * or two later, when the camera has moved: labelling the depths with the camera current at that point would
     * make the reprojection below a no op and the whole grid read as if it described a view it never saw.
     */
    OcclusionCamera m_depthCamera;
    bool m_depthCameraValid       = false;

    /** The view being culled, next to m_occlusionViewProj which is the view the grid was reduced from. The
     *  distance between the two is how far a volume may have drifted on screen since the grid was read. */
    Mat4 m_occlusionTestViewProj  = Mat4(1.0f);

    /** The camera the last frame drew with, kept only to notice a switch. Not the camera the grid in hand was
     *  reduced with - that one travels with the read and is applied when it lands - because the frame after a
     *  read is issued legitimately has a grid from an older camera and must not be treated as a switch. */
    uint64 m_lastFrameCameraId    = 0;

    /** Last culling decision that was logged, so the log reports changes instead of every frame. */
    uint64 m_loggedCullCameraId   = 0;
    int m_loggedCullCount         = -1;
    int m_loggedCulledEntityCount = -1;

    /** Whether the depth buffer the grid reduced was multisampled, as last logged. -1 before the first
     *  read, so the first grid build always says which path it took. */
    int m_loggedDepthSource       = -1;

    /** Whether the empty grid read was last logged as empty, so the recovery is reported too. */
    bool m_loggedEmptyGrid        = false;

    /** Consecutive frames each light was found hidden behind the grid. */
    std::unordered_map<uint64, int> m_lightOcclusionStreak;
  };

} // namespace ToolKit
