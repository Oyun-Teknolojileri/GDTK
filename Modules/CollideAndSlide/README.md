# CollideAndSlide

Kinematic collision and movement for GDTK. Convex shapes, GJK / EPA narrow phase, and the classic
collide and slide solver, plus the component that marks what blocks and the character controller
that walks on it.

The sources are compiled **into the engine library**, not into a library of their own: a game links
`TK::ToolKit` and gets the whole module, the editor gets `PhysicsBodyComponent` through the object
factory, and the Web / Android builds link the engine as one unit anyway. `Module.cmake` declares
`Source/` as engine sources and as a public engine include dir (`CMake/ToolKitModules.cmake`), and the
engine build picks them up from there.

The editor half lives in `Editor/` and is compiled into `Editor.exe` (`Module.cmake` declares it as
editor sources). It plugs in only through `Editor/Source/EditorApi.h`, from a static initializer, so no editor
source names the module: the `ShowPhysicsBodies` console command, the collision shape debug lines
(`RegisterDebugDrawFn`) and the *Add Component -> Physics -> Physics Body Component* entry
(`RegisterComponentMenuItem`).

```
Modules/CollideAndSlide/
  Module.cmake                  Engine sources, engine include dir, editor sources
  Source/
    ConvexHull.h/.cpp           Convex hull of a point cloud or a mesh
    ConvexShape.h/.cpp          Box, sphere, capsule and hull as support mappings
    ConvexCollision.h/.cpp      GJK distance, EPA penetration, convex sweep
    CollideAndSlide.h/.cpp      Scene gather, depenetration, sweep + slide move
    PhysicsBodyComponent.h/.cpp Static / kinematic body component and its shape
    CharacterController.h/.cpp  Velocity, gravity and jump on top of the solver
  Editor/
    CollideAndSlideEditor.cpp   Debug lines, ShowPhysicsBodies and the menu entry, through EditorApi.h
```

## Using it

1. **Mark what blocks.** Add a `PhysicsBodyComponent` to a static entity (editor: *Add Component ->
   Physics -> Physics Body Component*, `Motion = Static`). The default shape is `Bounds`, a box over the
   entity's own bounding box, so a level needs no per object sizing. `Mesh Hull` builds the convex
   hull of the mesh instead, `Mesh` collides with the mesh triangles themselves (concave parts
   included: an arch can be walked under, a room entered), and `Box` / `Sphere` / `Capsule` take their
   sizes from the component. A `Mesh` body outlines its bounds box in the editor.
   Selecting the entity draws the shape the solver tests as lines (green static, orange kinematic,
   grey disabled); `ShowPhysicsBodies 1` in the console draws every body in the scene, `0` goes back to
   the selection. A `Mesh` body also draws, in yellow, the triangles the solver actually handed to the
   narrow phase since the last frame (`CollideAndSlide::SetTriangleRecording`, which only the editor turns
   on), so a mesh collider shows its box plus the part of it a move really tested.
2. **Move something.** Either drive `CollideAndSlide::Move` directly, or give a kinematic body a
   `CharacterController`:

```cpp
ConvexShapePtr body = ConvexShape::MakeCapsule(0.3f, 1.35f, Vec3(0.0f, 0.675f, 0.0f));

CharacterController controller;
controller.Init(body, scene);
controller.SetSettings(settings);          // skin, slope limit, step offset, ...
controller.SetPosition(spawn);
controller.AddIgnoreId(self->GetIdVal());

// Once per frame:
controller.SetPlanarVelocity(desiredVelocity);
if (jumpPressed)
{
  controller.Jump(jumpSpeed);
}
controller.Update(deltaTime);
self->m_node->SetTranslation(controller.GetPosition(), TransformationSpace::TS_WORLD);
```

`controller.Update` applies gravity when the body is not standing on a walkable surface, integrates
the velocity, and hands the displacement to the solver. `GetVelocity()` afterwards is what actually
happened: a wall takes the blocked component away, a resting body has no vertical speed, a step is a
placement correction and never speed.

