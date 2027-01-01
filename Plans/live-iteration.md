# Live iteration: a designer and an agent in the running game

Status: direction agreed, nothing is built. The choices marked "Proposed" are open for review.

A designer plays the game with an agent chat next to it. The designer pauses, points at the world, and asks for
a change. The change shows in the running game, with no restart. This plan lists the engine features that are
missing for that, and says which code is engine code and which is editor code.

It builds on these plans and changes two points in them:

- [`improve-ai-iteration.md`](improve-ai-iteration.md) section 5 (the command layer) and phase E.
- [`ecs-features.md`](ecs-features.md) section 6.1 (edit commands). **Change:** the edit commands and undo
  live in Engine, not in Editor, because an agent also uses them in runs with no editor.
- [`project-model.md`](project-model.md) phase P6 (shared library and hot reload).
- [`physics.md`](physics.md) next step 3 (triggers and ray casts). **Change:** triggers move up in the order.

## Decisions

1. **No scripting language.** Gameplay stays in C++. One system compiles in 2.4 s and links as a shared
   library in 0.03 s (RelWithDebInfo, GCC 13, 16 cores, `MoverSystem.cpp`). The full executable takes 4.9 s today.
   Loading a shared game library is not built, so the total time of a hot reload is not measured.
2. **Three speeds of change:** a value (instant), content (spawned live), code (hot reload).
3. **An edit that the designer asks for is kept.** It changes the running world and the authored level, and it
   can be undone. Changes that gameplay makes still reset on Stop.
4. **Designers have a compiler installed.**
5. **Meshes come from a curated library** first. Import and generation come later.
6. **Pointing always pauses the game.** The game owns the mouse during play, and a moving object is hard to click.
7. **An edit to an entity that gameplay spawned** changes the running entity. It has no authored copy, so the agent
   then offers to change what spawns it.

## Where code goes

Two groups, engine and editor, are not enough. An agent also works in headless runs, where no editor exists. So
there are three:

| Group | Test | Where | In a shipping build |
|-------|------|-------|---------------------|
| **Runtime** | A finished game can use it | Core, Engine, Graphics, Physics | Yes |
| **Dev tools** | An agent or a test needs it, with or without the editor | The same modules, behind a dev flag, and a new `Remote` module | No |
| **Editor** | Only a person at the window uses it | Editor | No |

Rule: **the editor and the agent are two clients of the same functions.** If an agent needs a function, it does
not go in Editor. A panel that has logic of its own is a sign that the logic is in the wrong place.

## What is missing

| Feature | Today | Runtime | Dev tools | Editor |
|---------|-------|---------|-----------|--------|
| Screen coordinates | None. The pointer is in window coordinates, and the camera divides it by the framebuffer size, which is wrong on a high DPI display | `ViewFrame` | | |
| Rays and bounds | `Aabb` and `Frustum` are in Graphics. No ray type | `Ray`, `Aabb`, intersection tests in Core | | |
| Pick a mesh | None. `Model` keeps its vertices on the CPU, and `MeshDrawItem::Key` is the entity | | `ScenePick` in Graphics | Click and hover |
| Ray casts for gameplay | None in the provider interface | Physics queries | | |
| Debug shapes | None. The old `DebugSubpass`, which nothing used, is deleted | | `DebugDraw`, and a pass in Graphics | Toggles, labels |
| Trigger zones | None. Every collider is solid | `TriggerVolume`, enter and exit events | Draws its shape | Resize handles |
| Game camera | A game sets only yaw and pitch (`CameraView`). FOV is a constant in `FirstPersonCamera`, and the debug camera owns the position | A camera component | | Fly camera |
| Edit commands, undo | None. Panels write the storage, and are read only in play | | Engine | Panels use them |
| Selection | A member of `WorldOutlinePanel` | | | One shared selection |
| Remote control | Done for Edit and play: `Remote` module, `fling` CLI ([`Skills/remote-control.md`](../Skills/remote-control.md)). Edits while paused, undo and `context` are missing | | The commands of the other rows | |
| Placement on a surface | None | Pure function in Engine | `spawn --on-surface` | Ghost preview |
| Fire, smoke | No particles, no transparent pass (emissive surfaces and glow are done) | Graphics, later | | |
| Hot reload | Shaders, surfaces and materials are done ([`Skills/shaders.md`](../Skills/shaders.md)). For C++: `DynamicLibrary` only | | Engine, Application | A status line |

## Design

### 1. Screen coordinates: `ViewFrame` (Engine, runtime)

