#pragma once

#include "AntiAliasingMethod.h"
#include "BlendPoint.h"
#include "ExecMode.h"
#include "FlingTypes.h"
#include "Input/InputMessage.h"
#include "Strings/String.h"

#include <optional>
#include <vector>

namespace Fling
{
    class CommandLine;

    /** The format of log lines on the console and in the log file. */
    enum class LogFormat : uint8
    {
        /** Human-readable text lines. */
        Text,

        /** One JSON object per line, for scripts and agents. */
        Json,
    };

    /**
     * Launch flags that change how the engine runs: headless, unattended, a set
     * number of ticks, and a fixed seed. Parse them from the command line with
     * LaunchOptions::Parse.
     *
     *   --null-render       No window, no swapchain, no GPU work
     *   --offscreen         Render with the GPU into images the engine owns: no window and no
     *                       surface. Timing is the same as --null-render (a virtual clock, no
     *                       frame cap), so a run gives the same ticks. For --screenshot
     *   --resolution WxH    The size of the frames (--offscreen) or of the window, for example 1280x720.
     *                       Overrides [Engine] WindowWidth and WindowHeight. A window is still
     *                       made smaller to fit the screen
     *   --screenshot F      Save the rendered frame as a PNG file F (relative to the project).
     *                       Needs a renderer (--offscreen or a window), not --null-render
     *   --screenshot-ticks L  The ticks to save a frame at, a comma list such as 30,60,120: the
     *                       first frame that shows each tick. With more than one tick, or with
     *                       {tick} in F, each file name gets the tick. Without it: the last tick
     *                       of the run (needs --frames)
     *   --screenshot-blend L  Exact blend points to save, a comma list of TICK:FACTOR such as
     *                       20:0.5,60:0.25: the first frame that holds tick TICK - 1 and tick TICK
     *                       draws them blended by FACTOR (0 to 1) instead of the factor of its
     *                       time, and is saved. The same point gives the same pixels in every
     *                       exec mode and at any frame rate. Not with --screenshot-ticks
     *   --dump-state F      Write the simulation state (every saved component and singleton) as
     *                       JSON to file F, on the game thread right after a tick. Works with
     *                       --null-render
     *   --dump-state-ticks L  The ticks to write the state at (the same rules as --screenshot-ticks)
     *   --unattended        No modal dialogs. A crash prints a stack trace and exits with code 2
     *   --frames N          Run N frames, then exit, in every exec mode. No tick runs after
     *                       tick N / frames-per-tick (rounded up), and the run ends once that
     *                       tick is shown
     *   --frames-per-tick N With --null-render, run one fixed tick every N frames (default 1),
     *                       so frame systems see the input of the frames between ticks.
     *                       --frames still counts frames
     *   --seed S            Seed the random number generator
     *   --log-format json   Write logs as JSON lines
     *   --level F           Load level file F (relative to Assets/) instead of [Game] StartLevel
     *   --log-input [all]   Log each input message. "all" also logs mouse movement.
     *                       Device connects and disconnects are always logged
     *   --replay-input F    Play the input messages in file F from the first tick
     *   --record-input F    Record the input messages, and save them to file F at exit
     *                       (--replay-input and --record-input are errors in shipping builds)
     *   --dump-schedule     Print the ECS schedule (phases, stages, and why), then exit.
     *                       Exits with code 1 if the schedule has errors
     *   --validate-schedule Check the ECS schedule, print any errors, then exit with
     *                       code 0 (no errors) or 1. The build runs this (fling_validate_schedule)
     *   --dump-ticks F      Write one line per tick to file F: the tick, its input cut, its
     *                       input counts and the state hash (the tick ledger), to diff two runs
     *   --exec M            How play runs: threaded (ticks on a game thread), direct or inline
     *                       (one thread, frame systems on a published copy). Overrides [Engine] Exec
     *   --sim-hz N          The fixed simulation rate, ticks a second. Overrides [Engine] SimHz
     *   --max-fps N         At most N frames a second on the main thread; 0: no cap. Overrides
     *                       [Engine] MaxFps. RunSettings has the defaults and the valid ranges
     *   --vsync on|off      Present waits for the display's refresh (on) or not (off: frames
     *                       may tear, for the lowest latency). Overrides [Engine] VSync
     *   --interpolation on|off
     *                       Draw between the latest two published ticks (on) or the latest tick
     *                       only. Overrides [Engine] Interpolation
     *   --frustum-culling on|off
     *                       Skip the meshes outside the camera's view (on) or draw every mesh
     *                       (off). Overrides [Engine] FrustumCulling
     *   --occlusion-culling on|off
     *                       Skip the meshes that other meshes hide (on) or draw every mesh
     *                       (off). Overrides [Engine] OcclusionCulling
     *   --gpu-blend on|off  Blend the meshes that move between two ticks on the GPU (on) or on the CPU
     *                       (off). Needs occlusion culling. Overrides [Engine] GpuBlend
     *   --shadows on|off    Shadows of the sun and of point lights. Overrides [Graphics] Shadows
     *   --light-culling on|off
     *                       Each pixel reads only the lights near it. Overrides [Graphics] LightCulling
     *   --anti-aliasing off|fxaa|fxaa-fast
     *                       Soften the edges of the scene with FXAA (fxaa, fxaa-fast) or not (off). Overrides
     *                       [Graphics] AntiAliasing
     *   --draw-colliders on|off
     *                       Draw the wireframe of each physics collider. Overrides [Engine] DrawColliders
     *   --null-audio        Play the sounds on no device: the game runs the same, and nothing is heard.
     *                       --no-audio is the same flag. Overrides [Audio] Backend
     *   --volume V          The master volume, 0 (silent) to 1. Overrides [Audio] MasterVolume. It can
     *                       change while the game runs (RunControls::SetMasterVolume)
     *   --dump-audio F      Headless only: write what the run sounds like to the WAV file F (relative to
     *                       the project). With --exec direct, each run gives the same file
     *   --profile           Time the FLING_PROFILE_SCOPE scopes and print a table of them at exit
     *   --profile-capture F Record the run to the profile capture F (.flingprof), relative to the project.
     *                       Read it with FlingProf
     *   --profile-frames A:B  Record only frames A to B of --profile-capture (the first frame is 1)
     *   --profile-net       Each profile capture, also one that F9 starts, records the network too. Read it with
     *                       FlingProf net
     *   --remote [PORT]     Let the fling command line tool read and change the running game, over a
     *                       socket on this computer only (Skills/remote-control.md). With no PORT,
     *                       the system picks a free one. An error in shipping builds
     *   --thread-jitter S:U --exec threaded only: sleep a random 0..U microseconds (seed S) before each wake
     *                       and after each publish on the game thread, and before each frame
     */
    struct LaunchOptions
    {
        bool NullRender = false;

