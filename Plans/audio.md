# Audio system plan (v1)

Status: done (#264). How to use it is in [`Skills/audio.md`](../Skills/audio.md). This file keeps the
reasons for the design. Section 9 has what is not built.

What changed while it was built:
- **PulseAudio uses the async API** (`libpulse.so.0`) and not `libpulse-simple`.
  A write of the simple API has no timeout, so a server that hangs would also hang `Stop`.
- **The audio thread keeps real time by itself** (`AudioOutput::KeepRealTime`). Some devices take much more
  than two periods at once, or never wait. It starts to count again each time the device did wait, so the
  difference between the two clocks does not add up.
- **`NoAnswer`.** When PulseAudio does not answer, `auto` does not go on to ALSA. The ALSA device `default`
  is often the same server, and there the open waits with no limit.
- **Two modules and not one.** `AudioCore` has the clips, the mixer, the thread and the devices. `AudioGame` has the
  components, the systems and `AudioScene`. So the low level does not depend on the ECS.
- **Names.** Where this plan says `MusicState` it is now `BackgroundMusic`, and `SoundCue` is `AudioCue`. An
  `AudioEmitter` has one `State` in place of `Playing` and `Paused`, and its counter is `RestartCount`. A cue has an
  optional `Position` in place of a `SpatialBlend`.
- **There is no `AudioScene::Preload`.** A game calls `AudioClip::Load` in `Game::Init`, and the clips of
  emitters load when the emitters appear.
- **`AudioCueLink` makes its own channel**, so it is not `.External`, and the application does nothing
  before `World::Init`. A cue has a play session as well as a tick, so cues of an old session are dropped.
- **Volumes.** The user's master volume is in `RunControls` and changes at run time. Gameplay has the
  singleton `AudioVolume`. New flags: `--volume`, and `--no-audio` as another name of `--null-audio`.

## 1. Scope

In v1:
- Sound effects, 3D or not, from an entity or as a one-shot.
- Music, streamed, with a crossfade.
- A blend from 2D to 3D for each sound.
- Four buses: Master, Music, Effects, Ui.
- Pause and resume for one source, for a bus, and for the music under a pause menu.
- WASAPI on Windows. PulseAudio, then ALSA, on Linux. A null device everywhere.
- One audio thread. A no-thread mode for tests and headless runs.

Not in v1: reverb and other effects, Doppler, HRTF, occlusion, surround, microphone input,
sound graphs, macOS (`Platform.h` stops the build on Apple).

The engine owns the mixer. No FMOD, Wwise, OpenAL, miniaudio or SDL. Each platform backend
only moves finished samples to the OS.

Code comments must not mention other engines. This plan does, to explain the choices.

## 2. What the other engines do

| | Unreal | Godot 4 | Fling v1 |
| --- | --- | --- | --- |
| Mixer | Its own (Audio Mixer) | Its own (`AudioServer`) | Its own (`AudioMixer`) |
| Windows | XAudio2 by default | WASAPI | WASAPI |
| Linux | SDL (`AudioMixerSDL`), which picks Pulse, ALSA and others | PulseAudio, then ALSA | PulseAudio, then ALSA |
| Threads | Game thread → audio thread (sound logic) → audio render thread (mix) | Main thread → driver thread (mix) | Frame side → audio thread (mix) |
| 2D and 3D | One audio component, with attenuation and spatialization settings | Separate 2D, 3D and plain player nodes | One component, with `SpatialBlend` |
| Volume groups | Submixes and sound classes | Buses | Four fixed buses |
| Pause | Per audio component. UI sounds can play while the game is paused | Per player (`stream_paused`), and with the node's process mode | Per emitter, per bus, and a music overlay |

We take the Godot shape: one small driver for each OS, and the mix on the driver's thread.
We take the Unreal idea of one emitter type for 2D and 3D, because it makes the blend easy.

We do not copy Unreal's middle audio thread. It exists to move heavy sound logic (cues,
concurrency, thousands of active sounds) off its game thread. In Fling that logic is a loop
over a few emitters, and it is already off the simulation thread, on the frame side.

## 3. How audio fits the engine

The simulation goes one way, to the presentation. Audio is presentation, like rendering, so
it uses the same path as the renderer. Nothing about a sound ever goes back to the tick.

