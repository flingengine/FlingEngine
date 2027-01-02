# Architecture / where things live

This is orientation for today's layout, not a design doc. The engine is
mid-way through an in-progress module split (Core/Resources/Engine/Graphics/
Application/Editor as separate CMake targets): the rules below hold regardless of how far that
split has progressed. Read [`adding-modules.md`](adding-modules.md) before
touching CMake targets or cross-folder includes.

## Today

- `FlingEngine/Core`: the `Core` module (`Fling::Core`, built with
  `fling_add_module()`): platform macros, logging, math, memory, timing,
  `FlingPaths`, the platform-independent `Input` class, launch support
  (`LaunchOptions`, `ExitCode`, `CrashHandler`), `DynamicLibrary`, the thread
  layer, and sync types (`Mutex`, `SharedMutex`, `SpinLock`,
  `ConditionVariable`, `Semaphore`, `Event`). The sync types are annotated for
  Clang `-Wthread-safety`.
  `DynamicLibrary` is the only code that calls `LoadLibrary` or `dlopen`.
  `Open` does not check a signature. `OpenSigned` checks Authenticode on
  Windows and resolves a bare name in System32, then the executable directory.
  Linux `OpenSigned` calls `Open`.
  Core includes and links no other engine module, and it does not depend on
  Vulkan. Its include path enforces that.
  `WITH_IMGUI`, `WITH_EDITOR`, `WITH_CRASH_HANDLER`, and `FLING_SHIPPING` are PUBLIC definitions on
  Core, so every target sees them.
- `FlingEngine/NetCore`: the `NetCore` module (depends on Core only): IP addresses,
  UDP and TCP sockets, host lookup, transports, the serializer, connections (`NetDriver`),
  streams and `HttpClient`. It does not know what an entity, a component or a sim frame is. Only `.cpp` files in `src/Platform/` include OS headers. Shipping builds have it only
  with `FLING_WITH_NETWORKING=ON`. Other builds always have it, because `Remote` uses its sockets.
  A game that needs it links it: `Fling::GameStack` does not give it. See
  [`Plans/net-core.md`](../Plans/net-core.md).
- `FlingEngine/Resources`: the `Resources` module (depends on Core): config
  files, JSON, file loading, `ResourceManager`. GPU resources (`Texture`,
  `HDRImage`) live in Graphics.
- `FlingEngine/Engine`: the `Engine` module (depends on Core and Resources):
  the foundational world layer. `World`, `Level`, the `Game` base class,
  cameras, `Transform`, and the component type registry. It cannot include
  Graphics, Editor, or Application headers. Actual gameplay systems (AI,
  abilities, ...) do not go here: they get their own modules that depend on
  Engine. The name `Gameplay` is reserved for those.
- `FlingEngine/Physics`: the `Physics` module (depends on Core and Engine): the
  part of physics that gameplay sees (`RigidBody`, `Collider`, the request queue,
  `ContactEvents`, the fixed step clock) and the `PhysicsProvider` interface. It
  has no physics library in it. The `Physics.Step` system calls `Physics::Tick`. It cannot
  include Graphics headers.
- `FlingEngine/PhysicsJolt`, `FlingEngine/PhysicsBullet`: provider modules
  (depend on Physics), made with `fling_add_physics_provider(<Name>)` and
  registered with `FLING_IMPLEMENT_PHYSICS_PROVIDER`. Each one links its library
  (`external/JoltPhysics`, `external/bullet3`) PRIVATE and has no public
  headers. Only the one picked by `FLING_PHYSICS_PROVIDER` is configured and
  compiled. A game can add its own provider folder the same way. See
  [`Plans/physics.md`](../Plans/physics.md).
- `FlingEngine/AudioCore`: the `AudioCore` module (depends on Core and Resources):
  sound files and their decoders, the mixer, the audio thread and the platform
  devices. It knows no world, entity or component. dr_libs and stb_vorbis stay
  private to it.
- `FlingEngine/AudioGame`: the `AudioGame` module (depends on AudioCore and Engine):
  the sound API of gameplay (components and systems), and `AudioScene`, which turns
  the components into voices of AudioCore. Only Application drives it. Engine and
  Graphics never include the headers of the two. See [`audio.md`](audio.md).
