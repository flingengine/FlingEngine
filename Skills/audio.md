# Audio

Gameplay says what it wants to hear in components, and the engine does the rest. There are two modules:

| Module | What is in it | Who uses it |
| --- | --- | --- |
| `AudioGame` (`FlingEngine/AudioGame`) | `AudioComponents.h`: emitters, cues, music, pauses and volumes, with their systems. `AudioScene` turns them into voices | Gameplay |
| `AudioCore` (`FlingEngine/AudioCore`) | `AudioEngine` (voices, and the life of the audio thread), `AudioClip` (files), the mixer, the decoders and the devices of each platform. It knows no world and no entity | `AudioGame` and `Application`. Gameplay only for `AudioClip::Load` |

The reasons for the design are in [`Plans/audio.md`](../Plans/audio.md).

- Files: WAV, MP3 and Ogg Vorbis, mono or stereo. Paths are relative to the assets folder.
- Devices: WASAPI on Windows. PulseAudio (PipeWire too), then ALSA, on Linux. With no device the
  game runs the same, and nothing is heard.
- See it work: `Sandbox --play --level Levels/AudioTest.json`. C plays a one-shot, P opens and closes a pause menu.

## Play a sound

| You want | Use | A system declares |
| --- | --- | --- |
| A sound that belongs to an entity (an engine, a fire) | `AudioEmitter`, in the level file or from code | `Write<AudioEmitter>` |
| A one-shot (a shot, a menu click) | `AudioCue`, in the queue `AudioCues` | `Append<AudioCues>` |
| Music | `BackgroundMusic` | `Write<BackgroundMusic>` |
| Music on top, for a pause menu | `MusicOverlay` | `Write<MusicOverlay>` |

```cpp
#include "AudioComponents.h"

// A shot, at a place in the world
ctx.Queue<AudioCues>().Push(AudioCue{.Clip = "Audio/Shot.wav", .Position = Muzzle});

// A menu click. With no Position it is not in the world, and on the Ui bus it is heard while the effects are paused
ctx.Queue<AudioCues>().Push(AudioCue{.Clip = "Audio/Click.wav", .Bus = AudioBus::Ui});

// Other music, with a crossfade of two seconds. An empty Clip fades the music out
BackgroundMusic& Music = ctx.Singleton<BackgroundMusic>();
Music.Clip = "Audio/Battle.ogg";
Music.FadeSeconds = 2.0f;
```

- `AudioEmitter::SpatialBlend` goes from 0 (plain 2D) to 1 (in the world). Change it over time to
  blend, for example when a player gets into the car whose radio plays.
- An emitter plays when it appears. `State` changes that: `AudioState::Paused` holds the place, and `Stopped` ends the
  sound. To play it again from the start, add 1 to `RestartCount`. Do not set `Stopped` and then `Playing` for that: a
  frame does not show each tick, so it can miss it.
- A sound past its `MaxDistance` is silent. One that starts there does not play. A loop gives its voice back, and
  starts again when it is back in range.
- At most 64 sounds play at the same time, and music has four more voices. A sound that finds no
  free voice does not play, and a warning is in the log.
- `BackgroundMusic` is saved in a level file (`singletons.BackgroundMusic`), so each level says its music. When the next
  level has the same clip, the music goes on with no break. The editor always writes it, also when it is empty,
  and an empty one ends the music. Only a level file with no `BackgroundMusic` at all leaves the music as it was.
- The ears are at the entity with an `AudioListener`, or at the camera when there is none.

**The simulation cannot ask if a sound is at its end.** The answer would depend on the machine, and a
replay would not agree. Gameplay that must wait for a sound counts ticks.

## Load the clips

The clip of an emitter loads when the emitter appears, so with the level. The clip of a cue loads when the cue first
plays, on the main thread, so a large one can make a frame slow. Load the clips of your cues before that, in
`Game::Init`:

```cpp
AudioClip::Load(AssetPath("Audio/Shot.wav"));
```