```
 Game thread (tick)             Main thread (frame)                Audio thread
 ------------------             -------------------                ------------
 AudioEmitter  ---published---> Audio.PublishSnapshot
 MusicState       (mirror)            |
 MusicOverlay                         |
 AudioPause                           |
 AudioListener                        v
                                AudioSnapshot (singleton)
                                      |
 AudioCues (queue)                    v
   | Audio.SendCues             AudioScene::Update  --requests-->  AudioMixer::Render
   +-------cue link-----------> (voices, clips)     <-ended voices-      |
                                                                         v
                                                                   AudioDevice::Write
```

Two kinds of sound need two paths:

- **State** (an engine loop, music): a component. The mailbox to the frame side keeps only the
  newest tick, and that is correct for state, because each packet is the full state.
- **Events** (a gunshot): a queue. An event in a component is lost when the frame side skips a
  packet, so events go through a `ThreadQueue`, which loses nothing.

### 3.1 Types that gameplay uses

In `Audio/inc/AudioComponents.h`, registered in `Audio/src/RegisterAudio.cpp`:

```cpp
/** A sound at an entity. Saved in level files. */
struct AudioEmitter
{
    static constexpr ComponentInfo Component{.Name = "AudioEmitter"};
    using Requires = TypeList<Transform>;

    String Clip;                       // relative to the assets folder, as in MeshRenderer
    AudioBus Bus = AudioBus::Effects;
    float Volume = 1.0f;
    float Pitch = 1.0f;
    float SpatialBlend = 1.0f;         // 0: plain 2D. 1: full 3D
    float MinDistance = 1.0f;          // full volume, and centered pan, inside this
    float MaxDistance = 50.0f;         // silent at and past this
    bool Loop = false;
    bool Playing = true;               // false stops it: the next play is from the start
    bool Paused = false;               // true holds it: it goes on from the same point
    uint32 PlayCount = 0;              // add 1 to play again from the start
};

/** Tag: the ears are at this entity's Transform. */
struct AudioListener;

/** Singleton: the music that should play now. Empty Clip: none. A change crossfades. */
struct MusicState { String Clip; float Volume = 1.0f; float FadeSeconds = 1.0f; };

/**
 * Singleton: music on top, for example of a pause menu. While Clip is set, the music of
 * MusicState fades out and holds its place. When Clip is empty again, that music goes on.
 */
struct MusicOverlay { String Clip; float Volume = 1.0f; float FadeSeconds = 0.3f; };

/** Singleton: the buses that are paused. */
struct AudioPause { bool Effects = false; bool Ui = false; bool Music = false; };

/** Queue: one-shot sounds. */
struct SoundCue
{
    String Clip;
    AudioBus Bus = AudioBus::Effects;
    float Volume = 1.0f, Pitch = 1.0f, SpatialBlend = 1.0f;
    float MinDistance = 1.0f, MaxDistance = 50.0f;
    glm::vec3 Position{0.0f};
};
struct AudioCues { std::vector<SoundCue> Requests; };
```

Use:

```cpp
// A gunshot. The system declares Append<AudioCues>
ctx.Queue<AudioCues>().Push(SoundCue{.Clip = "Audio/Shot.wav", .Position = muzzle});

// A menu click: the same, not in the world
ctx.Queue<AudioCues>().Push(SoundCue{.Clip = "Audio/Click.wav", .Bus = AudioBus::Ui, .SpatialBlend = 0.0f});

// Music. The system declares Write<MusicState>
ctx.Singleton<MusicState>() = {.Clip = "Audio/Battle.ogg", .FadeSeconds = 2.0f};
```

- There is no `VoiceHandle` in `AudioEmitter`. A frame system cannot write a Simulation
  component, so the frame side keeps the voices in its own table, as the renderer keeps mesh proxies.
- `MusicState` is state, not Play and Stop commands. So it survives a skipped packet, a level
  load and a rollback with no special code.
- **The simulation cannot ask if a sound has finished.** That would be a back channel, and the
  answer would depend on the sound card. Gameplay that must wait for a sound counts ticks.
- `PlayCount` is a counter and not a flag, so a skipped packet cannot lose a restart.

#### Pause

```cpp
// Open the pause menu: world sounds hold, menu music plays, UI clicks still work
ctx.Singleton<AudioPause>().Effects = true;
ctx.Singleton<MusicOverlay>() = {.Clip = "Audio/PauseMenu.ogg"};

// Close it: every sound goes on from where it was, the battle music too
ctx.Singleton<AudioPause>().Effects = false;
ctx.Singleton<MusicOverlay>() = {};

// Hold only one source
ctx.Get<AudioEmitter>(generator).Paused = true;
```