## The pieces

**ConvexShape** is a support mapping, so the five shape kinds share one intersection kernel:
`Support(direction)` answers with the farthest point along a direction. `MakeHullFromMesh` reads the
mesh client side vertices, builds the hull once, and falls back to the mesh bounding box for a mesh
that was flushed after upload. `MakeTriangle` returns a single triangle by value; it is the element
of a mesh collider and costs no allocation.

**Mesh colliders** read their triangles from `Mesh::GetTriangleBvh()`, a static triangle tree
(`ToolKit/Source/TriangleBvh.h`) the mesh builds on first use and shares between every entity that
draws it. The gather asks the tree for the triangles the swept bounds reach, in the entity's local
space, and hands each one to the solver as its own collider, so the kernel and the slide loop do not
know a mesh is involved. Two things are specific to a triangle: it has no inside, so a near contact
reads its normal from a query backed off along the motion rather than from EPA on a nudged overlap
(which picks a sideways exit near an edge), and a body with no client side triangles falls back to
its bounds box.

**ConvexCollision** is the narrow phase:

| Query | Algorithm | Used for |
|---|---|---|
| `ConvexDistance` | GJK, closest point and witness points | ground probes, sweep brackets |
| `ConvexPenetration` | EPA over a sampled hull of the Minkowski difference | depenetration, contact normals |
| `ConvexSweep` | conservative advancement on the GJK distance | the sweep of every slide step |

The sweep can not tunnel: each step advances by at most the current separation divided by the approach
speed along the separating axis. A move shorter than the tolerance is still swept: a grounded body
keeps a small downward speed after a step, and skipping its tiny moves let it sink into the surface
until the depenetration pushed it back out, which made it bob. A contact that the mover merely touches - the ground under a walking
body - is not reported as blocking, so the classic "resting on the floor" stall does not happen.

**CollideAndSlide** is the solver. It gathers the bodies the swept bounds reach from the scene
`AABBTree` (the BVH the rest of the engine uses), resolves a starting overlap, and then runs the
slide loop: sweep, advance to the contact minus the skin, project the leftover onto the contact
plane, repeat. A wall too steep to stand on does not carry the mover up it, a ledge within
`stepOffset` is stepped onto, and a walkable surface under the feet is reported as ground.

**PhysicsBodyComponent** marks static and kinematic bodies and owns their shape. Bodies come from
the entity itself, so a level is made solid by adding the component; `Motion = Kinematic` says that
code drives the body (a character), `Static` says it never moves.

**CharacterController** is the stateful layer: position, velocity, gravity, jump, ground state.

## Settings worth knowing

| Setting | Default | What it does |
|---|---|---|
| `skinWidth` | 0.01 | gap kept to surfaces; also the sweep tolerance |
| `maxSlopeAngle` | 50 | steeper surfaces are walls: not walkable, and no climbing them |
| `stepOffset` | 0.35 | ledge height the solver climbs; 0 disables stepping |
| `maxSlides` | 4 | contacts a single move may slide along |
| `groundProbeDistance` | 0.08 | how far below the body ground is looked for |
| `maxDepenetrationPasses` | 4 | passes that push a body out of geometry it starts inside |

## Verification

`Intermediate/collision_probe.cpp`, `Intermediate/collide_and_slide_probe.cpp` and
`Intermediate/collide_and_slide_scene_probe.cpp` are throwaway probes that check the kernel against
closed form answers (distances, MTV, hit fractions), the solver against hand made walls, ramps,
steps and drops, and the whole path - scene BVH, component shapes, controller - in a headless engine
boot. Build them against `BinDebug/libToolKitd.so` with the engine defines
(`-DTK_DEBUG -DTK_DLL_IMPORT -DTK_GL_3_0`); the module headers come from `Source/`.
