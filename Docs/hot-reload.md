# Hot reload of game code

Change a gameplay system or component, build one target, and the running game continues with the new code. The
entities, the singletons, the tick number and the play session stay.

## Use it

1. Start the game as usual, with a window. Hot reload is on.
2. Change a file in the game's gameplay code (`Sandbox/Gameplay/`).
3. Build only the game library:

   ```bash
   cmake --build build --target SandboxGame        # add --config <Debug|Release> for Visual Studio
   ```

The game sees the new build in 100 ms or less and loads it between two frames. The log and the editor's menu bar
say what changed, or why the reload was refused:

```
Hot reload. Tick 1432: 15 systems, Mover converted
```

A compile error changes nothing: there is no new library, so the game goes on with the old code. A refused reload
changes nothing too.

| Flag | Effect |
| --- | --- |
| `--hot-reload on\|off` | Look for new builds. On by default with a window, off in a headless run |
| `--hot-reload-at 50,120` | Reload right after these ticks, for tests. The ticks wait for the reload, so the run is the same every time. A refused reload ends the run with exit code 1 |

`-DFLING_HOT_RELOAD=AUTO|ON|OFF` decides at configure time whether it is built. A shipping build never has it.
Code reads it as `WITH_HOT_RELOAD` (0 or 1).

If the library is newer than the executable at startup, the game starts with the library's code. So a restart does
not go back to old code.

## What a change does

| Change | Result |
| --- | --- |
| The body of a system or a function | The new code runs |
| A system added, removed or renamed, or a new order | The schedule is built again. A schedule error refuses the reload |
| A registered field added, removed, renamed (`FormerNames`) or with a new type | Each value is converted by name. A new field gets its default |
| A component type added | Used from now on. Entities that need it (a required component) get it |
| A component type removed or renamed | Removed from the entities, or converted, by the same rules as a saved level |
| The kind, domain or storage of a type (for example component to singleton) | Refused: restart |
| An engine header or a build option | Refused: build everything and restart |
| An engine `.cpp` file | Not in the game library: build everything and restart |
| A shader or a `.surface` file | Not part of this: the renderer loads it again by itself ([`Skills/shaders.md`](../Skills/shaders.md)) |
| A new `.cpp` file in the game | Configure first (`cmake build`), then build the library |

## Rules for game code

- **Register each field.** A reload compares and converts components through reflection. A member that is not
  registered gets its default value when its component is converted. If the layout changes but the size and the
  registered fields stay the same, the reload cannot see it, and the bytes keep their old meaning.
- **The executable's own code must not use the game's component types.** The editor and `main` are not reloaded,
  so they read these components by reflection (`World::GetTypes`; see `SandboxEditor.cpp`).
- **A system's members do not stay.** Every system is a new object: the old ones get `OnDestroy` and the new ones
  `OnCreate`. Keep state in components and singletons. This is the ECS rule in any case.
- **The members of the `Game` class do not stay.** Set them again in `Game::OnHotReload`, which runs in place of
  `Init` and `OnStartGame`.
- **In Inline and Threaded play the frame side starts again.** Presentation components are made again from the
  next published tick, as at the start of play.
- **Use engine functions, not engine variables.** On Windows the library can call each engine function, but cannot
  read an engine variable or a static data member directly. That is a link error. The profiler macros work: a variable
  that a public header reads inline has `FLING_ENGINE_DATA` (`FlingLibExports.h`).
- **A new engine singleton** defines its `Get` in its `.cpp` file (see `Singleton.hpp`). With the default `Get`, the
  library would have an instance of its own.

## How it works

`fling_add_game_code` ([`CMake/FlingHotReload.cmake`](../CMake/FlingHotReload.cmake)) compiles the gameplay sources
once, into an object library. The executable links the objects, and so does a small library next to it
(`SandboxGame.so` or `.dll`). The library has no engine in it: its engine calls go to the functions of the
executable.

- On Linux the executable exports its symbols (`ENABLE_EXPORTS`) and links the engine modules whole, so a function
  that only new game code calls is there too.
- On Windows an import library made from the engine's object files names the executable. It does not come from the
  link of the executable, because Windows locks that file while the game runs.
- Windows needs the shared C++ runtime (`/MD`, the CMake default for MSVC, and the default in MSYS2). With
  `-static` the library has its own runtime, and the exit of a thread can wait forever.

`GameReloader` (Application) looks at `<library>.ready`, which the build touches after the link. It copies the library
to `HotReload/<process>.<count>/` next to the executable and loads the copy, so the next build can write the original. The
old libraries stay loaded: logs, type names and old systems can still point into them. Then it compares the engine
stamp, a hash of every public engine header and of the build options that `FlingEngineStamp.h` puts in both files.

`World::ReloadGame` (Engine) does the rest, in two parts:

1. On the side: register the new game, build its type registry and schedule, and compare its types with the running
   ones. An error stops here, and the running game did not change.
2. The commit: the game thread joins, the old systems end, the storage converts its columns, the new systems start, and
   the game thread starts again at the next tick.

A reload is deterministic. With the same code, the tick dump is byte for byte the same as in a run with no reload,
in each exec mode. The `Sandbox: hot reload` CTests compare it, and `FlingTests/Engine/HotReloadTests.cpp` tests the
conversions and the refusals.

A profile capture shows what a reload costs: `HotReload` is the whole of it, with `HotReload.Load` (copy and load the
library), `HotReload.Swap` and, in that, `HotReload.Migrate` (convert the storage). `HotReload.Poll` is the look for a new
build. See [`Skills/profiling.md`](../Skills/profiling.md).

## Limits

- A profile capture stores one order of the systems. If a reload changes the order while it records, `FlingProf
  check-order` can report errors that are not there. Start a new capture after the reload.
- Each reload keeps one more copy of the library in memory until the process ends.
- The Visual Studio debugger keeps the `.pdb` file of the library open, so a link can fail while it is attached. Detach it,
  or start without debugging.
- Input recordings and rollback do not know about a reload: a replay of a run in which the code changed is not the
  same run.