- A sound is paused when its emitter **or** its bus is paused. So closing the menu does not
  start a source that gameplay paused by itself.
- Pause is state, so a skipped packet, a rollback or a level load cannot leave it wrong.
- A one-shot has no entity, so only its bus can pause it. A one-shot that needs its own pause is
  an `AudioEmitter` with `Loop = false`.
- A cue sent to a paused bus starts when the bus resumes. For example, a shot in the same tick as
  the pause is heard after it.
- `AudioPause::Music` holds the overlay too. For a menu with music, set the overlay and leave
  `Music` false.
- `MusicOverlay` is its own singleton, so the menu system and the gameplay music system do not
  write the same type.
- `AudioPause` and `MusicOverlay` are transient (not saved in a level) and are restored by a
  rollback, so they reflect all their fields.

**A pause menu needs the ticks to run.** `World::PauseTicks` stops every fixed system. While it
holds, no gameplay code can start menu music, read a click, or end the pause. So a game's
pause is gameplay state: the ticks go on, and the gameplay systems do nothing while it is set.
`PauseTicks` is for tools. Code that calls it can also call `AudioScene::SetHeld(true)`, on the same
main thread, which holds every voice.

### 3.2 Systems

| System | Group | Access | Work |
| --- | --- | --- | --- |
| `Audio.SendCues` | `Order::ResolveDeferred` | `Read<SimTime>`, `Consume<AudioCues>`, `Write<AudioCueLink>` | Stamps each cue with its tick and pushes it to the link |
| `Audio.PublishSnapshot` | `Order::Render`, all world roles | `Read<RealFrameTime>`, `Read`/`ReadBlend<Transform>`, `Read<Parent>`, `Read<LocalToWorld>`, `Read<AudioEmitter>`, `Read<AudioListener>`, `Read<MusicState>`, `Read<MusicOverlay>`, `Read<AudioPause>`, `Write<AudioSnapshot>` | Copies emitters, listener, music and pause state, with blended positions |

- `AudioCueLink` is a transient singleton in the simulation storage. It holds a `std::shared_ptr`
  to the `AudioCueChannel` (the `ThreadQueue` of cues), the play session, and the last tick sent.
- **Rollback:** the resolver runs again in a resimulation, so it drops a cue whose tick is not
  newer than the last tick sent (`Skills/threading.md`, ECS rule 2). It must be in a resimulated
  group: consuming the queue anywhere else is the schedule error `ResimAppendsOutput`.
- **Ticks start again at 1 in each play session.** The resolver sets the last tick sent to 0,
  and empties the link, in `OnPlayBegin`. Without this, the second Play in the editor is silent.
- `Audio.PublishSnapshot` gets positions from `Interpolate::BlendedWorld`, so a sound moves with
  the picture. `Transform` is already published and blended for the renderer, so that adds nothing
  to the packet. The published emitters do.

### 3.3 AudioScene: the main-thread half

`AudioScene` is a plain class, not a component. `Application::Engine` owns it and calls
`Update(const AudioSnapshot&, const ListenerPose& Camera)` once each frame, right after
`World::Update`. It is to `AudioSnapshot` what `VulkanApp` is to `RenderSnapshot`.

Each update:
1. Drain ended voices from the mixer, and free their slots.
2. Take new cues from the link. Hold a cue until the snapshot shows its tick, because the cue
   can arrive before its packet. Then start a voice for it.
3. Compare the emitters with its `Entity` → voice table. Start, stop, or update voices.
   An entity that is gone stops its voice with a 10 ms fade.
4. Compare `MusicState` and `MusicOverlay` with the current music. Crossfade if a clip changed.
   Pause or resume the music under the overlay.
5. Send a pause or a resume for each voice whose state changed: emitter, bus, or `SetHeld`.
6. Compute the gains of each voice (section 4) and send them.

At play start and play stop it stops every voice and drops the cues it holds. In Edit mode,
emitters are silent.

**Listener.** The first `AudioListener` entity in storage order, with the rotation of
`CameraView` when that is active. If there is none, the renderer's camera. That camera is only final
later in the frame, in `VulkanApp::Update`, so the fallback is one frame old. That is not audible.