- A cue whose clip was not loaded still plays, and a warning is in the log.
- Sounds decode the whole file (`Decode`), and music decodes while it plays (`Stream`). A path has
  one mode, the first that was asked for. So do not use one file as music and as an effect.

## Pause

```cpp
// Open the menu: the world holds its breath, the menu has its own music, and Ui clicks are heard
ctx.Singleton<AudioPause>().Effects = true;
ctx.Singleton<MusicOverlay>().Clip = "Audio/PauseMenu.ogg";

// Close it: every sound goes on from its place, and the level's music too
ctx.Singleton<AudioPause>().Effects = false;
ctx.Singleton<MusicOverlay>().Clip = "";

// Hold only one emitter
ctx.Get<AudioEmitter>(Generator).State = AudioState::Paused;
```

- A sound is held while its emitter **or** its bus is paused. So closing the menu does not start an
  emitter that gameplay paused.
- `AudioPause::Music` holds the overlay too. Leave it false for a menu with music.
- Music that is on its way out in a crossfade does not hold its place. It ends when the music is held, or in the
  fade time of an overlay that starts.
- A cue on a paused bus plays when the bus goes on.
- **A pause menu needs the ticks.** `World::PauseTicks` stops every fixed system, so nothing could
  start the menu music or close the menu. Make the pause a part of the game state, and let the
  gameplay systems do nothing while it is set. `PauseTicks` is for tools, and leaves the sounds
  playing. `AudioScene::SetHeld(true)` holds them all.

`AudioPause`, `MusicOverlay` and `AudioVolume` go back to their defaults when play stops.

## Volume

Four buses: `Music`, `Effects`, `Ui`, and `Master`, which every sound goes through. The volume of a bus is
the product of two parts:

| Who | Where | When |
| --- | --- | --- |
| The user, Master | `RunControls::SetMasterVolume(0.5f)`, from the main thread | At run time |
| | The "Master volume" slider in the editor's GPU Options window | At run time |
| | `fling volume 0.5` ([`remote-control.md`](remote-control.md)) | At run time |
| | `--volume 0.5`, or `[Audio] MasterVolume` | At start |
| The user, the other buses | `[Audio] MusicVolume`, `EffectsVolume`, `UiVolume` | At start |
| Gameplay, each bus | The singleton `AudioVolume` (`Write<AudioVolume>`) | At run time, from a fixed system |

`AudioVolume` has one value for each bus, so let **one** system of the game own it. That system sets the whole value in
each tick, from the state of the game. For example, a settings menu and music that is lower while somebody speaks:

```cpp
// Speech is a component of the game. It goes down and up over some ticks, so the change is slow
Speech.MusicLevel = MoveTowards(Speech.MusicLevel, Speech.Active ? 0.3f : 1.0f, 2.0f * Time.Delta);
ctx.Singleton<AudioVolume>().Music = Settings.Music * Speech.MusicLevel;
```

- Do not add to `AudioVolume` or read it. A rollback leaves it alone, so a tick that runs again would add two times.
- A change takes 10 ms, so it does not click. A longer fade is the work of the game, as above.

## Run with no sound

- `--no-audio` (or `--null-audio`): no device opens. The mixer still runs on its thread, so the game does the
  same work. `[Audio] Backend=null` does the same.
- `--volume 0`: the device opens and gets silence.
- Headless runs (`--null-render`, `--offscreen`) never open a device and have no audio thread.

`[Audio] Backend` picks one device: `auto`, `wasapi`, `pulse`, `alsa` or `null`. When it does not open, the
null device plays, and a warning is in the log. The log line `Audio: pulse at 48000 Hz` says which one
opened. The engine looks for a device again when it goes away, and when there was none at the start: after a
second, and then less often while tries take long. `alsa` by name has one risk: when the ALSA device `default` goes to a sound
server that hangs, the game cannot close. `auto` avoids it.

## Check the sound without a sound card

`--dump-audio <file.wav>` writes the mix of a headless run to a file. It is the screenshot of audio:

