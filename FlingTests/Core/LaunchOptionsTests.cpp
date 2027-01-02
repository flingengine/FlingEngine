#include "../Common/LaunchArgs.h"
#include "LaunchOptions.h"
#include "Misc/CommandLine.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>
#include <vector>

using Fling::String;
using Fling::StringView;

using TestArgs::ParseLaunchArgs;

TEST_CASE("Launch Options", "[Launch Options]")
{
    using namespace Fling;

    LaunchOptions Options;
    String Error;

    SECTION("Defaults with no flags")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));

        REQUIRE_FALSE(Options.NullRender);
        REQUIRE_FALSE(Options.Unattended);
        REQUIRE(Options.Frames == 0);
        REQUIRE_FALSE(Options.HasSeed);
        REQUIRE(Options.Format == LogFormat::Text);
        REQUIRE(Error.empty());
    }

    SECTION("All headless flags")
    {
        REQUIRE(ParseLaunchArgs(
            {"--null-render", "--unattended", "--frames", "300", "--seed", "42", "--log-format", "json"},
            Options,
            Error));

        REQUIRE(Options.NullRender);
        REQUIRE(Options.Unattended);
        REQUIRE(Options.Frames == 300);
        REQUIRE(Options.HasSeed);
        REQUIRE(Options.Seed == 42);
        REQUIRE(Options.Format == LogFormat::Json);
    }

    SECTION("Schedule flags")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE_FALSE(Options.DumpSchedule);
        REQUIRE_FALSE(Options.ValidateSchedule);

        REQUIRE(ParseLaunchArgs({"--dump-schedule", "--validate-schedule"}, Options, Error));
        REQUIRE(Options.DumpSchedule);
        REQUIRE(Options.ValidateSchedule);
    }

    SECTION("Profile flags")
    {
#if WITH_PROFILER
        REQUIRE(ParseLaunchArgs({"--profile-capture", "a.flingprof"}, Options, Error));
        REQUIRE(Options.ProfileCapture == "a.flingprof");
        REQUIRE(Options.ProfileFirstFrame == 0);
        REQUIRE(Options.ProfileLastFrame == 0);

        REQUIRE(ParseLaunchArgs({"--profile-capture", "a.flingprof", "--profile-frames", "100:200"}, Options, Error));
        REQUIRE(Options.ProfileFirstFrame == 100);
        REQUIRE(Options.ProfileLastFrame == 200);

        REQUIRE_FALSE(ParseLaunchArgs({"--profile-frames", "100:200"}, Options, Error));

        REQUIRE_FALSE(Options.ProfileNet);
        REQUIRE(ParseLaunchArgs({"--profile-capture", "a.flingprof", "--profile-net"}, Options, Error));
        REQUIRE(Options.ProfileNet);
        // Alone too, for the captures of the profile key
        REQUIRE(ParseLaunchArgs({"--profile-net"}, Options, Error));
        REQUIRE(Options.ProfileNet);
        for (const char* const Bad : {"100", "0:5", "5:4", "a:b", ":", "5:"})
        {
            REQUIRE_FALSE(
                ParseLaunchArgs({"--profile-capture", "a.flingprof", "--profile-frames", Bad}, Options, Error));
        }
        REQUIRE_FALSE(ParseLaunchArgs({"--profile-capture"}, Options, Error));
#else
        REQUIRE_FALSE(ParseLaunchArgs({"--profile-capture", "a.flingprof"}, Options, Error));
        REQUIRE_FALSE(ParseLaunchArgs({"--profile-net"}, Options, Error));
#endif
    }

    SECTION("Audio flags")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE_FALSE(Options.NullAudio);
        REQUIRE_FALSE(Options.MasterVolume.has_value());
        REQUIRE(Options.DumpAudio.empty());

        REQUIRE(ParseLaunchArgs({"--null-audio"}, Options, Error));
        REQUIRE(Options.NullAudio);
        REQUIRE(ParseLaunchArgs({"--no-audio", "--volume", "0.25"}, Options, Error));
        REQUIRE(Options.NullAudio);
        REQUIRE(Options.MasterVolume == 0.25f);
        REQUIRE(ParseLaunchArgs({"--volume=1"}, Options, Error));
        REQUIRE(Options.MasterVolume == 1.0f);

        for (const char* const Bad : {"1.5", "-0.5", "loud", "0.5x", "nan", ""})
        {
            CAPTURE(Bad);
            REQUIRE_FALSE(ParseLaunchArgs({"--volume", Bad}, Options, Error));
            REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--volume needs a number from 0 to 1"));
        }
        REQUIRE_FALSE(ParseLaunchArgs({"--volume"}, Options, Error));

        REQUIRE(ParseLaunchArgs({"--null-render", "--dump-audio", "a.wav"}, Options, Error));
        REQUIRE(Options.DumpAudio == "a.wav");
        // A window runs in real time, with a device
        REQUIRE_FALSE(ParseLaunchArgs({"--dump-audio", "a.wav"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--dump-audio needs a headless run"));
    }

    SECTION("Level override")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE(Options.Level.empty());

        REQUIRE(ParseLaunchArgs({"--level", "Levels/PhysicsTest.json"}, Options, Error));
        REQUIRE(Options.Level == "Levels/PhysicsTest.json");
    }

    SECTION("Level with no path is an error")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--level"}, Options, Error));
        REQUIRE(Error.find("--level needs a file path") != String::npos);
    }

    SECTION("Language")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE(Options.Language.empty());

        REQUIRE(ParseLaunchArgs({"--language", "fr"}, Options, Error));
        REQUIRE(Options.Language == "fr");
        REQUIRE_FALSE(Options.IsLocalizationTool());

        REQUIRE_FALSE(ParseLaunchArgs({"--language"}, Options, Error));
        REQUIRE(Error.find("--language needs a language code") != String::npos);
    }

    SECTION("Localization tools run with no window")
    {
        REQUIRE(ParseLaunchArgs({"--loc-export", "Strings.csv"}, Options, Error));
        REQUIRE(Options.LocExport == "Strings.csv");
        REQUIRE(Options.IsLocalizationTool());
        REQUIRE(Options.NullRender);

        LaunchOptions ImportOptions;
        REQUIRE(ParseLaunchArgs({"--loc-import", "Strings.csv"}, ImportOptions, Error));
        REQUIRE(ImportOptions.LocImport == "Strings.csv");
        REQUIRE(ImportOptions.NullRender);

        LaunchOptions GatherOptions;
        REQUIRE(ParseLaunchArgs({"--loc-gather", "Sandbox"}, GatherOptions, Error));
        REQUIRE(GatherOptions.LocGather == "Sandbox");
        REQUIRE(GatherOptions.IsLocalizationTool());
        REQUIRE(GatherOptions.NullRender);

        REQUIRE_FALSE(ParseLaunchArgs({"--loc-export"}, Options, Error));
        REQUIRE(Error.find("--loc-export needs a file path") != String::npos);
    }

    SECTION("Equals syntax")
    {
        REQUIRE(ParseLaunchArgs({"--frames=5", "--seed=0", "--null-render=false"}, Options, Error));

        REQUIRE(Options.Frames == 5);
        REQUIRE(Options.HasSeed);
        REQUIRE(Options.Seed == 0);
        REQUIRE_FALSE(Options.NullRender);
    }

    SECTION("Largest seed")
    {
        REQUIRE(ParseLaunchArgs({"--seed", "4294967295"}, Options, Error));
        REQUIRE(Options.Seed == 4294967295u);
    }

    SECTION("Frames that is not a number")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--frames", "abc"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--frames"));
    }

    SECTION("Frames with no value")
    {
        // "--frames" with no value has the value "true", which is not a number
        REQUIRE_FALSE(ParseLaunchArgs({"--frames"}, Options, Error));
    }

    SECTION("Negative frames")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--frames=-1"}, Options, Error));
    }

    SECTION("Frames with text after the number")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--frames", "10x"}, Options, Error));
    }

    SECTION("Seed that is too large")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--seed", "4294967296"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--seed"));
    }

