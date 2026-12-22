# Profiler: capture sessions, counters and tools

Status: phases 1 to 5 are built. How to use them: [`Skills/profiling.md`](../Skills/profiling.md). Phase 6 (the GUI)
is not started. This plan keeps the reasons for the design.

## Goals

- Record a capture session of a running game: CPU time, call counts, frame times, GPU time, memory
  allocations, threads, and entity and component counts.
- Start and stop a capture at run time.
- Write files that an AI agent can load and read fast, so that it can find where time goes, make a
  change, and measure the change.
- Show that the systems of a frame ran in the correct order.
- Compile out fully. Shipping builds have no profiler code.
- Later: a GUI program that loads a capture and shows it.

Rule: no new third-party dependencies. Use the standard library, Vulkan, and what is already in
`external/` (json, ImGui, GLFW). Tracy was considered and rejected for this reason.

`AUTO` removes the profiler from shipping builds only. A CMake `Release` build keeps it: an off scope
costs one relaxed atomic load. This stays, because optimized builds are the ones to measure.
`-DFLING_PROFILER=OFF` removes it from any build.

## Design

### Recording

- Each thread writes to its own buffer. There is no lock on that path. A writer thread saves the buffers to disk.
- A scope is one event, written when it ends, with its start, length and depth. So the nesting is
  always right, and a scope that is open when the capture starts or stops is left out as a whole.
- When a buffer is full, events are dropped and counted. Each output file reports the count.
- The `Frame` and `Tick` scopes carry their number. What is inside them belongs to it.
- The profiler does not count its own allocations.

### Output

- `<name>.flingprof`: the full timeline, in a binary format with a version number. The header has the
  build type, the GPU and driver, the run settings, the level and the seed.
- `<name>.summary.json`: small; an agent reads it first. It has frame time percentiles, the top
  scopes by self time (the time not spent in child scopes), the worst frames with their largest
  scopes, allocations for each scope, and the counters.

### `FlingProf` command line tool

| Command | What it does |
|---------|--------------|
| `summary` | Print the summary of a capture |
| `frame N` | The scope tree of one frame, on each thread |
| `scope X` | The statistics of one scope over time |
| `diff A B` | Compare two builds. It takes several runs of each, so that noise is not reported as a gain |
| `check-order` | Compare the order in which the systems ran with the declared schedule |
| `export` | Write JSON that the Perfetto trace viewer opens. It adds no dependency |

The tool and the GUI use one loader: `Profiling/ProfileCapture.h` in Core. The summary is made with it too, by the
writer thread at the end of a capture.

## Phases

### Phases 1 to 5: built

The capture core and system timing, `FlingProf`, run-time control and counters, memory, and GPU time.

### Phase 6: GUI

- A separate ImGui program: a flame graph for each thread and the GPU, a frame time graph, counters,
  and a comparison of two captures.

## Risks

- **Cached command buffers.** `OffscreenSubpass` records a command buffer only when its draw list
  changes. Queries are part of the recording, so each command buffer has its own queries, and the
  start or stop of a capture makes it record again.
- **The memory hook.** The test executables already replace `operator new`, and two definitions do not
  link. Link the hook into the game executable only, and leave it out of ThreadSanitizer builds. It
  does not see direct `malloc` calls (drivers, C libraries). A `SHARED` module on Windows needs its own hook.
- **Determinism.** The profiler reads the wall clock, and nothing in the simulation may read the profiler.
- **Software GPU.** llvmpipe can check that GPU timing works. Its times say nothing about a real GPU.
