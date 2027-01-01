# Networking plan: overview

Status: `NetCore` is started ([`net-core.md`](net-core.md) has its status). The rest is not. Checked against `main` at `b5e8778` (2026-12-31).

This page has the goals, the modules, the headless server, and the order of work. The design is in two
pages:

- [`net-core.md`](net-core.md): the `NetCore` module. Sockets, addresses, the packet protocol, streams, the
  connection status and ping, serializer, HTTP.
- [`net-game.md`](net-game.md): the `NetGame` module. Commands, prediction, rollback, resimulation, replication, frame sync,
  command validation.

**Words.** A **sim frame** is one fixed step of the simulation. A **rendered frame** is one image. The engine's
code calls a sim frame a tick (`TickStamp`, `SimTime::Tick`), so names of code here do too.

## 1. The model in one paragraph

The server runs the only simulation that counts. A client sends its player's **commands** (small, one per sim
frame), and simulates ahead of the server with them, so the player feels no delay. The server checks each
command, runs it, and sends all clients the commands that it used. Each client runs those commands through the
same deterministic systems. When a command or a state from the server differs from what the client guessed,
the client goes back to that sim frame, corrects it, and runs the frames since again. Things that clients do not
simulate (AI, server-only rules) come as state.

## 2. Modules

```
 Core <------------ NetCore          sockets, packets, streams, bits, HTTP. No ECS.
  ^                    ^
 Engine <----------- NetGame ------> Physics (private)
  ^                    ^
 Application        the game (Sandbox) links NetGame only if it is multiplayer
```

| Module | Public deps | Must not see |
| --- | --- | --- |
| `NetCore` | Core | Engine, Graphics |
| `NetGame` | Engine, NetCore (and Physics, private) | Graphics, Application, Editor |

- **Engine never includes a network header.** What rollback needs in Engine (state history, a resimulation
  runner, command components) is about simulation, not networks. It is also useful with no network: a
  sync test, a killcam, a debugger that steps back.
- **Nothing is compiled for a single player game that ships.** A CMake option, `FLING_WITH_NETWORKING` (default OFF),
  guards `add_subdirectory(NetCore)` and `add_subdirectory(NetGame)`. Builds that are not shipping always have `NetCore`,
  because remote control, a dev tool, uses its sockets. `Fling::GameStack` does not contain them. A
  multiplayer game sets the option and links `Fling::NetGame`. CI builds both ways.
- Tests: the usual two isolation tests for each module, and one that a build with the option OFF has no
  `NetGame` target, and no `NetCore` target when it is a shipping build.
- **Who starts it.** The game owns a `NetSession` object and makes it in `Game::Register`. The session
  registers its systems and sets function hooks on the world, the same way the input source is set today
  (`World::SetTickInputSource`). The list of hooks is in [`net-game.md`](net-game.md) section 10. So Application needs no `#if` and no knowledge of networking.

## 3. The headless server

[`project-model.md`](project-model.md) already plans a `<Name>Server` target (its phase P5). Two things stop it
today:

| Blocker | Where | Fix |
| --- | --- | --- |
| Application links Graphics and calls `VulkanApp` directly | `Application/src/Engine.cpp` | Split Application: the startup, config, clock and loop go to a module with no Graphics (`AppCore`). Application keeps the window and the renderer |
| `--null-render` runs on a **virtual clock**, and a headless game thread does not wait (`GameLanePacing::AsFastAsPossible`) | `Docs/time-and-ticks.md` section 1, `Application/src/Engine.cpp` | A server needs the steady clock and `GameLanePacing::RealTime`. Add `--clock real`, the default with `--server`. The main thread then sleeps until there is work, and runs no frame systems |

Do it in two steps, so that networking does not wait for the split:

1. **`Sandbox --server --null-render --clock real`.** The same executable. Enough for all of the netcode work.
2. **`SandboxServer`**, which links `Fling::ServerStack` (AppCore, Physics and its provider, NetGame). A CTest checks
   that the binary does not link Vulkan or GLFW. A server has no `MeshRenderer` type, and level load
   logs a warning for each unknown component, so add a list of component names that a
   target ignores on purpose.

A server has no frame side, no local input, and one world per process. It logs JSON lines, exits with the engine's
exit codes, and shuts down cleanly on SIGTERM and Ctrl+C.

A **listen server** (a player who hosts) is not in v1. It is a server process and a client process on one machine.

## 4. Decisions

Settled by the request:

- Server authoritative, with client prediction and rollback.
- Mostly inputs on the wire. State for what players do not drive.
- Reliable UDP of our own. Not TCP.
- Each client simulates the other players from their relayed commands (confirmed 2026-12-31). A command that has not
  arrived is guessed with **input decay** ([`net-game.md`](net-game.md) section 4). A type of entity can choose state
  instead. The cost is CPU: most wakes resimulate. It suits up to about 16 players near each other (an estimate). This changes
  [`ecs-plan.md`](ecs-plan.md) section 1.5, which interpolates other players.
- No encryption in v1. It comes before the first public online release ([`net-core.md`](net-core.md) section 8), and the choice
  between our own code and a vetted library is made then. The library is safer; our own code follows the rule on
  dependencies.
- Replicated properties are sent as deltas ([`net-game.md`](net-game.md) section 8).

Confirmed on 2026-12-31:

