# AGENTS.md

Guidance for AI coding assistants working in this repository. 
This file is the entry point: read it first. Topic-specific
detail lives under [`Skills/`](Skills/) and is linked from the relevant section below.

## Read before you write code

Before you write or change gameplay or engine C++, read
[`Docs/agent-guide.md`](Docs/agent-guide.md). It has the ECS rules, the recipes
(add a component or a system, order two writers) and the traps, so you do not
have to work them out from the source. If the code and the guide differ, the
code is correct.

## What this project is

Fling Engine is a cross-platform Vulkan game engine in C++, currently built as one
CMake project with engine modules under `FlingEngine/` (Core, Resources, Engine, Graphics,
Application, Editor, ...), a `Sandbox` game/editor, and per-module Catch2
test executables under `FlingTests/`. See the root [README.md](README.md) for the project pitch and
platform setup (Vulkan SDK, GLFW, etc.).

## Build

- First time in a fresh clone: `./Init.sh` (Linux) / `Init.bat` (Windows). Both are
  thin wrappers around `scripts/init.cmake`, which pulls git submodules, builds/installs
  Catch2 locally, and configures CMake into `build/`. Change setup logic there, not in
  the wrappers.
- Day to day: reconfigure `build/` for the mode you want, e.g.
  `cmake -B build -DCMAKE_BUILD_TYPE=Debug`, then build with your generator
  (e.g. `cmake --build build --parallel`).
- `-DDEFINE_SHIPPING=ON` strips dev-only code gated behind `#ifdef FLING_SHIPPING`.
- `-DFLING_WITH_NETWORKING=ON` (OFF by default) keeps the `NetCore` module in shipping builds. Other builds always
  have it, because remote control uses its sockets.
- The build compiles shaders to `build/Shaders` (`fling_add_shaders`). Do not
  commit `.spv` files. It also generates the C++ side of each shader program.
  Shaders, `.surface` files (the look of a material) and live changes to both:
  [`Skills/shaders.md`](Skills/shaders.md).
- Full detail: [`Skills/building.md`](Skills/building.md).

## Tests

- Tests use Catch2 3. Each module that owns tests has an executable
  (`CoreTests`, `ResourcesTests`, `EngineTests`, `GraphicsTests`, `PhysicsTests`,
  `AudioCoreTests`, `AudioGameTests`, `NetCoreTests`, `RemoteTests`, `ApplicationTests`, `EditorTests`) built from `FlingTests/<Module>/`. Each links only that module.
  `SandboxExampleTests` (`FlingTests/SandboxExample/`) tests the Sandbox look
  camera and stasis; it links `Fling::Engine` and compiles those Sandbox systems.
- Run them with CTest, e.g. `ctest --test-dir build` (add `-C <Debug|Release>` for
  Visual Studio). That runs every `TEST_CASE` plus the isolation tests. On Linux
  one executable is `./build/FlingTests/bin/<Module>Tests` (for example
  `./build/FlingTests/bin/CoreTests`). The `FLING_BUILD_TESTS` CMake option
  controls whether these executables exist.
- Run the game with no window and no GPU:
  `Sandbox --null-render --unattended --frames 120 --seed 1`. It exits with
  `0` success, `1` failure, `2` crash, or `3` bad arguments. Use `--unattended` for
  every run with no human present, so that a crash cannot open a dialog.
- Play runs threaded (a game thread for the ticks) at a fixed 30 Hz, with the
  main thread's frames capped at the monitor's refresh rate (no cap headless).
  `--exec direct|inline|threaded`, `--sim-hz N`, `--max-fps N` (0: no cap),
  `--vsync on|off` (on by default), `--interpolation on|off` (on by
  default), `--frustum-culling on|off` (on by default) and
  `--occlusion-culling on|off` (on by default) and `--gpu-blend on|off` (on by default;
  the GPU makes the matrix of a mesh between two ticks, and needs occlusion culling)
  override, as do `[Engine] Exec`, `SimHz`, `MaxFps`, `VSync`, `Interpolation`,
  `FrustumCulling`, `OcclusionCulling` and `GpuBlend` in
  `Config/EngineConf.ini`. A test that depends on a mode or a rate sets it. The
  startup log line `Run settings: ...` says each value and where it came from.
  The editor's GPU Options window (menu Windows; drawn in `--play` too) changes
  the rate, the cap, VSync, interpolation and frustum culling at run time.
  Detail: [`Docs/time-and-ticks.md`](Docs/time-and-ticks.md) section 2.
