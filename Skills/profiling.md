# Profiling

How to time game and engine code, record a capture of a run, and compare two builds.
One rule first: measure a Release build. Debug is much slower for per-entity work.

## Add instrumentation

Include `Profiler.h` (Core). It is the whole public API, for game code too:

```cpp
#include "Profiler.h"

void PickTargetSystem::FixedUpdate(Context& ctx) const
{
    FLING_PROFILE_SCOPE("MyGame.PickTarget.Search");   // times the rest of the block
    FLING_PROFILE_COUNTER("MyGame.Targets", Count);    // one sample of a number
}
```

- Each ECS system has a scope with its `SystemInfo::Name` already. Add a scope only for a part of a system.
- The name is a string literal: `"Module.What"`. Scopes with one name add up.
- It works on any thread, in fixed rate systems too. The simulation cannot read anything back,
  so a capture does not change a tick (a CTest compares the state hashes).
- It needs no `#if`. With the profiler compiled out (`WITH_PROFILER` is 0, as in shipping builds) the
  macros are nothing, the value of a counter is not evaluated, and the `Profiler` functions do nothing.
- Cost, measured in a Release build: under 1 ns for a scope when the profiler is off, about 50 ns with `--profile`,
  80 to 160 ns in a capture. Do not put a scope inside a loop over thousands of entities: put it around the loop.
- To see the allocations of your game, call `fling_profile_memory( <target> )` in the CMake file of the
  executable, as `Sandbox/CMakeLists.txt` does.

## Record a capture