**Clips** load here, because `ResourceManager` is for the main thread only. The first use of a
clip can cause a hitch, so a game loads the clips of its cues in `Game::Init`, with
`AudioClip::Load`. A cue whose clip is not loaded still plays, and logs one warning.

## 4. Mixing and the 2D to 3D blend

`AudioMixer` is pure DSP with no OS calls. Output is float32 stereo at the device rate (48 kHz
preferred). It has 64 voices, plus four reserved for music (a crossfade of the
music and one of the overlay), so that effects cannot stop a crossfade.

`AudioScene` turns each sound into a gain for each output channel, with a pure function in
`Audio/inc/SpatialMath.h`:

```
t        = clamp((distance - Min) / (Max - Min), 0, 1)
falloff  = (1 - t)^2                       // 1 at Min, exactly 0 at Max
side     = dot(listenerRight, direction)   // -1 left, +1 right
side    *= clamp(distance / Min, 0, 1)     // no jump when you walk through the source
pan      = equal power(side)
gains    = lerp(2D gains, falloff * pan, SpatialBlend)
```

- **`SpatialBlend = 0`:** a stereo clip keeps its two channels, with no falloff.
- **`SpatialBlend = 1`:** the clip is mixed to mono, then panned.
- **Between:** gameplay can change it over time. Example: a car radio is 3D from the street, and
  fades to 2D when the player gets in.
- The mixer takes a 2×2 gain matrix for each voice (source channel to output channel). The matrix
  covers all three cases, so the mixer has no 2D or 3D branch.
- `falloff` replaces the inverse-distance curve of the old plan. That curve is not 0 at
  `MaxDistance`, so a sound would cut in and out at the edge.
- A 3D sound past `MaxDistance` gets no voice. A loop starts again when it comes back in range.
  A paused voice keeps its slot at any distance, so that it keeps its place.

In the mixer:
- Every gain change ramps over one period, so nothing clicks. This also smooths updates that
  arrive at the frame rate.
- Pause fades the voice out in 10 ms, then stops reading the clip. Resume fades it in from the same
  place. A paused voice costs a slot and no mixing. It never ends while it is paused.
- Linear resampling covers the clip rate and `Pitch`.
- Order: voice, bus gain, Master gain, clamp to -1…1.
- Voice slots are given out on the main thread (index and generation). When none is free, the new
  sound is dropped there, with a warning at most once each second.

## 5. Threading

**One audio thread. It is always on with a real device, and it is not a user setting.**

A device needs new samples about every 10 ms, and a frame can take longer than that. Mixing on the
main thread gives gaps in the sound on every hitch, so a switch to do that would only be a way to
break audio. The off mode has a real use only where there is no device:

| Run | Thread | Device |
| --- | --- | --- |
| Normal | Audio thread | WASAPI, PulseAudio or ALSA |
| `--null-audio`, or no device found | Audio thread | Null, paced by `TickLimiter` |
| Headless (`--null-render`, `--offscreen`), tests | None: `AudioEngine::RenderOffline(frames)` on the caller | None |

Headless runs use a virtual clock, so each frame renders exactly that frame's time.

`AudioThread` is a `Runnable` with `ThreadPriority::TimeCritical`. Its loop:

```
Requests.Drain(apply)  →  Mixer.Render(period)  →  Device->Write(period)   // blocks
```

Rules for the audio thread:
- It never touches the world, a component or `ResourceManager`.
- Requests are data (`std::variant`), not lambdas.
- **It never frees a clip.** An ended voice moves its `shared_ptr` into the result queue, and the
  main thread drops it. A request that the mixer rejects goes back the same way.
- It takes no lock except the short one in `ThreadQueue` (a `push_back` or a swap). When
  `Plans/lockless-threading.md` is done, that lock goes away with no change here.
- It allocates nothing in a steady state. Streams are opened on the main thread, before the request.
- `Device->Write` has a timeout, so `Stop` always works.
- While a lost device reopens, the loop still drains and mixes at the period rate. So the queue
  does not grow, and voices still end on time.

Latency: the period is 10 ms, with about two periods in the device buffer.

## 6. Modules and files

New module `FlingEngine/Audio`: `fling_add_module(Audio PUBLIC_DEPS Core Resources Engine)`.
Application adds it to its `PUBLIC_DEPS`. Engine and Graphics never include Audio headers. Add it
to the isolation tests. Follow `Skills/adding-modules.md`.