A plain struct: the view matrix, the projection matrix, the camera position, the viewport in framebuffer pixels, and the window
size. It is a value for one frame, so a click uses the camera that drew the frame that the designer saw.

There are three spaces, and each has a name. A function takes or returns one of them, never "screen position":

| Space | Range | Used by |
|-------|-------|---------|
| `Window` | Points, origin top left | GLFW, `PointerX`, ImGui |
| `Pixel` | Framebuffer pixels, origin top left | Vulkan, screenshots |
| `View01` | 0 to 1, origin top left, y down | Agents, scripts, saved input. It does not depend on the resolution |

Functions: convert between the spaces, `RayThrough(view, point)`, and `Project(view, worldPosition)`, which also
says if the position is behind the camera. The Vulkan y flip is handled here and nowhere else.

An agent can then look at a screenshot and point at a position in it. The same functions serve a game: markers over
enemies, click to move, and aim.

### 2. Rays (Core, runtime)

`Ray`, and `Aabb` moved from `Graphics/inc/Frustum.h` to Core. Intersection tests for a box, an oriented box, a
sphere and a triangle, as pure functions with no engine state.

### 3. Two kinds of ray cast

They answer different questions, and must not be one function:

| | `ScenePick` (Graphics, dev tools) | `Physics::RayCast` (Physics, runtime) |
|---|---|---|
| Question | What does the designer see here? | What blocks this shot? |
| Tests against | Drawn meshes, in the blended pose of the frame | Colliders, at the tick |
| Used by | The editor and agents | Gameplay systems |
| Simulation may use it | **No** | Yes, deterministic |

`ScenePick` tests boxes first, then the triangles of the boxes that it hits. It returns the entity, the world position,
the normal and the distance. It needs no collider and no GPU readback, so it works with `--null-render`. It must also handle:

- the light spheres that `PublishSnapshotSystem` adds, whose keys are not entities;
- entities that draw nothing, such as triggers and lights: they give a pick shape, the same one that debug drawing uses;
- a click on empty sky: return the ray and no hit, and never invent a position.

### 4. Debug shapes: `DebugDraw` (dev tools)

- **Shapes:** line, arrow, box, sphere, capsule, axes, and text at a world position. Each has a color, a duration, and a
  depth mode.
- **Depth mode:** the default draws the visible part solid and the hidden part faint. A designer must see how far a
  trigger goes behind a wall.
- **Fill:** a faint fill with bright edges. Lines alone do not show which side is inside.
- **Two sources:**
  1. *From components.* A frame system reads `Collider` or `TriggerVolume` with the blended transform, and draws its
     shape. It moves smoothly, and it always shows the real size, because it reads the same data as physics.
  2. *From code.* A gameplay system calls `DebugDraw` in a tick. The shapes cross to the frame side in a
     publishable singleton (a queue cannot be published). Their duration is in ticks, so they stay during a pause.
- **Never simulation state.** The shapes are not saved and are not in the state hash. A test runs with drawing on and
  off and compares the hashes.
- **Rendering:** a new pass after the lighting pass. The lighting pass draws a full screen triangle and does not write scene depth, so the
  new pass must read the G-buffer depth. Wide lines are drawn as quads: 1 pixel is too thin on a 4K display. Offscreen
  screenshots include the shapes, so an agent sees them too.
- **`DebugSubpass` is deleted.** It does a different job and nothing makes one.
- Text uses the ImGui font and `Project`, in the editor overlay. Text in offscreen screenshots needs its own solution.

### 5. Trigger zones (Physics, runtime)

- A `TriggerVolume` component with a shape. It needs no `RigidBody`: today a body needs both `RigidBody` and `Collider`.
- `PhysicsBodyDesc` gets a sensor flag. Jolt and Bullet both support sensors.
- `TriggerEvents` has **enter** and **exit**. `ContactEvents` has only the contacts of this tick, so every system
  would have to find the edges itself.
- Enter and exit state is simulation state: it is hashed, and a rollback restores it.

### 6. Game camera (Engine, runtime)

A component with the FOV in degrees, near and far planes, and exposure, on an entity whose `Transform` is the camera position. The
renderer reads the active one. `FirstPersonCamera` becomes the editor's fly camera. FOV is then a reflected field,
like all others: the agent sets it, the editor shows it, the level saves it.

### 7. Edit commands (Engine, dev tools)

- One queue of commands: set a field, spawn, destroy, add or remove a component. Each keeps its before and after values.
- They apply between ticks and carry the tick, so a recording replays them. **While paused no tick runs,** so they
  must apply and publish a new copy without one.
