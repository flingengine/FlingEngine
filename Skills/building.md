# Building Fling Engine

## First-time setup

Run once per fresh clone (or after `external/` submodule updates):

```bash
./Init.sh    # Linux/macOS
Init.bat     # Windows
```

Both are thin wrappers around one platform-agnostic CMake script,
[`scripts/init.cmake`](../scripts/init.cmake) (run with `cmake -P`), so the setup
logic lives in one place. CI runs the same script to install Catch2. It does three
things, stopping at the first failure:

1. `git submodule update --init --recursive`: pulls all vendored deps under `external/`.
2. Builds and installs Catch2 locally to `external/Catch2/install`, in both Debug and
   Release (no `sudo` needed; `find_package(Catch2 3 REQUIRED)` in
   `FlingTests/CMakeLists.txt` needs this when `FLING_BUILD_TESTS` is ON).
3. Configures CMake into `build/` with default settings.

Arguments to `Init.sh` / `Init.bat` are passed through to the `build/` configure
(e.g. `./Init.sh -G Ninja -DCMAKE_BUILD_TYPE=Debug`). Arguments of the form
`-DFLING_INIT_<OPTION>=<value>` are options for the script itself:

| Option | Effect |
| --- | --- |
| `FLING_INIT_CONFIGS` | Catch2 configs to build (default `Debug;Release`) |
| `FLING_INIT_SKIP_SUBMODULES=ON` | Skip step 1 |
| `FLING_INIT_SKIP_TESTS=ON` | Skip step 2 and configure with `FLING_BUILD_TESTS=OFF` |
| `FLING_INIT_SKIP_CONFIGURE=ON` | Skip step 3 |

Change setup steps in `scripts/init.cmake`, not in the wrappers.

### Testing a fresh clone

The `fresh-clone` CI job runs `Init.sh` (in a clean Ubuntu container) and `Init.bat`
on a checkout without submodules, then builds and runs the tests. To run the Linux
one locally with Docker or Podman, from the repo root:

```bash
docker build -t fling-fresh-clone scripts/fresh-clone-test
docker run --rm -v "$PWD:/src:ro" fling-fresh-clone
```

It clones the checked-out branch of your repo, so only committed changes are tested.

Minimum compilers: GCC 13, Clang 16, or Visual Studio 2022, the oldest that CI
tests. CMake stops with an error on older GCC or Clang. On Ubuntu 22.04, install
`g++-13` or newer and configure with `CC=gcc-13 CXX=g++-13`.

Linux also needs system packages before this will configure cleanly (GLFW, Vulkan
headers, X11/Wayland dev libs): see the root [README.md](../README.md) for the
`apt-get` list, or `.github/workflows/build.yml` for the CI package list.

## Day-to-day builds

Reconfigure `build/` for the mode you want (this does **not** build; build
separately), e.g.:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug                                # debug
cmake -B build -DCMAKE_BUILD_TYPE=Release                              # release
cmake -B build -DCMAKE_BUILD_TYPE=Release -DDEFINE_SHIPPING=ON         # shipping
cmake -B build -DFLING_BUILD_TESTS=OFF                                 # no test executables, no Catch2 needed
```

Then build with your generator, e.g.:

```bash
cmake --build build --parallel $(nproc)   # $(nproc) uses all available CPU cores
```

There used to be `build-debug.sh`/`build-release.sh`/`build-shipping.sh` wrapper
scripts for the commands above; they were removed since CI and IDE tooling
(VS Code's cmake-tools extension) never used them and they only added an
indirection layer over a couple of CMake flags.

## clang-cl on Windows

clang-cl (LLVM's MSVC-compatible driver) builds the engine, Sandbox and tests.
Run the configure from a Developer Command Prompt, so that the MSVC headers,
libraries and the Vulkan SDK are found. Use a separate build folder:

```bat
cmake -G Ninja -S . -B build-clang -DCMAKE_BUILD_TYPE=Debug ^
  -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link