```bash
./build/Sandbox/bin/Sandbox --null-render --unattended --level Levels/AudioTest.json --exec direct \
    --frames 120 --seed 1 --dump-audio Saved/audio.wav
```

Each frame writes the time of that frame, so two runs with `--exec direct` give the same file. Add
`--replay-input Sandbox/Tests/Input/audio_demo.input.jsonl` to press the keys of the demo.

`AudioCoreTests` and `AudioGameTests` mix offline. `AudioTestUtil.h` makes clips of a sine and measures them. The
devices themselves have one test, which CTest does not run: `AudioCoreTests "[device]"` plays two seconds of a tone.
Set `FLING_AUDIO_BACKEND` to pick the device.

## Measure the cost

A profile capture ([`profiling.md`](profiling.md)) has the cost of the sound, on the thread where it runs:

| Scope | Thread | What it times |
| --- | --- | --- |
| `Audio.Block` | `Audio Thread` | All the work for one block of 10 ms: the requests, the mix and the decoders. **This is the CPU cost of the mixer** |
| `Audio.Mix`, `Audio.Decode` | `Audio Thread` | In `Audio.Block`: the mix, and in the mix the music that decodes |
| `Audio.DeviceWait` | `Audio Thread` | The write to the device. Nearly all of it is waiting, so it is long in a healthy run |
| `Audio.OpenDevice` | `Audio Thread` | The search for a device |
| `Frame.Audio` | Main | All the work of a frame. In it: `Audio.UpdateMusic`, `Audio.UpdateEmitters`, `Audio.UpdateCues` |
| `Audio.LoadClip`, `Audio.OpenStream` | The one that loads | To load a clip, and to start to read music. A long one in a frame is a hitch: load the clip earlier |
| `Audio.PublishSnapshot`, `Audio.SendCues` | The tick | The ECS systems |

The counters `Audio.VoicesPlaying` and `Audio.StreamsPlaying` have the sounds and the music in each block. A paused voice
does not count.

- For comparison: `Levels/AudioTest.json` in a headless optimized build has an `Audio.Block` of about 0.05 ms for each
  33 ms of sound, so 0.2% of one core.
- A block has 10 ms. `Audio.Block` at 0.5 ms uses 5% of one core, and a maximum near 10 ms makes gaps in the sound.
- A headless run has no audio thread: `Audio.Block` is in `Frame.Audio`, and its length is the time of the frame, not
  10 ms. To see the audio thread, record a run with a window.

```bash
Sandbox --play --level Levels/AudioTest.json --profile-capture /tmp/audio
FlingProf scope /tmp/audio.flingprof Audio.Block
```

## How it works

```
 Game thread (tick)             Main thread (frame)               Audio thread
 AudioEmitter, BackgroundMusic  -->  Audio.PublishSnapshot
 AudioPause, AudioVolume        |
                                v
 AudioCues                      AudioSnapshot
  | Audio.SendCues              v
  +---- AudioCueChannel ----->  AudioScene::Update  --requests--> AudioMixer --> AudioDevice
                                                    <-ended clips-
```

- State goes to the frame side in the published tick, and one-shots go in a queue, because a frame can skip a tick.
- Nothing goes from the frame side back to the tick.
- `AudioScene` compares the snapshot with the voices that play. It is the only code of the engine that loads clips.
- `AudioEngine` starts the audio thread with `Thread::Create`, as "Audio Thread", and ends it with `Kill`. With
  `Threaded = false` there is no thread, and `AudioOfflineRenderer` mixes as much as the time that went by. Headless runs,
  `--dump-audio` and the tests use that.
- The audio thread never touches the world, never waits for the main thread and never frees a clip. When you
  change `AudioMixer::Render`, do not add a heap allocation (a test counts them).
- A rollback does not play the cues of a tick again (`AudioCueLink::LastTickSent`).
- A new platform is one new file in `AudioCore/src/Backends/`, an `AudioDevice`, and its place in `AudioOutput.cpp`.