        /** Render into offscreen images: no window, no surface (--offscreen). */
        bool Offscreen = false;

        /** --resolution: the frame or window size. 0 means use the config. */
        uint32 ResolutionWidth = 0;
        uint32 ResolutionHeight = 0;

        /** The PNG file to save rendered frames to (--screenshot). Empty means none. */
        String Screenshot;

        /** The ticks to save a frame at (--screenshot-ticks). Empty: the last tick of the run. Sorted. */
        std::vector<uint64> ScreenshotTicks;

        /** The blend points to save (--screenshot-blend). Sorted by tick, one point a tick. */
        std::vector<BlendPoint> ScreenshotBlend;

        /** The JSON file to write the simulation state to (--dump-state). Empty means none. */
        String DumpState;

        /** The ticks to write the state at (--dump-state-ticks). Empty: the last tick of the run. Sorted. */
        std::vector<uint64> DumpStateTicks;

        /** True with no window (--null-render, --offscreen): a virtual clock and no frame cap. */
        bool IsHeadless() const { return NullRender || Offscreen; }

        bool Unattended = false;

        /** Play the sounds on no device (--null-audio, --no-audio). */
        bool NullAudio = false;

        /** The master volume, 0 to 1 (--volume). Empty: not on the command line. */
        std::optional<float> MasterVolume;

        /** The WAV file to write the sound of a headless run to (--dump-audio). Empty means none. */
        String DumpAudio;

        /** Time the profiled scopes and print the table at exit (--profile). See Profiler.h. */
        bool Profile = false;

        /** The profile capture to record (--profile-capture). Empty means none. */
        String ProfileCapture;

        /** The first and the last frame to record (--profile-frames). 0: from the first, or to the last, frame. */
        uint32 ProfileFirstFrame = 0;
        uint32 ProfileLastFrame = 0;

        /** Record the network in each profile capture (--profile-net). */
        bool ProfileNet = false;

        /** Number of frames to run before the engine exits (--frames). 0 means no limit. */
        uint32 Frames = 0;

        /** With NullRender: frames per fixed tick (--frames-per-tick). 1 or more. */
        uint32 FramesPerTick = 1;

        /** True when --seed was given. If false, the seed comes from the operating system. */
        bool HasSeed = false;

        uint32 Seed = 0;