| How | What it does |
|-----|--------------|
| `--profile-capture <file>` | Records the run. Works with `--null-render`, `--offscreen` and a window |
| `--profile-frames 100:200` | With it: only frames 100 to 200 |
| `--profile-net` | Each capture of the run, also one that F9 starts, records the network too. See [The network](#the-network) |
| F9 | Starts a capture, and stops it. `[Engine] ProfileKey` in `EngineConf.ini` changes the key. The game gets the key too |
| GPU Options window (editor) | The Start profile capture button |
| `Fling::Profiler::StartCapture()`, `StopCapture()` | From code, on any thread |

With no file name, a capture goes to `Saved/Profiles/`. In a window, use `--play`: the editor runs no ticks.
The exit code of a run is 1 when `--profile-capture` was asked for and not made.

A capture is one file, `<name>.flingprof`, with every event in a binary format (`Core/src/Profiling/CaptureFormat.h`).
FlingProf reads it, and files that older builds made too. **Start with the summary**, which is small JSON text:

```bash
build/FlingEngine/FlingProf/bin/FlingProf summary <capture> --json
```

For a quick look with no file, `--profile` prints a table of all scopes at exit.

### The summary

| Field | What it has |
|-------|-------------|
| `run` | Build type, GPU, driver, level, seed, settings, and the commit when CMake configured the build |
| `frames`, `ticks`, `gpuFrames` | Count, average, p50, p95, p99 and max in ms. `frames` also has `perSecond` and `overTwiceP50` (hitches) |
| `scopes` | The 40 scopes with the most self time (the time not in a scope inside it), with calls and the allocations of the scope itself |
| `gpuPasses` | The same for the GPU |
| `worstFrames` | The 5 slowest frames, each with its 5 largest scopes |
| `threads` | For each thread: scopes, allocations, frees and bytes |
| `counters` | For each counter: first, last, min, max and average. `Ecs.*` and `Component.*` count entities, archetypes, chunks and components at each tick |
| `order` | The result of `check-order` |
| `network` | Only with `--profile-net`: what `FlingProf net --json` prints |
| `complete`, `droppedEvents` | `false`, or more than 0: the capture lacks something |

## FlingProf

`build/FlingEngine/FlingProf/bin/FlingProf`:

| Command | What it does |
|---------|--------------|
| `summary <capture>` | The numbers of a run, as tables. `--json` prints the JSON summary |
| `frame <capture> <N>` | Every scope of frame N, on each thread and the GPU |
| `scope <capture> <name>` | One scope: times, what is around it, and its times over the run |
| `net <capture>` | Bandwidth, latency and CPU time of the network. `--connection N`: of one connection. `--packets`, with `--from` and `--to` in ms: each packet. `--json` for scripts |
| `diff <a>... --vs <b>...` | Compare two builds. With the network in the captures: also KB/s, loss, round trips, waits and CPU time |
| `check-order <capture>` | Did the systems run in the order that the schedule declares? Exit code 0: yes, 1: no, 2: nothing to check |
| `export <capture> <out.json>` | A trace that <https://ui.perfetto.dev> opens |

## The network

```bash
build/Sandbox/bin/Sandbox ... --profile-capture /tmp/run --profile-net
build/FlingEngine/FlingProf/bin/FlingProf net /tmp/run.flingprof
```

From code: `Profiler::SetRecordNetwork(true)` before `StartCapture`. It needs a program that has a
`NetDriver`. The Sandbox has none yet, so its report is empty. To see a full one, run `NetCoreTests "[NetProfileExample]"`: a server with
16 clients on localhost.

It goes into the same file as the scopes, so one capture has the slow rendered frame and the packets of that moment: `frame N` ends with the command
that lists them. What `net` shows:

| Part | What it says |
|------|--------------|
| `traffic` | Packets and bytes, sent and received, by packet type, and what was received and not used, with the reason. The peak of one second |
| `what was sent` | For each stream: its share of the bandwidth, how much of it was sent again, how much was in lost packets, and the CPU time to write and to read it. Then the headers. Those of Fling include the padding of the handshake |
| `round trip` | Each measured round trip, without the time that the other side kept the ack |
| `wait to send` | From the stream that wrote into a packet until the packet left |
| `wait to read` | From the arrival of a packet until the game read it. Most of it is the wait for the next sim frame |
| `CPU time` | For each thread, in ms per second: the streams (write and read the data), the socket calls, and the rest, which includes the cost of the recording. Threads with one name are one row (`x16`) |
| `connection` | For each connection, for the time that it lived: bandwidth, loss, ping, jitter and send budget. Then why it ended, and how many packets had no ack at that time |
| The last table | The same over the run, in 20 parts |

- `net <capture> --packets` has one line for each packet: its time, connection, type, number and size, what each stream put in it, and what
  became of it (delivered, lost, read by the game, or refused and why). `export` puts the same packets into the Perfetto trace, as marks on
  a line for each connection, and the traffic, the ping and the jitter as curves.
- To see what one player costs: `net <capture> --connection N`. It has no CPU times, because one call works for several connections.
- Packets of the handshake have connection 0, so the connections do not add up to all of the traffic. `NetStats` leaves them out
  too, and also the packets that were refused. A host name that was not found makes no packet, so it is not in the capture.
- `export` makes a large file, and needs much memory: 33 MB for 10 s of 16 clients. Export a short capture (`--profile-frames`).
- Bytes count 28 for the IP and UDP headers of each packet, as the send budget does. Over IPv6 the real number is 48.
- To make the traffic smaller: look at the stream with the largest share first. A large share of headers means many small packets.
  Much `again` and little `lost` means that data is sent again too early.
- The file has no addresses of players, because people give captures to others. A connection is a number.
- It is about 11 bytes in the file for each event, and a packet has 4 to 6. 16 clients at 60 sends per second make 400 KB per second, for both ends together and with the scopes. The cost in
  time was smaller than the noise between two runs.
- `ProfilerBackend::RecordNetwork` and `Profiling/NetProfile.h` are what NetCore calls. A scope counts as CPU time of the network when its name starts
  with `Net`.

## Find and check an optimization

1. Record the build as it is, 3 times or more, with the same seed and frames:

   ```bash
   for i in 1 2 3 4 5; do
     build/Sandbox/bin/Sandbox --null-render --unattended --seed 1 --frames 600 --exec direct \
       --profile-capture /tmp/before$i
   done
   ```

2. Read `scopes` and `worstFrames` in a summary. Look at a slow frame with `FlingProf frame`.
3. Make the change, build, and record `/tmp/after1` to `/tmp/after5` the same way.
4. `FlingProf diff /tmp/before*.flingprof --vs /tmp/after*.flingprof`

`diff` reports a number only when it changed by 5% or more, by 1% of the frame or more, and more than the noise
between the runs (Welch's t-test at 99.9%). With fewer than 3 runs of a side it says `maybe`: do not trust one run.
Nothing else must use the machine while you record: a load that comes between the two sets is not noise that the
test can see. `--exec direct` runs everything on one thread, so its numbers move less.

## What to know

- A frame is the `Frame` scope: one iteration of the main loop on the main thread. A tick is the `Tick` scope,
  on the game thread in threaded play. There can be more frames than ticks.
- With a frame cap or VSync a frame has waits in it: `Frame.LimiterWait`, `Vk.QueuePresent`, `Vk.Acquire`. To compare
  frame times in a window, use `--max-fps 0 --vsync off`.
- `Audio.DeviceWait` is the audio thread that waits for the device. The cost of the sound is in `Audio.Block`
  ([`audio.md`](audio.md#measure-the-cost)).
- `Vk.WaitForGpu` long: the frame waits for the GPU. Look at `gpuPasses`.
- GPU times need a driver with timestamps. `run.gpuClock` says how they are placed on the CPU time line:
  `calibrated`, or `estimated` when the driver has no `VK_EXT_calibrated_timestamps` (the lengths are
  right, the start times can be some milliseconds off). llvmpipe is a CPU: its times say nothing about a GPU.
- A pass starts when the GPU has finished the work before it, so the passes do not overlap.
- To start or stop with F9 or the flags gets the GPU times of every frame. `Profiler::StopCapture` from code does
  not wait for the GPU, so the last two frames have none.
- The allocation numbers count `operator new`, not direct `malloc` calls. Sanitizer builds have none.
- `droppedEvents`: a thread recorded faster than the writer could save. Record fewer scopes.

## In the engine

- `Profiling/ProfilerBackend.h` (names from data, frame and tick numbers, GPU passes, declared orders) is
  for engine modules, and `Profiling/ProfileCapture.h` (the loader, summary, diff) is for tools. Game code uses neither.
- Each thread writes to its own buffer, with no lock. One thread, `Profiler`, moves the buffers to the file every 2 ms.
- A GPU pass is a label: `CommandBuffer::BeginLabel` and `EndLabel` (`GpuProfiler`). A pass that keeps its recorded
  command buffer for many frames records it again when `GpuProfiler::IsOn` changes, as `OffscreenSubpass` does.
- A build with the profiler compiled out checks its binary for profiler symbols after the link
  (`fling_check_compiled_out`), and fails if there are any.
- The file has a version. `CaptureFormat.h` says how to change the format so that old files still load, and
  `FlingTests/Core/Data` has a capture of each version, which a test loads.
