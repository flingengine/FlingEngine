# Debug shapes

Wireframes in world space over the lit frame, for volumes that have no mesh: physics colliders
now, trigger volumes later. Issue #144. A visible edge is solid, and an edge behind a mesh is faint (hidden for the selected entity).

## Turn it on

| How | What |
| --- | --- |
| Editor, select an entity | Its collider, in orange, also when the settings below are off. The parts behind a mesh are hidden. Works in edit and in play |
| Editor, menu Debug Draw | The checkbox All colliders: every collider, in green. Works in edit and in play |
| `--draw-colliders on\|off` | Run setting. Off by default. Works with `--offscreen --screenshot` |
| `[Engine] DrawColliders` | The same, in `Config/EngineConf.ini` |

## Builds without debug shapes

`WITH_DEBUG_DRAW` is 1 or 0, in every module. When it is 0, none of this is compiled: no component, function, system,
render pass or menu, and `Collider` is not copied each tick. Put your own drawing code inside
`#if WITH_DEBUG_DRAW`, and also the `#include` of a system that draws.

The default is 1 in Debug and 0 in every build with `NDEBUG` (Release, RelWithDebInfo, shipping). To have debug shapes in
the Release build of a project, define it in the `CMakeLists.txt` of the project (`0` removes them from Debug):

```cmake
target_compile_definitions(Core PUBLIC WITH_DEBUG_DRAW=1)
```

Define it on `Core` as `PUBLIC`, so every module gets the same value: the layout of `World` depends on it. The default is
in [`WithDebugDraw.h`](../FlingEngine/Core/inc/WithDebugDraw.h). Include that header in each file that reads the define,
because an undefined macro is 0 without a warning. The link of the Sandbox fails if a build without debug shapes still
has their code (`fling_check_compiled_out`; not with MSVC, and not in Debug).

## How it works

1. `World::SetDebugDraw` holds the settings. The world writes them to the singleton
   `DebugDrawSettings` before the frame systems run.
2. A frame system in `Order::Presentation` reads the components and adds shapes to the singleton
   `DebugLines` with `DebugDraw::Line`, `Box` or `Sphere`
   ([`DebugDraw.h`](../FlingEngine/Engine/inc/DebugDraw.h)). For colliders it is
   `Physics.DrawColliders`. It uses the drawn position, between two ticks
   (`Interpolate::DrawnWorld`), so a shape stays on its mesh.
3. `Graphics.PublishSnapshot` moves the lines to `RenderSnapshot::DebugLines`. A shape lasts one frame.
4. `DebugLineSubpass` draws each line as a quad (`Assets/Shaders/DebugDraw/`), with a width in pixels.
   The fragment shader compares its depth with the depth of the G-buffer.
   It is an engine program ([`Skills/shaders.md`](../Skills/shaders.md)), so a saved change of its
   shaders is used while the editor runs.

Debug shapes are presentation, not simulation state: no tick can read them, and the state hash is
the same with them on or off. The CTest `Sandbox: offscreen debug draw`
(`FLING_TEST_OFFSCREEN=ON`) checks that.

## Color and thickness

Each shape takes a `DebugDraw::Style`. A field that you leave out keeps its default (white, 2 pixels).

```cpp
constexpr DebugDraw::Style Trigger{.Color = glm::vec4(1.0f, 0.5f, 0.0f, 1.0f), .Width = 4.0f};
DebugDraw::Box(lines, world, halfExtents, Trigger);
```

| Field | What |
| --- | --- |
| `Color` | Red, green, blue and opacity, 0 to 1 |
| `Width` | The thickness of the lines in pixels, the same at every distance |
| `HiddenOpacity` | The opacity of the part behind a mesh: 0 hides it, 1 draws it on top |

## Cost

In a profile ([`Skills/profiling.md`](../Skills/profiling.md)):

| Name | What |
| --- | --- |
| `Physics.DrawColliders` | The system. `Physics.DrawColliders.Sort` is the part that puts the entities in order |
| `DebugLines.Draw` | The copy of the lines to the GPU buffer, and the draw command |
| `Debug lines` (GPU pass) | The time on the GPU |
| `Render.DebugLines` (counter) | The number of lines in each frame |

## Draw a new kind of volume

For example a trigger volume:

1. Add a flag to `DebugDrawSettings`, and a checkbox to the menu Debug Draw
   (`BaseEditor::DrawFileMenu`, through `RunControls`).
2. Copy `DrawCollidersSystem`, read your component in place of `Collider`, and select another color.
   It also draws `DebugDrawSettings::Selected`, the entity that is selected in the editor.
3. Two systems that write `DebugLines` need an order. Include `PhysicsSystemsFwd.h` and add
   `.After = SystemOf<DrawCollidersSystem>` to the `SystemInfo`.
4. Keep the sort by entity. The order of a query is not the same in every exec mode, and lines
   that overlap are blended in the order that they are added.
5. Put the system and its registration inside `#if WITH_DEBUG_DRAW`: a component that a frame system reads is copied
   each tick.

The render pass does not change. A new shape is a function in `DebugDraw.cpp` that adds lines.

## Not built yet

Shapes from a tick (with a duration), filled faces, and text in the world.