#if WITH_INPUT_RECORDING
    SECTION("Replay and record input paths")
    {
        REQUIRE(ParseLaunchArgs({"--replay-input", "a.input.jsonl", "--record-input=b.input.jsonl"}, Options, Error));
        REQUIRE(Options.ReplayInput == "a.input.jsonl");
        REQUIRE(Options.RecordInput == "b.input.jsonl");
    }

    SECTION("Input paths default to empty")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE(Options.ReplayInput.empty());
        REQUIRE(Options.RecordInput.empty());
    }

    SECTION("Replay input with no value")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--replay-input"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--replay-input needs a file path"));
    }

    SECTION("Record input with an empty value")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--record-input="}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--record-input needs a file path"));
    }
#else
    SECTION("Replay and record input are errors in shipping builds")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--replay-input", "a.input.jsonl"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--replay-input is not available in shipping builds"));
        REQUIRE_FALSE(ParseLaunchArgs({"--record-input", "b.input.jsonl"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--record-input is not available in shipping builds"));
    }
#endif

    SECTION("Unknown log format")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--log-format", "xml"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--log-format"));
    }

    SECTION("Bool flag with a bad value")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--null-render=maybe"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--null-render"));
    }

    SECTION("Input logging")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE(Options.InputLog == InputLogLevel::Off);

        REQUIRE(ParseLaunchArgs({"--log-input"}, Options, Error));
        REQUIRE(Options.InputLog == InputLogLevel::Events);

        REQUIRE(ParseLaunchArgs({"--log-input=all"}, Options, Error));
        REQUIRE(Options.InputLog == InputLogLevel::All);

        REQUIRE(ParseLaunchArgs({"--log-input=off"}, Options, Error));
        REQUIRE(Options.InputLog == InputLogLevel::Off);
    }

    SECTION("Unknown input log level")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--log-input=loud"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--log-input"));
    }

    SECTION("Execution mode, simulation rate, frame cap and thread jitter")
    {
        // Not given: empty, so RunSettings takes the config file or the default
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE_FALSE(Options.Exec.has_value());
        REQUIRE_FALSE(Options.SimHz.has_value());
        REQUIRE_FALSE(Options.MaxFps.has_value());
        REQUIRE(Options.JitterMaxMicroseconds == 0);

        REQUIRE(ParseLaunchArgs({"--exec", "inline"}, Options, Error));
        REQUIRE(Options.Exec == ExecMode::Inline);

        REQUIRE(ParseLaunchArgs(
            {"--exec", "threaded", "--sim-hz", "60", "--max-fps", "144", "--thread-jitter", "7:2000"}, Options, Error));
        REQUIRE(Options.Exec == ExecMode::Threaded);
        REQUIRE(Options.SimHz == 60u);
        REQUIRE(Options.MaxFps == 144u);
        REQUIRE(Options.JitterSeed == 7);
        REQUIRE(Options.JitterMaxMicroseconds == 2000);

        // The range is RunSettings' rule; here only a whole number is required
        REQUIRE(ParseLaunchArgs({"--max-fps", "0", "--sim-hz", "0"}, Options, Error));
        REQUIRE(Options.MaxFps == 0u);
        REQUIRE(Options.SimHz == 0u);
        REQUIRE_FALSE(ParseLaunchArgs({"--sim-hz", "-30"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--sim-hz"));
        REQUIRE_FALSE(ParseLaunchArgs({"--max-fps", "fast"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--max-fps"));

        REQUIRE_FALSE(ParseLaunchArgs({"--exec", "parallel"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--exec"));

        REQUIRE_FALSE(ParseLaunchArgs({"--thread-jitter", "2000"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--thread-jitter"));

        // Not silently ignored: it names the flags that set the rates
        REQUIRE_FALSE(ParseLaunchArgs({"--render-hz", "60"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--max-fps"));

        // VSync is the one present setting
        REQUIRE_FALSE(ParseLaunchArgs({"--present-mode", "mailbox"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--present-mode is not a flag: --vsync on|off"));
    }
}

TEST_CASE("Launch Options: offscreen rendering and captures", "[Launch Options]")
{
    using namespace Fling;

    LaunchOptions Options;
    String Error;

    SECTION("Defaults: a window, no captures")
    {
        REQUIRE(ParseLaunchArgs({}, Options, Error));
        REQUIRE_FALSE(Options.Offscreen);
        REQUIRE_FALSE(Options.IsHeadless());
        REQUIRE(Options.ResolutionWidth == 0);
        REQUIRE(Options.Screenshot.empty());
        REQUIRE(Options.DumpState.empty());
    }

    SECTION("--offscreen is headless, and renders")
    {
        REQUIRE(ParseLaunchArgs({"--offscreen", "--resolution", "1280x720"}, Options, Error));
        REQUIRE(Options.Offscreen);
        REQUIRE_FALSE(Options.NullRender);
        REQUIRE(Options.IsHeadless());
        REQUIRE(Options.ResolutionWidth == 1280);
        REQUIRE(Options.ResolutionHeight == 720);

        REQUIRE(ParseLaunchArgs({"--null-render"}, Options, Error));
        REQUIRE(Options.IsHeadless());

        REQUIRE_FALSE(ParseLaunchArgs({"--offscreen", "--null-render"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("cannot be used together"));
    }

    SECTION("--resolution must be <width>x<height>")
    {
        for (const char* Bad : {"1280", "1280x", "x720", "0x720", "1280x0", "99999x10", "wide"})
        {
            REQUIRE_FALSE(ParseLaunchArgs({"--resolution", Bad}, Options, Error));
            REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--resolution"));
        }
    }

    SECTION("Exact blend points: TICK:FACTOR, sorted by tick")
    {
        REQUIRE(
            ParseLaunchArgs({"--offscreen", "--screenshot", "b.png", "--screenshot-blend", "60:0.25,20:0.5,30:1,40:0"},
                            Options,
                            Error));
        REQUIRE(Options.ScreenshotBlend.size() == 4);
        REQUIRE(Options.ScreenshotBlend[0].Tick == 20);
        REQUIRE(Options.ScreenshotBlend[0].Factor == 0.5f);
        REQUIRE(Options.ScreenshotBlend[1].Factor == 1.0f);
        REQUIRE(Options.ScreenshotBlend[2].Factor == 0.0f);
        REQUIRE(Options.ScreenshotBlend[3].Tick == 60);
        REQUIRE(Options.ScreenshotBlend[3].Factor == 0.25f);

        for (const char* Bad : {"20", "20:", ":0.5", "0:0.5", "20:1.5", "20:-0.1", "20:half", "20:0.5,20:0.25", "true"})
        {
            INFO(Bad);
            REQUIRE_FALSE(
                ParseLaunchArgs({"--offscreen", "--screenshot", "b.png", "--screenshot-blend", Bad}, Options, Error));
            REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--screenshot-blend"));
        }
        REQUIRE_FALSE(ParseLaunchArgs({"--offscreen", "--screenshot-blend", "20:0.5"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("needs --screenshot"));
        REQUIRE_FALSE(ParseLaunchArgs(
            {"--offscreen", "--screenshot", "b.png", "--screenshot-blend", "20:0.5", "--screenshot-ticks", "20"},
            Options,
            Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("cannot be used together"));
    }

    SECTION("Captures at a tick list, sorted, with no repeats")
    {
        REQUIRE(ParseLaunchArgs({"--offscreen",
                                 "--screenshot",
                                 "shot.png",
                                 "--screenshot-ticks",
                                 "60,30,60",
                                 "--dump-state",
                                 "state.json",
                                 "--dump-state-ticks",
                                 "5"},
                                Options,
                                Error));
        REQUIRE(Options.Screenshot == "shot.png");
        REQUIRE(Options.ScreenshotTicks == std::vector<uint64>{30, 60});
        REQUIRE(Options.DumpState == "state.json");
        REQUIRE(Options.DumpStateTicks == std::vector<uint64>{5});

        for (const char* Bad : {"0", "1,,2", "a", "3,"})
        {
            REQUIRE_FALSE(ParseLaunchArgs({"--dump-state", "s.json", "--dump-state-ticks", Bad}, Options, Error));
            REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--dump-state-ticks"));
        }
    }

    SECTION("A capture with no tick list is at the last tick, so it needs --frames")
    {
        REQUIRE(ParseLaunchArgs({"--null-render", "--frames", "30", "--dump-state", "s.json"}, Options, Error));
        REQUIRE(Options.DumpStateTicks.empty());

        REQUIRE_FALSE(ParseLaunchArgs({"--null-render", "--dump-state", "s.json"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--dump-state needs --frames"));
        REQUIRE_FALSE(ParseLaunchArgs({"--offscreen", "--screenshot", "s.png"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--screenshot needs --frames"));
    }

    SECTION("Misused capture flags are errors")
    {
        REQUIRE_FALSE(ParseLaunchArgs({"--screenshot-ticks", "3"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("needs --screenshot"));
        REQUIRE_FALSE(ParseLaunchArgs({"--dump-state-ticks", "3"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("needs --dump-state"));

        // There is no frame to save without a renderer; the state dump is the text view
        REQUIRE_FALSE(ParseLaunchArgs({"--null-render", "--frames", "5", "--screenshot", "s.png"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("--offscreen"));
        REQUIRE_FALSE(ParseLaunchArgs({"--screenshot"}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("needs a file path"));
    }
}

TEST_CASE("Capture file names", "[Launch Options]")
{
    using Fling::CaptureFilePath;

    // One tick: the path as it is
    REQUIRE(CaptureFilePath("Saved/shot.png", 30, false) == "Saved/shot.png");
    // More than one: the tick before the extension
    REQUIRE(CaptureFilePath("Saved/shot.png", 30, true) == "Saved/shot_tick30.png");
    REQUIRE(CaptureFilePath("state", 7, true) == "state_tick7");
    // A dot in a folder name is not an extension
    REQUIRE(CaptureFilePath("out.d/state", 7, true) == "out.d/state_tick7");
    REQUIRE(CaptureFilePath("out.d\\state", 7, true) == "out.d\\state_tick7");
    // {tick} puts the tick where the caller wants it, with one tick or many
    REQUIRE(CaptureFilePath("frames/{tick}.png", 120, false) == "frames/120.png");
    REQUIRE(CaptureFilePath("frames/f{tick}.png", 5, true) == "frames/f5.png");
}

TEST_CASE("Launch Options: remote control", "[Launch Options]")
{
    Fling::LaunchOptions Options;
    Fling::String Error;
    REQUIRE(ParseLaunchArgs({}, Options, Error));
    REQUIRE_FALSE(Options.RemotePort.has_value());

#if WITH_DEV_TOOLS
    REQUIRE(ParseLaunchArgs({"--remote"}, Options, Error));
    REQUIRE(Options.RemotePort == 0);
    REQUIRE(ParseLaunchArgs({"--remote", "--unattended"}, Options, Error));
    REQUIRE(Options.RemotePort == 0);
    REQUIRE(ParseLaunchArgs({"--remote", "4567"}, Options, Error));
    REQUIRE(Options.RemotePort == 4567);
    for (const char* Wrong : {"--remote=65536", "--remote=-1", "--remote=yes"})
    {
        CAPTURE(Wrong);
        REQUIRE_FALSE(ParseLaunchArgs({Wrong}, Options, Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("0 to 65535"));
    }
#else
    REQUIRE_FALSE(ParseLaunchArgs({"--remote"}, Options, Error));
    REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("shipping"));
#endif
}