cmake --build build-clang
ctest --test-dir build-clang --output-on-failure
```

If clang-cl is not on `PATH`, give the full path to `clang-cl.exe` and
`lld-link.exe` (for example in `C:/Program Files/LLVM/bin`). The Catch2 install
from `Init.bat` links as it is. What the CMake files do differently for
clang-cl:

- No `/MP` (`ENABLE_MULTICORE` applies to cl.exe only).
- `-Wthread-safety -Werror=thread-safety`, as for Clang
  (`CMake/FlingTargets.cmake`).
- `/fp:precise` plus `/clang:-ffp-contract=off`, so floating point contraction
  is off as with MSVC and GCC.
- The Clang 16 minimum applies.

The work on this branch used clang-cl 20.1.8.

## Checking a Windows build from Linux

[`scripts/build-windows-local.sh`](../scripts/build-windows-local.sh) builds the
working tree with Microsoft's compiler under Wine, in Docker, to find compile and
link errors before CI does:

```bash
./scripts/build-windows-local.sh --accept-license   # first run: builds the image
./scripts/build-windows-local.sh                    # Debug, MSVC 2026
./scripts/build-windows-local.sh --toolset 2022 --config Release --test
./scripts/build-windows-local.sh --networking       # with FLING_WITH_NETWORKING=ON (other builds than shipping have NetCore anyway)
```

It needs Docker on an x86_64 machine, and says so if Docker is missing or not
usable. Output goes to `build/windows-msvc<year>-<type>/`. See `--help` for the
options. The toolchain comes from [msvc-wine](https://github.com/mstorsjo/msvc-wine).
`--accept-license` accepts Microsoft's
[Build Tools license](https://go.microsoft.com/fwlink/?LinkId=2086102), which
also means: do not push the image to a registry.

This does not replace CI. It builds with Ninja, not the Visual Studio generator,
does not cover MinGW, and Wine is not Windows, so treat `--test` results as a hint.

## Shaders

The build compiles GLSL shaders to SPIR-V. Do not commit `.spv` files (they are
in `.gitignore`), and do not compile shaders by hand. Configure finds
`glslangValidator` in the Vulkan SDK (`$VULKAN_SDK/Bin`) or on `PATH`. On Linux,
install `glslang-tools`. Set `-DFLING_GLSLANG_VALIDATOR=<path>` to use a
different one.

A target lists its shaders with `fling_add_shaders`
([`CMake/FlingShaders.cmake`](../CMake/FlingShaders.cmake)). Engine shaders are
listed in `FlingEngine/Graphics/CMakeLists.txt`. A game target can use it too:

```cmake
fling_add_shaders(Sandbox
    BASE_DIR     "${CMAKE_CURRENT_SOURCE_DIR}/Shaders"
    SOURCES      Shaders/Water.vert Shaders/Water.frag
    INCLUDE_DIRS Shaders/common
)
```

- Each source compiles to `build/Shaders/<path relative to BASE_DIR>.spv`.
  `FlingPaths::CompiledShaderDir()` gives the folder.
- `Water.vert` and `Water.frag` are one program, `Water`. `FlingShaderGen`
  (`Tools/ShaderGen`) reads its SPIR-V and writes the C++ header `Shaders/Water.h`
  (in `build/GeneratedShaders/<target>`, private to the target) and
  `build/Shaders/Water.program`, which the engine checks when it loads the program.
  A change inside `main()` keeps the header, so it compiles no C++.
- `fling_add_surfaces` does the same for the `.surface` files of materials. The Sandbox
  compiles every `Assets/**/*.surface`. The list is made at configure time, so configure
  again after you add one (a development build also compiles it when it runs).
- How to write and use shaders and surfaces: [`shaders.md`](shaders.md).
- A shader recompiles when its source, or a file it includes, changes.
- `Assets/Shaders` is always on the include path, so any shader can
  `#include "utils/Lights.h"`.
- Two targets that write the same `.spv` path are a configure error.
- `FlingShaderGen` runs on the build machine. A cross build runs it with
  `CMAKE_CROSSCOMPILING_EMULATOR`, or give a tool for the build machine with
  `-DFLING_SHADER_GEN=<path>`.
- In shipping builds, `CompiledShaderDir()` is `Shaders` beside the executable (the working
  directory of a shipped game). Copy `build/Shaders` there when you package a game.

## `DEFINE_SHIPPING`

`-DDEFINE_SHIPPING=ON` sets `FLING_SHIPPING`, used in first-party code to strip
dev-only paths:

```cpp
#ifdef FLING_SHIPPING
// shipping-only behavior
#else
// dev behavior, verbose logging, etc.
#endif
```

It also switches Asset paths from absolute (convenient for iterating without
reconfiguring) to relative, so a shipped executable is portable.

It also turns off `WITH_INPUT_RECORDING` (a PUBLIC definition on Core, 0 or 1).
Shipping builds then have no input recording or playback: no `InputRecorder`,
`InputPlayback` or recording file code, no "Recording + Playback" editor section,
and `--record-input` / `--replay-input` exit with code 3. A shipped game cannot be
driven by an input file. Guard code that uses them with `#if WITH_INPUT_RECORDING`.
`VirtualInputDeviceInterface` stays, because only code can make one.

It also turns off `WITH_DEV_TOOLS` (a PUBLIC definition on Core, 0 or 1): the
functions that let a tool control a running game from outside. Shipping builds then have
no `Remote` module, no `fling` tool and no world edits, and `--remote` exits with code 3.
Guard such code with `#if WITH_DEV_TOOLS`. See [`remote-control.md`](remote-control.md).

## `WITH_DEBUG_DRAW`