- **What rolls back:** all simulated entities together, because bodies push each other and one body cannot replay alone. The server keeps the
  state history and sends only what changed, stamped with its sim frame. The client compares it with what it predicted for that frame, and
  runs again only if the difference is over a limit that the game sets per field, component or kind of entity ([`net-game.md`](net-game.md) section 8).
  It keeps its own recent commands for this.
- **HTTP:** WinHTTP on Windows and libcurl on Linux, behind a Fling API, so that the library can change with no change to the callers
  ([`net-core.md`](net-core.md) section 9).
- **Sim rate:** 30 Hz by default, as today. A game can pick another rate, but it cannot change while connected.

## 5. Order of work

Each step ends with tests that can fail, and each is a PR or a few.

| Step | Work | Module | Needs |
| --- | --- | --- | --- |
| **E1** | State history and a resimulation runner, for levels without physics. `--sync-test N`: after each sim frame, go back N frames, run them again, and compare the state hashes. The hooks in `World`, `SimId` and prefabs | Engine | nothing |
| **E2** | Physics rollback across a created or destroyed body. Writing a pose into a body. Kinematic bodies | Physics | E1 |
| **E3** | Command components, and all Sandbox systems moved to them. `SimPass`, server-only and client-only systems (`.RunOn`), events that do not repeat in a resimulation, `DisplayPose` | Engine, Sandbox | E1 |
| **C1** | Addresses, UDP sockets, loopback and simulated transports | NetCore | nothing |
| **C2** | Bit streams, `NetSerializer`, quantizers, fuzz tests | NetCore | nothing |
| **C3** | Handshake, connection status, heartbeat, ping, packet header, acks, streams, reliable messages | NetCore | C1, C2 |
| **C4** | HTTP client. Not needed for the first demo | NetCore | nothing |
| **G1** | `NetSession` (connect, disconnect), players and their ids, frame sync, commands to the server and their recording | NetGame | C3, E3, S1 |
| **G2** | Replication: ids, spawn, delta state against acked baselines, join, proxies. The client only watches | NetGame | G1, E2 |
| **G3** | Prediction, rollback and smoothing of the own player | NetGame | G2 |
| **G4** | Command relay and input decay: other players simulated | NetGame | G3 |
| **G5** | Budgets, relevance, smaller values | NetGame | G2 |
| **G6** | Validation limits, rate limits, server rewind for hits | NetGame | G4; physics ray casts |
| **G7** | Player profiles from a backend | NetGame | G1, C4 |
| **S1** | `--server` with a real clock and real-time pacing | Application | nothing |
| **S2** | `SandboxServer` without Graphics | Application | S1 |

**Start with E1.** It needs no socket, and it finds every place where the simulation is not ready for
rollback. If `--sync-test` fails, no netcode on top can work. C1 and C2 can go in parallel.

Replication (G2) comes before prediction (G3), because a prediction can only be corrected with state from the server, and a client
can only join with it.

The first demo is G4: two Sandbox clients and a server, each player with a ball in the physics test level, at 100 ms
round trip and 5% loss.

## 6. How it is tested

- **No real network in CTest.** The simulated transport has latency, jitter, loss, duplicates and reordering,
  from a seed, on the virtual clock. One process runs a server world and N client worlds. The
  same seed gives the same packets, so a failure can be run again.
- **The main test:** when the traffic goes quiet, each client equals the server, for the entities that are relevant to that client: the same
  bits for `Exact` state, within the tolerance for `Near` state. During play this holds for each entity and frame that was compared
  ([`net-game.md`](net-game.md) section 13). During play, the number and the depth of the corrections stay under a pinned limit.
- **Replays.** A server records the commands that it used, one row per sim frame. Seed, level and commands
  are a full match, and a run of that file must give the same `--dump-ticks`. A client records the network messages
  that it applied and the sim frame that it applied them before, so a client bug is reproducible too. This keeps
  the rule that input from a file lands on its exact sim frame.
- **Cross-platform.** A Linux server with a Windows client is the normal case. The pinned tick dumps already compare the
  two. Add one net replay to them.
- **One smoke test on real sockets**, on localhost.
- **Fuzzing.** Every reader of network bytes gets random and mutated packets under ASan and UBSan.

## 7. Risks

| Risk | What we do |
| --- | --- |
| A resimulation costs too much. At 30 Hz with 8 frames of rollback, one wake runs 9 sim frames in 33 ms, so a sim frame must stay under about 3.7 ms with physics | Measure in E1, with the profiler. A limit on rollback depth. Let distant entities be proxies |
| Players who touch AI are often corrected, because the client only knows where the AI was | By design ([`net-game.md`](net-game.md) section 2). Smoothing hides small ones. AI that players push all the time can be simulated |
| A copy of the whole restore set per sim frame costs too much with many entities | Measure in E1. Skip chunks that did not change |
| Jolt state after a correction is not bit-equal: contact caches are not in the message | Compare physics-driven entities with a tolerance, not a hash ([`net-game.md`](net-game.md) section 8) |
| Simulating other players gives each client their position | Relevance decides who gets relayed. See the limits in [`net-game.md`](net-game.md) section 11 |
| A game goes online with no encryption | A warning in shipping builds. It is a condition for a public release |

## 8. Not in v1

Encryption, matchmaking, a relay service, NAT traversal, host migration, voice, a listen server, peer-to-peer rollback,
consoles, and seamless travel between levels. A relay can be added later as one more transport.
