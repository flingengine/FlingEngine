# Profiler: capture sessions, counters and tools

Status: not started. The first version (`Profiler.h`, `--profile`) is in the engine. This plan extends it.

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

## What exists today

| Data | Today | Missing |
|------|-------|---------|
| CPU time, call counts | About 20 scopes placed by hand; totals, average and max at exit | Simulation systems, a timeline, nesting, data for each thread and each frame |
| Frame rate | The average of the run, in the log | Percentiles and hitches |
| GPU time | Nothing (only the time the CPU waits for the GPU) | Timestamp queries |
| Allocations | A counter for tests (`FlingTests/Common/CountingNew.h`) | A hook for the whole game |
| Entities, components | `EntityStorage::EntityCount`, `Stats`, `Count` | Samples over time |
| Compile out | `FLING_PROFILER=AUTO\|ON\|OFF`; `WITH_PROFILER` is 0 in shipping builds | A CI check |
| Start and stop, output file | Nothing | Both |

`AUTO` removes the profiler from shipping builds only. A CMake `Release` build keeps it: an off scope
costs one relaxed atomic load. This stays, because optimized builds are the ones to measure.
`-DFLING_PROFILER=OFF` removes it from any build.

## Design

### Recording

- Each thread writes begin and end events to its own buffer, allocated before use. There is no lock
  on that path. A writer thread saves the buffers to disk.
- When a buffer is full, events are dropped and counted. Each output file reports the count.
- An event has the scope, the time, the thread, and the tick or frame number.
- The profiler's own memory does not go through `operator new`, so it does not count itself.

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
| `export --perfetto` | Optional: write JSON that the Perfetto trace viewer opens. It adds no dependency |

The tool and the GUI use one loader library.

## Phases

### Phase 1: capture core and system timing

- The event buffers, the writer thread and both output files.
- `--profile-capture <file>`, with an optional range of frames.
- One scope in `SystemRunner::RunSegments` times every ECS system, with its `SystemInfo::Name`. Today the
  game thread has no scopes, so simulation time does not show at all.
- Fix `Profiler::Register`: after 256 names, it silently adds each new scope to the last one's numbers.

Done when: a `--null-render` run writes both files, and every system that ran is in them.

### Phase 2: `FlingProf`

- The loader library and the commands above.

Done when: `check-order` fails on a capture with a wrong order, and `diff` of two sets of runs of one
build reports no change.

### Phase 3: run-time control and counters

- Start and stop with a key (F9 is proposed), an editor button and a C++ call.
- Samples of frame time, entities, components, archetypes, chunks, and drawn and culled meshes. The
  game thread samples the simulation storage, because it owns it during threaded play.

### Phase 4: memory

- Count allocations, frees and bytes for each scope and each thread, with a hook on global
  `operator new` and `operator delete`. Count Vulkan memory allocations at the `vkAllocateMemory` calls.

### Phase 5: GPU time

- Vulkan timestamp queries for each pass. Read them after the fence wait that starts each frame, so
  that the profiler adds no wait.
- Put GPU times on the CPU timeline with `VK_EXT_calibrated_timestamps` when the driver has it.

### Phase 6: GUI

- A separate ImGui program: a flame graph for each thread and the GPU, a frame time graph, counters,
  and a comparison of two captures.

## Risks

- **Cached command buffers.** `OffscreenSubpass` records a command buffer only when its draw list
  changes. Queries are part of the recording, so each command buffer needs its own queries, and the
  start or stop of a capture must make it record again.
- **The memory hook.** The test executables already replace `operator new`, and two definitions do not
  link. Link the hook into the game executable only, and leave it out of ThreadSanitizer builds. It
  does not see direct `malloc` calls (drivers, C libraries). A `SHARED` module on Windows needs its own hook.
- **Determinism.** The profiler reads the wall clock, and nothing in the simulation may read the profiler.
- **Software GPU.** llvmpipe can check that GPU timing works. Its times say nothing about a real GPU.

## Tests

- The state hash of a run is the same with a capture on and off, in every exec mode.
- Events from several threads keep their nesting and order. A full buffer reports what it dropped.
- A capture written and loaded again is the same. The loader rejects an unknown version.
- CI: a shipping binary has no `Fling::Profiler` symbols.
- Measure the cost of a scope when it is off and when it records, in a Release build.

## Open questions

- Is the Perfetto export worth having, or does the GUI come earlier instead?
- Which key starts and stops a capture?