        LogFormat Format = LogFormat::Text;

        InputLogLevel InputLog = InputLogLevel::Off;

        /** The level to load at start (--level), relative to the assets folder. Empty means use the config. */
        String Level;

        /** The input file to play (--replay-input). Empty means no replay. */
        String ReplayInput;

        /** The file to save an input recording to (--record-input). Empty means no recording. */
        String RecordInput;

        /** The port of remote control (--remote), 0 for any free port. Empty: remote control is off. */
        std::optional<uint16> RemotePort;

        /** Print the ECS schedule, then exit (--dump-schedule). */
        bool DumpSchedule = false;

        /** Check the ECS schedule, then exit (--validate-schedule). */
        bool ValidateSchedule = false;

        /** The file to write the tick ledger rows to (--dump-ticks). Empty means none. */
        String DumpTicks;

        /** How play runs (--exec). Empty: not on the command line (RunSettings picks it). */
        std::optional<ExecMode> Exec;

        /** The simulation rate (--sim-hz). Empty: not on the command line. RunSettings checks the range. */
        std::optional<uint32> SimHz;

        /** The frame cap (--max-fps), 0 for none. Empty: not on the command line. RunSettings checks the range. */
        std::optional<uint32> MaxFps;

        /** --vsync on or off. Empty: not on the command line. */
        std::optional<bool> VSync;

        /** --interpolation on or off. Empty: not on the command line. */
        std::optional<bool> Interpolation;

        /** --frustum-culling on or off. Empty: not on the command line. */
        std::optional<bool> FrustumCulling;

        /** --occlusion-culling on or off. Empty: not on the command line. */
        std::optional<bool> OcclusionCulling;

        /** --gpu-blend on or off. Empty: not on the command line. */
        std::optional<bool> GpuBlend;

        /** --anti-aliasing off, fxaa or fxaa-fast. Empty: not on the command line. */
        std::optional<AntiAliasingMethod> AntiAliasing;

        /** --shadows on or off. Empty: not on the command line. */
        std::optional<bool> Shadows;

        /** --light-culling on or off. Empty: not on the command line. */
        std::optional<bool> LightCulling;

        /** --draw-colliders on or off. Empty: not on the command line. */
        std::optional<bool> DrawColliders;

        /** --thread-jitter: the seed and the longest sleep in microseconds. 0 microseconds means off. */
        uint32 JitterSeed = 0;
        uint32 JitterMaxMicroseconds = 0;

        /** The language code to show text in (--language), for example "fr". Empty means use the config. */
        String Language;

        /**
         * A CSV file to write every string table entry to (--loc-export), for translators.
         * The engine writes it and exits, with no window.
         */
        String LocExport;

        /**
         * A CSV file of translations to read into the string tables (--loc-import). The
         * engine writes the JSON tables of each language in the file and exits, with no
         * window.
         */
        String LocImport;

        /**
         * A source folder to search for string table entries (--loc-gather). Entries that
         * the source language does not have are added to its tables, with the source text
         * from the code. The engine writes them and exits, with no window.
         */
        String LocGather;

        /** True when a localization flag asks the engine to do its work and exit. */
        bool IsLocalizationTool() const { return !LocExport.empty() || !LocImport.empty() || !LocGather.empty(); }

        /**
         * Read the launch flags from a command line. Flags that are not given keep
         * their default values.
         *
         * @param t_CmdLine     The command line to read
         * @param t_Out         Receives the options
         * @param t_OutError    Receives a message for the first flag that is not valid
         * @return False if a flag has a value that is not valid
         */
        static bool Parse(const CommandLine& t_CmdLine, LaunchOptions& t_Out, String& t_OutError);
    };

    /**
     * The file name of one capture (--screenshot, --dump-state) at a tick. "{tick}" in the path
     * is replaced with the tick. Without it, when there is more than one tick, "_tick<N>" goes
     * before the extension (shot.png: shot_tick30.png). Otherwise the path is used as it is.
     */
    String CaptureFilePath(StringView t_Path, uint64 t_Tick, bool t_ManyTicks);

    /** Read a volume: a number from 0 to 1, with a point, in every locale. False for any other text. */
    bool ParseVolume(StringView t_Text, float& t_Out);

    /** Read "on" or "off" (a switch setting such as --vsync or [Engine] VSync). False for any other text. */
    inline bool ParseOnOff(const StringView t_Text, bool& t_Out)
    {
        if (t_Text == "on" || t_Text == "off")
        {
            t_Out = t_Text == "on";
            return true;
        }
        return false;
    }
} // namespace Fling