| File | Content |
| --- | --- |
| `Resources/inc/AudioClip.h` | `AudioClip : Resource`, `AudioFormat`, `AudioDecoder` |
| `Resources/src/AudioDecoders.cpp` | The only file with the decoder implementations |
| `Audio/inc/AudioTypes.h` | `AudioBus`, `VoiceHandle`, `ListenerPose` |
| `Audio/inc/AudioComponents.h` | Section 3.1, `AudioCueLink`, `AudioSnapshot` |
| `Audio/inc/AudioSystemsFwd.h`, `inc/Systems/`, `src/Systems/` | Section 3.2 |
| `Audio/inc/SpatialMath.h` | Falloff, pan and blend. Pure functions |
| `Audio/inc/AudioRequest.h` | `PlayVoice`, `StopVoice`, `SetVoicePaused`, `SetVoiceGains`, `SetBusVolume` |
| `Audio/inc/AudioMixer.h` | Voices and buses |
| `Audio/inc/AudioEngine.h` | Owns the mixer, the device and the thread. Not a singleton |
| `Audio/inc/AudioScene.h` | Section 3.3 |
| `Audio/src/Backends/` | `AudioDevice.h` (private) and one `.cpp` for each backend |

The platform abstraction is one small interface:

```cpp
class AudioDevice
{
public:
    virtual ~AudioDevice() = default;
    virtual AudioOpenResult Open(const AudioDeviceDesc& t_Desc, String& t_OutError) = 0; // Ok, Failed, NoAnswer
    virtual uint32 GetSampleRate() const = 0;
    /** Blocks until the device has room, or the timeout ends. */
    virtual AudioWriteResult Write(const float* t_Samples, uint32 t_Frames) = 0; // Ok, Waited, Timeout, Lost
    virtual void Close() = 0;
};
```

All its calls are on the audio thread. `AudioThread::Run` opens the device, so the choice of
backend happens there too. Not `Init`: `Thread::Create` waits for that, and a sound server that
hangs would then hold up the start of the game. A new platform is one new file. A callback API such as CoreAudio also
needs a ring buffer behind `Write`.

Settings, in `EngineConf.ini`: `[Audio]` with `Backend=auto|wasapi|pulse|alsa|null`,
`MasterVolume`, `MusicVolume`, `EffectsVolume` and `UiVolume`. Launch flags, in `LaunchOptions`:
- `--null-audio`, or `--no-audio`
- `--volume V`: the master volume
- `--dump-audio F`: a headless run writes the mix to WAV file F. This is `--screenshot` for sound:
  CI and agents can check the output with no sound card.

## 7. Work, in PR order

All of it went in as one PR.

### PR 1: `ReadFileBytes` and `AudioClip`
- `Core/inc/FileSystem.h`: `ReadFileBytes(path) -> std::optional<std::vector<std::byte>>`.
- Submodule `external/dr_libs`, as a `flingengine/` fork (dr_wav, dr_mp3). Ogg uses the vendored
  `stb_vorbis.c`. Declare it in `FlingExternals.cmake`, link both as `PRIVATE_LIBS`, and add it to
  `THIRD_PARTY_NOTICES.md`.
- `AudioClip`: `explicit AudioClip(AssetPath, AudioLoadMode)`, loaded with
  `ResourceManager::LoadResource`. It does not change after load, so the audio thread can read it.
  - `Decode`: the whole file as float32, for effects.
  - `Stream`: the encoded bytes, for music. `CreateDecoder()` gives a decoder that reads them.
  - Mono or stereo only. A bad or missing file logs an error, and `IsLoaded()` is false.
  - The manager keys by path only, so one path has one mode. The second mode asked for is an error in the log.
- Tests: rate, channels and length for each format; streamed equals decoded; seek; missing and bad files.

### PR 2: The `Audio` module: mixer, null device, thread
- `SpatialMath`, `AudioMixer`, `AudioEngine`, `NullAudioDevice`, `RenderOffline`.
- A stream decodes on the audio thread into a ring of about 4096 frames. If a profile shows a
  problem, move it to a worker later.