- See a run without a window: `--dump-state <file.json>` writes the simulation
  state as JSON at chosen ticks (works with `--null-render`), and `--offscreen
  --screenshot <file.png>` renders with Vulkan into offscreen images and saves PNG
  files (no window, no display; a software driver such as llvmpipe is enough).
  `--screenshot-blend 20:0.5` saves an exact blend point (tick 19 blended toward
  tick 20 by 0.5): the same pixels in every exec mode and at any frame rate.
  Prefer the state dump; use screenshots for rendering work. From C++ (any
  module, any thread): `Fling::Screenshot::Request(path, callback)` in
  `Screenshot.h`; the editor's GPU Options window has a Take screenshot button. Detail:
  [`Skills/testing.md`](Skills/testing.md#seeing-the-game-without-a-window).
- Sound: `--no-audio` runs with no sound device, `--volume 0.5` sets the master volume, and
  `--dump-audio <file.wav>` writes the sound of a headless run. Detail: [`Skills/audio.md`](Skills/audio.md).
- See where the time goes: add `--profile-capture <file>` to any run (it works with
  `--null-render`, `--offscreen` and a window), then run `FlingProf summary <file> --json`: frame, tick
  and GPU times, the slowest scopes and frames, allocations, and entity counts. `FlingProf`
  shows one frame, compares two builds (`diff`) and checks that the systems ran in the declared
  order (`check-order`). With `--profile-net` the capture has the network too, and `FlingProf net` shows bandwidth by
  stream, latency and CPU time. `--profile` only prints a table of scopes at exit. Every ECS system
  is timed; add `FLING_PROFILE_SCOPE("Name")` and `FLING_PROFILE_COUNTER("Name", Value)` from
  `Profiler.h` (Core) to engine or game code. Shipping builds compile it all out. Measure
  a Release build. Detail: [`Skills/profiling.md`](Skills/profiling.md).
- Look at and change a game while it runs: start it with `--remote`, then call the
  `fling` CLI (`fling status`, `entities`, `get`, `spawn`, `move`, `set`, `destroy`, `camera`,
  `screenshot`; `fling help` lists all). The game goes on in its window. A game
  adds its own commands with a `DevTool`. Detail:
  [`Skills/remote-control.md`](Skills/remote-control.md).
- Drive a headless run with `--replay-input <file>`. Agents can write their own
  `.input.jsonl` files. Format and flags: [`Skills/input-playback.md`](Skills/input-playback.md).
- Load a level other than `[Game] StartLevel` with `--level <file>` (relative
  to `Assets/`), for example `--level Levels/PhysicsTest.json`.
- Full detail, including how to add a new test file: [`Skills/testing.md`](Skills/testing.md).

## Coding style

- Style doc: [`Skills/coding-style.md`](Skills/coding-style.md): documentation
  comment conventions (no `@brief`, no `/*!`), enforced by
  `python3 scripts/check_comment_style.py`; include ordering (project `"..."`
  includes first, then `<...>` includes, each alphabetical).
- Layout/formatting is enforced by `.clang-format` at the repo root (run
  `clang-format`, not manual formatting judgment).
- Strings: `Name` is the default identifier, `StringView` the read-only text
  parameter, `DisplayText` the only type for text the player sees. Localization
  (string tables, plural forms, `--language`, `--loc-gather`, `--loc-export`,
  `--loc-import`) and the rules for strings in simulation code:
  [`Skills/strings.md`](Skills/strings.md). `python3 scripts/check_string_types.py`
  (run in CI) rejects `std::string` and `const String&` parameters.
- Applies to first-party code only (`FlingEngine/`, `Sandbox/`, `FlingTests/`).
  **Never edit code under `external/`**: it's vendored third-party code.

## Architecture / module layout

- Orientation for where things live today, and the in-progress module split
  (Core, Resources, Engine, Graphics, Application, Editor): [`Skills/architecture.md`](Skills/architecture.md):
  read it before restructuring includes or CMake targets.
- Adding a new CMake module (folder + `fling_add_module`, with a UI example):
  [`Skills/adding-modules.md`](Skills/adding-modules.md).
- Threads, thread IDs and names, and command queues to subsystem threads, with
  the rules that keep them out of the ECS: [`Skills/threading.md`](Skills/threading.md).
- Sound effects, music, pauses and volumes from gameplay code: [`Skills/audio.md`](Skills/audio.md).
- ECS components, systems, groups, and the schedule (how to write and test a
  system, the update-rate rules, `--dump-schedule`): [`Skills/ecs.md`](Skills/ecs.md).
  A tutorial for people, with a tested worked example (a component, a system,
  registration, a test, and the engine's own components):
  [`Docs/ecs-tutorial.md`](Docs/ecs-tutorial.md).
- System order reference (groups and `.In`, `.After`/`.Before` with
  `SystemOf<T>`, order headers, run order rules, every order error, reading the
  dump, schedule tests): [`Docs/system-order-api.md`](Docs/system-order-api.md).
  Why it is built this way and what broke on the way:
  [`Docs/update-order-design-notes.md`](Docs/update-order-design-notes.md).
- Input read by both update rates (the fixed tick's cut, `PendingInput`, the
  late poll, a frame side with no state): [`Docs/input-two-sided.md`](Docs/input-two-sided.md).
- The whole runtime model on a few pages (start here):
  [`Docs/architecture-overview.md`](Docs/architecture-overview.md). Ticks, the
  input rule, the tick ledger, state hash, rollback classes and hooks:
  [`Docs/time-and-ticks.md`](Docs/time-and-ticks.md). The game thread, the
  published copy, exec modes and the determinism tests:
  [`Docs/threading-model.md`](Docs/threading-model.md).
- Occlusion culling in the G-buffer pass (a two phase Hi-Z pass on the GPU, its CPU twin
  and tests): [`Docs/occlusion-culling.md`](Docs/occlusion-culling.md).
- Shadows of the sun and of point lights (`--shadows on|off`): [`Docs/shadows.md`](Docs/shadows.md).
- Debug shapes (wireframes of physics colliders with `--draw-colliders on` or the editor menu Debug Draw, and how
  to draw a new kind of volume): [`Docs/debug-draw.md`](Docs/debug-draw.md).
- Frame pipelining (the CPU records a frame while the GPU draws the one before: the fence at the start of the
  frame, the present thread, `FrameUploader`, `FrameSync` and `RetireList`, and the rules for a render pass that
  writes data each frame): [`Docs/frame-pipelining.md`](Docs/frame-pipelining.md).
- One self-contained guide to all of the above, written to be loaded as context
  by an AI coding agent: [`Docs/agent-guide.md`](Docs/agent-guide.md). The
  handoff for the original Fling authors (what changed since the first commit,
  migration, verification status, known limits):
  [`Docs/handoff-to-fling-authors.md`](Docs/handoff-to-fling-authors.md).

## Plans

[`Plans/`](Plans/) holds in-progress design docs. [`Skills/`](Skills/) holds only
established standards. When a plan's phase is done, move the rules it establishes
into `Skills/`.

- First slice of the ECS (Engine module): the `ISystem` lifecycle, component
  declarations, compile-time access checks, and the schedule built from them:
  [`Plans/ecs-systems.md`](Plans/ecs-systems.md). The full design, with the
  migration that replaced EnTT (Phases A to G are done; H is next):
  [`Plans/ecs-plan.md`](Plans/ecs-plan.md). The settled rules are in
  [`Skills/ecs.md`](Skills/ecs.md).
- ECS worlds and data ownership, features that add and remove systems at
  runtime, the end of the `Game` class, level streaming, and the editor (edit
  commands, edit and play worlds, editor-only systems):
  [`Plans/ecs-features.md`](Plans/ecs-features.md).
- Running ECS systems in parallel (stages, chunked fork/join, safety rules) and
  parallel level loading: [`Plans/ecs-parallel.md`](Plans/ecs-parallel.md).
- How game projects use the engine (project descriptor, Game/Editor/Server
  targets, headless runs, project tooling):
  [`Plans/project-model.md`](Plans/project-model.md).
- How agents and scripts run, test, and edit the engine (headless deterministic
  runs, input record and replay, scenario tests, command layer, CLI/Python/MCP):
  [`Plans/improve-ai-iteration.md`](Plans/improve-ai-iteration.md).
- Timing API and fixed-tick loop (tick sources, frame publishing for render
  interpolation and rollback): [`Plans/improve-time.md`](Plans/improve-time.md).
  What is built is in [`Docs/time-and-ticks.md`](Docs/time-and-ticks.md).
- How Graphics loads Vulkan at runtime with only the official SDK
  (`VK_NO_PROTOTYPES`, a function-pointer table, no import library), replacing
  the MSVC `/DELAYLOAD` fix: [`Plans/vulkan-loading.md`](Plans/vulkan-loading.md).
- Input events, the input thread, and per-tick input (timestamped event ring,
  readers, gamepad polling, input contexts, render-side look):
  [`Plans/improve-input.md`](Plans/improve-input.md).
- Lock-free `ThreadQueue` and `ThreadManager` (MPSC node queue, a slot table
  that the crash handler can read): [`Plans/lockless-threading.md`](Plans/lockless-threading.md).
- Work left on strings and localization (text rendering for right-to-left
  scripts, fonts, more number and date formats) and the reasons for the design:
  [`Plans/strings.md`](Plans/strings.md).
- Physics: the provider interface (Jolt by default, Bullet, or a game's own
  library, picked with `FLING_PHYSICS_PROVIDER`), components, the fixed step,
  determinism and rollback, the test level, and what is next:
  [`Plans/physics.md`](Plans/physics.md).
- Networking (`NetCore` is started, see the status in its plan; the rest is not): the goals, the headless server, decisions and the order of work:
  [`Plans/networking.md`](Plans/networking.md). Sockets, the packet protocol, streams and the serializer (`NetCore`):
  [`Plans/net-core.md`](Plans/net-core.md). Commands, prediction, rollback, replication and cheating (`NetGame`):
  [`Plans/net-game.md`](Plans/net-game.md).
- Profiler: what is built is in [`Skills/profiling.md`](Skills/profiling.md). The GUI, which
  is next, and the reasons for the design: [`Plans/profiler.md`](Plans/profiler.md).
- Live iteration (a designer and an agent in the running game): the missing features (picking,
  debug shapes, triggers, edit commands, remote control, hot reload), and which code is runtime,
  dev tools or editor: [`Plans/live-iteration.md`](Plans/live-iteration.md).
- Shader programs (done): why the C++ side of a shader is generated, and how surfaces were designed.
  The rules are in [`Skills/shaders.md`](Skills/shaders.md):
  [`Plans/shader-programs.md`](Plans/shader-programs.md).

## Contribution conventions

- Branching: feature branches off `main`, PR back into `main` when done and tested.
- **New capabilities are reachable from the `fling` CLI.** When you add an editor
  capability or an engine API that a person or a tool can use at run time, also
  register a command for it (in a `DevTool`) in the same pull request, so that agents and
  scripts can call it. If a command does not make sense, say why in the pull
  request. The rule and how to add a command:
  [`Skills/remote-control.md`](Skills/remote-control.md).
- Third-party code or data (a library in `external/`, a data file such as
  `Config/gamecontrollerdb.txt`): add it, with its license, to
  [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
- CI (`.github/workflows/build.yml`) builds on Linux (GCC/Clang) and Windows
  (MSVC/MinGW) and runs the per-module Catch2 tests via CTest plus the comment-style check on every PR:
  make sure changes pass locally first.

## For Claude Code specifically

`CLAUDE.md` at the repo root imports this file directly (`@AGENTS.md`), so there is
nothing Claude-specific to duplicate here.

This repo ships a committed `.claude/settings.json` that registers the
[flingengine/skills-marketplace](https://github.com/flingengine/skills-marketplace)
marketplace and enables three of its plugins:

- `fling-engine`: build/test/coding-style/module-architecture skills.
- `gameplay-architecture`: strict (Overwatch-style) ECS design skill.
- `rollback-netcode`: rollback / client-side prediction netcode expert agent.

Opening this repo in Claude Code and trusting the folder will offer to install them
automatically: no manual `/plugin marketplace add` needed.