- Each edit also changes the authored level. While playing, that is `World::m_PlaySnapshot`, a JSON document. The
  entity is found by `EntityGuid`. An entity that gameplay spawned has no authored copy: the result says so, and names the spawner if it is known (decision 7).
- An undo step is one request, not one field. "Add a campfire" undoes in one step.
- Errors name the field and the valid range.

### 8. Remote control (`Remote` module, dev tools)

The first slice is done, and its rules are in [`Skills/remote-control.md`](../Skills/remote-control.md): reads, edits
of the level in Edit and of a session in play, the camera and screenshots. `pick`, `selection`, `context` and the chat hook
wait for the steps before them.

An agent then built a level with it, and asked for more. Done: edits in Edit, `open`, `save`, `play`, `stop`, `pause`,
`step`, `batch`, `duplicate`, input, a view for a screenshot, `assets` and `log`. Still open from that list:

- Undo and redo (step 5), and one edit for every entity that a filter finds.
- Questions about space: what is at this point, what does this box touch (needs the ray cast of step 2 in Physics).
- A check of a level before a save (overlaps, names that two entities have), and "run until physics is at rest".
- Physics has no teleport. An edit makes a new body, which costs more than `SetPose` would.
- The sky and the ambient light are in the config, not in the level, so no command can set them for a level.

- JSON-RPC on a localhost socket, off by default, compiled out of shipping builds.
- `Remote` depends on Engine only. Graphics, Physics, Editor and the game **register** a `DevTool` with their
  commands (`pick`, `screenshot`, `selection`), so there is no dependency on them.
- The `fling` CLI is the first client. A Claude Code hook calls `fling context` and adds the result to each chat message:

```json
{ "tick": 1840, "paused": true, "level": "Levels/Arena.json",
  "click": { "view01": [0.62, 0.71], "entity": "Floor", "position": [4.1, 0.0, -2.3], "normal": [0, 1, 0] },
  "selection": ["Goal_A"] }
```

### 9. Editor code

What is left is small, and that is the aim:

- Click, box select and hover, which call `ScenePick`. A click that ImGui or the game takes does not pick.
- **Point mode.** During play the game owns the mouse, so a key pauses the game and frees the pointer (decision 6).
- One selection that every panel uses, drawn as an outline, and a marker at the clicked point.
- Move, rotate, scale and resize handles. A drag sends edit commands.
- A list of recent changes with undo, and toggles for each kind of debug shape.

## Order of work

| Step | Work | Done when |
|------|------|-----------|
| **1** | `Ray`, `Aabb` in Core, `ViewFrame` | Tests: project a point and cast a ray back, at several sizes and DPI scales |
| **2** | `DebugDraw` and its pass, shapes for `Collider` | An offscreen screenshot shows the colliders of `PhysicsTest.json`, and the state hash does not change |
| **3** | `ScenePick`, click, selection, marker | A click on a sphere selects it, and a headless test picks the same entity |
| **4** | Game camera component | FOV is a field in the editor and in the level file |
| **5** | Edit commands, undo, level write-back | An edit during a pause shows at once, stays after Stop, and replays |
| **6** | `Remote`, the CLI, the chat hook | **The first full demo:** pause, click, "put a cone here", then "make the FOV narrower" |
| **7** | `TriggerVolume`, enter and exit, its debug shape | The goal zone is visible, and a ball gives one enter event |
| **8** | Hot reload | "Score when the ball goes through the goal", with no restart |
| **9** | Transparency, particles, asset library (emissive materials and glow are done) | A campfire looks like a campfire |
| **10** | TODO: global illumination, so that emissive surfaces light the scene by themselves. It replaces the point lights of the `light` key of a `.mat` file (`EmissiveLight`), which are an estimate | Lava lights a wall with the color that its own shader gives |

Steps 1 to 4 are useful without an agent. Steps 2 and 4 do not depend on each other. The ray cast for gameplay is not in this order: nothing here
needs it.

## Risks

- **Published types.** A frame system that reads `Collider` makes it a published type, which costs a copy for each change.
  The debug systems must not be in shipping builds.
- **Hot reload.** `RegisterComponentType` keeps the function pointers of the first registration, so they point into the old
  library after a reload. They must be replaced, or the old library must stay loaded.
- **Large meshes.** `ScenePick` tests each triangle. Measure it before adding a tree.
- **An open port.** Any local program can use it. It needs a token for each session.

## Decided

- **Dev flag.** `WITH_DEV_TOOLS`, on in every build that is not shipping. `WITH_EDITOR` stays for the UI.