- Tests, offline, with a generated sine:
  - pan left, right and center; falloff at `Min`, at `Max` and between
  - blend at 0, 0.5 and 1; a stereo clip stays stereo at 0
  - loop wrap, resample length, bus gain, fade
  - pause and resume: no click, silent while paused, and no sample of the clip lost or repeated,
    for a decoded clip and a stream
  - a gain change has no step larger than the ramp allows
  - no free slot; the clip comes back when its voice ends
  - no heap allocation in a steady `Render`
  - the threaded null device starts and stops cleanly, also under TSan

### PR 3: Linux and Windows backends
Each file has an `#if FLING_WINDOWS` or `#if FLING_LINUX` guard. `auto` is WASAPI → null, or
Pulse → ALSA → null. A failed open logs a warning and tries the next one.

- **WASAPI:** shared mode, event driven, float32 with `AUTOCONVERTPCM`, `CoInitializeEx` (MTA) and
  MMCSS "Pro Audio" on the audio thread. Link `ole32` and `avrt`. Check the MinGW build: some GUIDs
  can be missing.
  - A **lost** device gives `AUDCLNT_E_DEVICE_INVALIDATED`: reopen.
  - A **changed default** device gives no error, because the old device still works. Register an
    `IMMNotificationClient` that sets an atomic flag, and reopen on the audio thread. (The old plan
    treated the two cases as one, so plugging in headphones could leave the sound on the speakers.)
- **PulseAudio:** `libpulse.so.0` through `DynamicLibrary`, with the X-macro table pattern of
  `VulkanFunctions.inl`. The few ABI types are declared locally, so the build needs no `-dev` package.
  This also covers PipeWire, through its Pulse server.
- **ALSA:** `libasound.so.2`, the same pattern. `snd_pcm_set_params`, `snd_pcm_writei`,
  `snd_pcm_recover`.
- Tests: the choice of backend, with a fake device factory. The real devices are checked by hand.

### PR 4: ECS integration and the Sandbox demo
- The components, the two systems, `RegisterAudio`, `AudioScene`, and the calls in `Engine.cpp`.
- Startup: make `AudioEngine` and the cue link before `World::Init`. Shutdown: after
  `World::Shutdown` (the game thread has joined) and before `ResourceManager::Shutdown`.
- `--null-audio`, `--dump-audio`, and the `[Audio]` settings.
- Sandbox: looping music, an emitter on a moving entity, a key that plays a cue, and a key
  for a pause menu (effects held, overlay music, a UI click). Test assets must have a license that allows redistribution.
- Tests:
  - a cue pushed in a tick plays once, in `direct`, `inline` and `threaded`
  - no cue is lost when the frame side skips packets
  - a cue is held until its tick is shown
  - a second play session plays cues from its first tick
  - a repeated tick does not send its cues again
  - destroying an emitter stops its voice; a music change crossfades
  - a paused emitter stays paused when its bus resumes; the Ui bus plays while Effects is paused
  - the music goes on from its place when the overlay ends
  - a cue sent to a paused bus plays when the bus resumes
  - the tick ledger of a level with sounds is the same in every exec mode
- Update the checked-in schedule dump if it changes.

PR 3 and PR 4 both need only PR 2, so they can go in parallel.

### Docs, with PR 4
- New `Skills/audio.md`. Add the module to `Skills/architecture.md`.
- `Skills/threading.md`, ECS rule 3, says that results such as "a voice ended" go back to the tick's
  thread. Correct it: audio results stop at the frame side.
- `Skills/threading.md`: the audio example sends a lambda. Change it to a data request.

## 8. Done when

- `ctest` passes, with the offline mixer giving the same samples on every run of a build.
- `./build/Sandbox --null-render --unattended --exec direct --frames 120 --seed 1 --dump-audio out.wav`
  exits with 0 on a machine with no sound device. Two runs give the same file, and it is not silent.
- Sandbox plays music, a moving 3D emitter and a one-shot, on Linux and on Windows. Its pause key
  holds the world sounds and plays menu music, and a second press resumes both from their place.
- On Windows, a change of the default output device moves the sound to the new device.
- On Linux, `Backend=alsa` works, and with no Pulse library the engine falls back with a warning.
- A TSan build of AudioTests has no reports.

## 9. Later

Effects on buses (reverb, low-pass), Doppler, voice priority, ducking, named pause groups
(for finer control than a bus), preview in the editor,
exact start times inside a period, a rollback that cancels a sound that did
not happen (`improve-time.md`, "Audio"), CoreAudio, HRTF.
