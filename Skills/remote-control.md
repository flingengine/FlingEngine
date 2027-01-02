# Remote control: the `fling` CLI

A person or an agent can look at and change a running game from a shell. The game
goes on in its window, the user keeps the camera, and no restart is necessary.

## The rule: what the editor can do, the CLI can do

The editor and the agent are two clients of the same functions. When you add an
editor capability or an engine API that a person or a tool can use at run time:

- Put the logic in the module that owns it (Engine, Graphics, Physics), not in an
  editor panel. The panel calls it.
- Register a command that calls the same function (in a [dev tool](#add-a-command-a-dev-tool)), in the
  same pull request, with a test.
- A new component needs no command of its own: the generic commands work on
  every reflected field. Register its fields, with `Range` where there is one.
- If a command does not make sense (a purely visual panel layout, for example),
  say so in the pull request.

## Use it

Start the game with `--remote`. It is off by default.

```bash
./build/Sandbox/bin/Sandbox --play --remote          # any free port
./build/Sandbox/bin/Sandbox --play --remote 4567     # this port
```

Then call commands from the project folder (`fling` looks for the running game in
`Saved/Remote/`):

```bash
FLING=./build/FlingEngine/FlingCli/bin/fling
$FLING help                                  # the commands of this game, with their parameters
$FLING status
$FLING camera                                # position and direction
$FLING entities --with RigidBody --limit 20
$FLING types RigidBody                       # the fields, with the valid ranges
$FLING assets --type mesh                    # the files that a component takes
$FLING spawn Cone 0,2,-3 --euler 0,45,0 --components '{"MeshRenderer":{"mesh":"Models/cone.obj"}}'
$FLING move Cone 0,4,-3 --scale 2,2,2
$FLING set Cone Transform.position 1,2,3     # one field
$FLING set Cone --components '{"RigidBody":{"mass":2,"friction":1}}'
$FLING get Cone                              # every field of one entity
$FLING get Cone --only Transform             # one component of it
$FLING entities --name Con --only Transform,RigidBody   # those fields of every match, in one request
$FLING add Cone '{"RigidBody":{},"Collider":{}}'
$FLING remove Cone RigidBody
$FLING rename Cone Tower
$FLING duplicate Tower 2,0,0 5               # five copies in a row, with their children: Tower_1 to Tower_5
$FLING destroy Tower
$FLING screenshot shot.png                   # the path is relative to your folder
$FLING screenshot shot.png --no-ui --position 0,5,10 --look-at 0,0,0   # the camera of the user stays
$FLING camera --position 0,5,10 --look-at 0,0,0                        # this moves it
$FLING volume 0.5                            # the master volume, from 0 to 1. With no number: what it is now
$FLING log --level warn                      # what went wrong in the game
```

### Build a level

Start the editor without `--play`, and build in Edit. There no physics moves anything, so each pose
is what you gave, and `save` writes exactly the level:

```bash
$FLING open Levels/EmptyLevel.json           # a new level
$FLING batch arena.jsonl                     # many edits in one tick, all or nothing
$FLING save Levels/Arena.json                # --overwrite replaces a file
$FLING play                                  # try it
$FLING pause
$FLING step 10                               # exactly 10 ticks, then it is paused again
$FLING resume
$FLING press W --ticks 30                    # also Space, MouseLeft, GamepadA, ...
$FLING mouse 120,0                           # look to the right
$FLING stop                                  # the level is as it was before play
```

Each line of a batch is an edit command with its parameters, as JSON. `-` in place of the file reads the
standard input. An edit can name, as a parent or in an entity field, what a spawn before it makes:

```json
{"op":"spawn","name":"Wall","position":[0,1,0],"euler":[0,90,0],"scale":[8,2,1]}
{"op":"spawn","name":"Torch","components":{"Parent":{"value":"Wall"},"PointLight":{}}}
{"op":"move","entity":"Floor","position":[0,-1,0]}
```

- `open` and `save` take only `Levels/<name>.json`. They work only in Edit, as the File menu of the editor:
  in play the level would get everything that play changed. **`open` does not ask about changes that are not saved.**
- A batch has at most 1000 edits and 1 MB, and `duplicate` makes at most 1000 entities. All of it is one tick, so a
  big one in play is a long tick. A batch cannot duplicate.
- `--euler` is in degrees, as in the editor: pitch (X), yaw (Y), roll (Z). `--rotation` is a quaternion.
- A new material needs no command: write a `.mat` file in `Assets/Materials` ([`shaders.md`](shaders.md)).
- `press` holds the key for at least the ticks that you say, and it can be one or two more. For input at exact
  ticks use a replay ([`input-playback.md`](input-playback.md)). A panel that has the keyboard or the
  mouse takes this input too, as it takes real input.
- A screenshot with `--no-ui` or a view has a frame of its own, which the window shows for that one frame.
- `camera --look-at` is refused while the game turns the camera (the Sandbox does in play).
- `log` gives `next`. Give it back as `--since` for only the new lines. The game keeps the last 2000.

- An entity is a handle (`12:0`, from `entities` or `spawn`) or a name that only one
  entity has.
- The answer is one line of JSON on standard output. `--pretty` (first or last) prints it on many
  lines. `fling <command> --help` shows one command. An error goes to standard error, and names the field and its valid range.
- `--port N` selects a game when more than one runs. `--session FILE` names a session
  file, for use from another folder. `--timeout S` is the longest wait (15 seconds).
- Ask for what you need, not for the world. `get` takes an exact name. `entities` filters in the
  game by `--name` (a part of the name) and `--with` (components), and `--only` picks the
  components whose fields come back.
- `entities` gives 100 entities (`--limit`, up to 200), and `total` says how many match.
  `--skip` gives the next page.

| Exit code | Meaning |
| --- | --- |
| `0` | Done |
| `1` | The game refused it |
| `2` | No game answered |
| `3` | The arguments are wrong |

It works with a window, with `--offscreen`, and with `--null-render` (without
`camera` and `screenshot`). A headless run without `--max-fps` goes as fast as it can, so add
`--max-fps 60` to one that you want to talk to.

## What an edit does

- An edit runs between two ticks, on the thread that owns the world. The answer comes
  after that tick started, with its number (`tick`).
- All of an edit is checked first. If one field is wrong, nothing changes.
- In Edit an edit changes the level, and `save` keeps it. In play it ends when play stops.
- While the game is paused an edit is refused with the reason. Reads work at any time.
- A system that writes a field on each tick overwrites an edit of that field.
- When two clients edit the same field, the last edit wins. Requests that a client
  sends without a wait for the answers can run in any order, so wait for each answer.
- Not every field can change: read-only and transient fields, singletons,
  `LocalToWorld` and `EntityGuid` are refused. A `Parent` edit keeps the `Children`
  of both parents correct. An edit of a body's `Transform`, `RigidBody` or `Collider`
  makes a new body from the components, which keeps its `velocity`.
- A recording (`--record-input`) keeps each edit of play with its tick, so a replay makes it
  again before the same tick ([`input-playback.md`](input-playback.md#edits)). An edit
  that comes during a replay makes the run different from the recording.
- An edit in a recording names its entity by handle or by name. A handle is the same in a replay only
  if the same entities were made before it. So record from the start of the process
  (`--record-input`), not from the middle of a session that loaded other levels. A replay that has an
  edit that does not work logs it, and the process exits with code `1`.
- Physics limits what a body gets from the components, because the library cannot calculate
  with every number: a speed of 500, a spin of 45 rad/s, a position of 1e6, a half extent or radius of 1e5.

## What it costs the game

With no request, nothing measurable: two empty queues to look at on each tick. The limits below
bound what a busy client costs. They do not make it free: each frame and each tick can lose about
1 ms, and one long command or read is never cut in two.

- The sockets, the check of a request and the text of an answer are on a thread of their own. It
  sleeps until a client or an answer needs it (`TcpListener::WaitForAny` in NetCore).
- `RemoteServer::Pump` starts no new command after 1 ms of a frame (`MaxPumpTimeNs`).
- A client that has 32 requests with no answer, or 1 MB of answers that it did not read, must wait:
  the server leaves its next requests in the socket. Nothing is lost.
- Reads run between two ticks, because only then is the world whole. A wake starts no
  new read after 1 ms (`DevTools::SetRequestTime`), and the others wait for the next wake.
- A tick starts no new edit after 1 ms, and the next ticks make the others, in order. The clock can
  decide this because a recording has the tick that each edit was made in.
- `FindEntities` (`Ecs/EntitySearch.h`) reads the storage as an ECS query does: it skips the
  archetypes that cannot match, and walks the name column of the others. There is no name index,
  because gameplay would pay for it on each spawn.

Time on the tick thread for one request, in a Release build:

| Request | 3 000 entities | 100 000 | 1 000 000 |
| --- | --- | --- | --- |
| `get 12:0` | 0.003 ms | 0.003 ms | 0.003 ms |
| `get <name>` | 0.005 ms | 0.12 ms | 1.3 ms |
| `entities --with Transform --limit 10` | 0.04 ms | 0.2 ms | 9 ms |
| `entities --name <part> --limit 10` | 0.09 ms | 3.7 ms | 60 ms |

A part of a name is the slow one, because it must look at the text of every name. In a big
world use the exact name or the handle. In a profile capture the scopes are `DevTools.Reads`,
`DevTools.Edits`, `DevTools.Tick`, `DevTools.Frame` and `Frame.Remote`.

### Why an edit is not a system

A system declares the components that it uses, and the schedule is built from that. An edit
can change any component, so as a system it would need all of them and stop every other system
from running next to it, in each tick, also when there is no edit. So edits are like
the other changes from outside (a level load, a pause): they wait in a queue, and are made at
one point between two ticks. The systems then see normal entities. A module that must react uses
`OnEdited`, and a gameplay rule goes in a system, never in a command.

## Protocol

JSON-RPC 2.0 on a TCP socket on `127.0.0.1`, one JSON object on each line.
Any language can be a client:

1. Read `Saved/Remote/<port>.json`: `{"port":...,"token":"..."}`. The game writes it
   when it starts and deletes it when it exits. After a crash the file stays, and a
   client then finds no game at its port.
2. Connect, and send `hello` with the token first:

```json
{"jsonrpc":"2.0","id":1,"method":"hello","params":{"token":"..."}}
{"jsonrpc":"2.0","id":2,"method":"set","params":{"entity":"Cone","field":"Transform.position","value":[1,2,3]}}
```

A line has at most 1 MB. A connection that sends no valid `hello` in 5 seconds is closed, and 16 clients
can be connected at a time. An answer can be longer than a request, and the answers can come in another order
than the requests, so look at the `id`.

The error codes are the ones of JSON-RPC, and `-32000` (not possible now, for example
paused) and `-32001` (no `hello`, or a wrong token). The limits are in
`RemoteProtocol.h`.

**Security.** The server listens on the loopback address only. Any program on the
computer can connect, so each run has a new random token, and the first line of a
connection must have it. That also stops a web page that sends requests to local
ports. On Linux only the user can read the session file. On Windows it has the
rights of its folder. Shipping builds have none of this code
([`WITH_DEV_TOOLS`](building.md#define_shipping)): `--remote` exits with code `3`.

## Add a command: a dev tool

A command belongs to a **dev tool**: a class that derives from `DevTool` (`DevTools/DevTool.h`). The engine's
commands are made this way, and **a game adds its own in the same way**. It needs only the Engine
module, so it knows nothing about sockets. `Sandbox/Gameplay/src/SandboxDevTool.cpp` is an example
(`fling look 90,-10`):

```cpp
class WaveDevTool final : public DevTool
{
public:
    void Register(DevTools& t_Tools) override
    {
        t_Tools.Commands().Add({.Name = "wave",
                                .Description = "Start a wave of enemies",
                                .Params = {{.Name = "number", .Kind = DevParamKind::Count, .Required = true}},
                                .Run = [&t_Tools](const Json& t_Params, const DevReply& t_Reply) { /* ... */ }});
    }
};
```

1. Register it next to the components and systems, in the module's register function or in `Game::Register`:

   ```cpp
   #if WITH_DEV_TOOLS
       t_Modules.DevTool<WaveDevTool>();
   #endif
   ```

   The world makes the instance in `World::Init`. A tool whose constructor needs something gives a function
   that makes it: `t_Modules.DevTool([this]() { return std::make_unique<WaveDevTool>(m_Waves); });`
   `DevTools::GetWorld` is for what a menu does too (play, stop, a level file), on the main thread.
2. Put the files of the tool in `#if WITH_DEV_TOOLS`: shipping builds have no `DevTool`.
3. Add a test that calls `DevCommands::Run` with no socket (`DevToolsTests.cpp`, `GraphicsDevToolTests.cpp`).

The `fling` tool needs no change: it asks the game for its commands.

A tool can override two more functions:

| Function | When | Thread |
| --- | --- | --- |
| `OnFrame()` | Once per frame | Main |
| `OnTick(const WorldView&)` | After each tick, to watch or to check the simulation. Read only | The one that runs the ticks |

Rules:

- `Run` is called on the main thread, in a frame, with params that are already
  checked against `Params`. Say in the error what is valid.
- Do not touch the simulation from there. `DevTools::RequestRead` runs a function that
  reads the world (keep it short, and bound what it returns), and `DevTools::RequestEdit` makes a change
  between two ticks. Both call back on the thread that runs the ticks. A read can ask for an edit.
- `DevReply` can answer later, from any thread. When every copy is gone with no
  answer, the client gets an error.
- A module that keeps something made from a component (a physics body, for example)
  registers `ModuleRegistration::OnEdited`, to drop it when an edit changes the
  component.
- `World` has one function for all of this, `GetDevTools()`, and shipping builds do not have it. Do not add
  others: gameplay code uses `World`, and must not find a way around the systems there.

## Where the code is

| Code | Place |
| --- | --- |
| Checks and makes an edit (`ApplyWorldEdit`), handles, component text | `Engine/inc/Ecs/WorldEdit.h` |
| Finds entities by name and components (`FindEntities`) | `Engine/inc/Ecs/EntitySearch.h` |
| The base class of a tool, the reads and edits between two ticks, the command list | `Engine/inc/DevTools/` |
| The commands for every world (`status`, `entities`, `set`, ...) | `Engine/src/DevTools/WorldDevTool.cpp` |
| Play, levels, assets, log (`play`, `step`, `open`, `save`, ...) | `Engine/src/DevTools/SessionDevTool.cpp` |
| `press`, `mouse` | `Engine/src/DevTools/InputDevTool.cpp` |
| Server, session, client, protocol | `FlingEngine/Remote/` |
| `camera`, `screenshot` | `Graphics/src/GraphicsDevTool.cpp` |
| `volume` | `AudioGame/src/AudioDevTool.cpp` |
| The tool | `FlingEngine/FlingCli/` |
| A tool of a game (`look`) | `Sandbox/Gameplay/src/SandboxDevTool.cpp` |
| Tests | `FlingTests/Remote/`, `DevToolsTests.cpp`, `WorldEditTests.cpp`, `PhysicsEditTests.cpp`, `GraphicsDevToolTests.cpp` |

What comes later (edits while paused, edits of play that stay after Stop, undo, picking, questions about space):
[`Plans/live-iteration.md`](../Plans/live-iteration.md).