Debug shapes are compiled into Debug builds and not into Release builds. A project changes that with
`target_compile_definitions(Core PUBLIC WITH_DEBUG_DRAW=1)` in its `CMakeLists.txt`.
See [`Docs/debug-draw.md`](../Docs/debug-draw.md).

## `FLING_PROFILER`

`-DFLING_PROFILER=AUTO|ON|OFF` (default `AUTO`) decides whether the instrumented
profiler (`Profiler.h`, `--profile`) is built. `AUTO` builds it in every build except
shipping (`DEFINE_SHIPPING=ON`). `ON` builds it anywhere, for example to profile a
shipping build locally; `OFF` compiles it out of a dev build.

Code reads it as `WITH_PROFILER` (a PUBLIC definition on Core, 0 or 1). When it is 0
the macros and functions of `Profiler.h` do nothing, so game code needs no guard;
`--profile` and `--profile-capture` exit with code 3; and `FlingProf` is not built. Only
engine code that uses `Profiling/ProfilerBackend.h` needs `#if WITH_PROFILER`. The
configure output says what was chosen (`FLING_PROFILER=AUTO (enabled: ON)`). The link of
Sandbox then fails if the binary still has code of the profiler (GCC and Clang).
How to use it: [`profiling.md`](profiling.md).

## `FLING_PHYSICS_PROVIDER`

Picks the physics provider: `Jolt` (the default), `Bullet`, `None`, or a
provider of your own. Only the selected provider module and its library are
configured and compiled, so a Jolt build does not compile Bullet and a Bullet
build does not compile Jolt. `None` uses the null provider: bodies exist but
never move.

```bash
cmake -B build -DFLING_PHYSICS_PROVIDER=Bullet
```

Providers are found in the folders of `FLING_PHYSICS_PROVIDER_PATHS` (and always
`FlingEngine/`): a folder whose `CMakeLists.txt` calls
`fling_add_physics_provider(<Name>)`. A game adds its own provider by adding its
folder to that list. No engine change is needed. See "How to add a provider" in
[`Plans/physics.md`](../Plans/physics.md).

## `FLING_WITH_NETWORKING`

For a multiplayer game. OFF by default. ON puts the `NetCore` module (`Fling::NetCore`: sockets, transports, the
serializer, connections, streams and HTTP) in shipping builds too:

```bash
cmake -B build -DFLING_WITH_NETWORKING=ON
```

On Linux, `HttpClient` loads libcurl (`libcurl.so.4`, 7.66 or newer) when the first request is sent. The build does not need
it. Without it, a request fails with `HttpError::NotAvailable`.

With it OFF a shipping build has no `NetCore` target, so a single player game that ships has no network code. Builds
that are not shipping always have the module and its tests, because `Remote` (a dev tool) uses its sockets. Apart from
that, `Fling::GameStack` never contains it: a multiplayer game sets the option and links the module itself. The design is in
[`Plans/net-core.md`](../Plans/net-core.md).

## `WITH_CRASH_HANDLER_FLAG`

ON by default. It builds `CrashHandler` (Core), which `--unattended` uses to
stop crash dialogs and to print a stack trace (see
[`testing.md`](testing.md#headless-runs)). It has no cost until a crash: it
installs once at startup, and only with `--unattended`.

Configure with `-DWITH_CRASH_HANDLER_FLAG=OFF` to compile it out, for example
when a shipping title has its own crash reporter that must own the
unhandled-exception filter and signal handlers. Then `CrashHandler` functions do
nothing, Core does not link `dbghelp` on Windows, the `Unattended crash: ...`
tests are not added, and `--unattended` logs a warning that a crash can open a
dialog. Code reads the setting as `WITH_CRASH_HANDLER` (0 or 1), a PUBLIC
definition on Core.

## `FLING_BUILD_TESTS`

Controls whether the per-module Catch2 executables exist (`CoreTests`,
`ResourcesTests`, `EngineTests`, `GraphicsTests`, `PhysicsTests`,
`ApplicationTests`, and `SandboxExampleTests`). When OFF,
CMake does not look for Catch2 and does not add `FlingTests/`. It defaults to ON,
except for shipping builds (`DEFINE_SHIPPING=ON`) and when Fling is added to
another project with `add_subdirectory()`. Pass `-DFLING_BUILD_TESTS=ON` to test
a shipping build. Run them with `ctest --test-dir build` (see
[`testing.md`](testing.md)).

Like any CMake option, the value is cached in `build/` after the first configure:
switching `DEFINE_SHIPPING` on an existing build dir does not change it.

## CI reference

`.github/workflows/build.yml` is the ground truth for exactly what gets built and
with which flags across Linux GCC, Linux Clang, Windows MSVC (Debug + Release), and
Windows MSYS2 UCRT64 (MinGW-w64 GCC): check it if a build works locally but fails in CI, or vice versa.