- `FlingEngine/Graphics`: the `Graphics` module (depends on Core, Resources, and
  Engine): the Vulkan renderer, window, GPU resources, render components
  (`MeshRenderer`, lights), and the GLFW input backends (`GlfwInput`,
  `GlfwInputDeviceInterface`, keycodes). Developer UI plugs in through `IDebugUI`, so
  Graphics never includes Editor headers. Include Vulkan only through
  `FlingVulkan.h` (`VK_NO_PROTOTYPES`). Add every new `vk*` call to
  `VulkanFunctions.inl`. `VulkanLoader` loads those pointers with
  `DynamicLibrary`. Graphics links `Vulkan::Headers` and does not link the
  Vulkan loader.
- `FlingEngine/ShaderReflect`: the `ShaderReflect` module (depends on Core and
  Resources): SPIR-V to a `ProgramDesc`, the C++ header generator, and `.surface`
  files. The only code that includes SPIRV-Cross. `Tools/ShaderGen` (the build tool)
  uses it, and Graphics links it in development builds only, for live shader changes.
  See [`shaders.md`](shaders.md).
- `FlingEngine/Remote`: the `Remote` module (depends on Engine, and PRIVATE on NetCore): the server of
  `--remote`, its client, and the commands for the world. Graphics and Application link it
  PRIVATE, and each module registers its own commands. `FlingEngine/FlingCli` is the `fling`
  tool. Shipping builds have neither. See [`remote-control.md`](remote-control.md).
- `FlingEngine/Application`: the `Application` module (depends on Engine and
  Graphics): the top-level startup layer. `Engine.h`/`Engine.cpp`
  (`Engine::Run`, the main loop) and `FlingEngine.h`. It boots a game client,
  server, test, or editor application. Only a game's `main()` includes it. The
  main loop does not need `VulkanApp`: under `--null-render` it makes no window
  and no GPU device (see [`testing.md`](testing.md#headless-runs)).
- `FlingEngine/Editor`: the `Editor` module (depends on Engine and Graphics):
  `BaseEditor` and its panels. A leaf: built only when `WITH_EDITOR_FLAG` is ON,
  and only editor builds link it.
- Games link `Fling::GameStack` (every module except Editor). Editors link
  `Fling::EditorStack` (`GameStack` + Editor).
- `Sandbox/`: the sample game + editor, one executable today. It links
  `Fling::EditorStack` when the editor is on and `Fling::GameStack` when it is
  off. Its `main()` picks `Engine::Run<Game, Editor>` or `Engine::Run<Game>`
  with `WITH_EDITOR`. Separate game and editor targets come with
  [`Plans/project-model.md`](../Plans/project-model.md).
- `FlingTests/`: Catch2 tests, one executable per module that owns tests
  (`CoreTests`, `ResourcesTests`, `EngineTests`, `PhysicsTests`,
  `AudioCoreTests`, `AudioGameTests`, `GraphicsTests`, `ShaderReflectTests`, `RemoteTests`, `ApplicationTests`). Each links only
  `Fling::<Module>`. Editor has none. See [`testing.md`](testing.md).
- `external/`: vendored third-party dependencies (submodules). Never modified.
- `scripts/`: repo tooling (`check_comment_style.py`, the one-time
  `migrate_doxygen_comments.py` migration).
- `CMake/`: CMake helper modules: `FlingModule.cmake` (`fling_add_module`),
  `FlingTargets.cmake` (`fling_configure_target` and friends, shared settings
  for every first-party target), `FlingExternals.cmake` (`FlingExt::*` targets
  for header-only third-party libraries: link these instead of adding
  `include_directories()`).

## Rules that hold regardless of the module-split's progress

- The Engine module (`Transform`, `Camera`, `World`, `Game`) must not include
  Graphics headers (`MeshRenderer.h`, Vulkan-facing types). Graphics may include
  Engine. Gameplay modules (AI, abilities, ...) depend on Engine, never on Graphics.
- Editor is a leaf: Application and Graphics must not include `BaseEditor` or any
  Editor header. If you find yourself adding such an include, that's a bug:
  look for the debug-UI hook pattern instead of a direct include.
- Don't add a new module folder or CMake target on a whim: per-module PCH and
  git submodules per engine system have already been considered and rejected
  for this project. The how-to (including a UI module example) is
  [`adding-modules.md`](adding-modules.md).
