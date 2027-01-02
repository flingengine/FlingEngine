#include "Misc/Process.h"
#include "Profiling/CaptureFormat.h"
#include "Strings/String.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

using namespace Fling;
using Catch::Matchers::ContainsSubstring;

// These tests run the FlingProf program on captures that they write by hand, so that the times are exact.

namespace
{
    constexpr uint32 Frame = 1;
    constexpr uint32 Earlier = 2;
    constexpr uint32 Inner = 3;

    struct Event
    {
        uint32 Name;
        int64 StartNs;
        int64 DurationNs;
        uint32 Depth;
        uint64 Number = 0;
    };

    /** A capture file of one thread in the temporary folder, removed at the end of the test. */
    class CaptureFile
    {
    public:
        /** t_Events: in the order in which they ended, as the profiler writes them. */
        CaptureFile(const StringView t_Name, const std::vector<Event>& t_Events, const bool t_HasNetwork = false)
            : m_Path(PathToUtf8(std::filesystem::temp_directory_path() / ("fling_" + String(t_Name) + ".flingprof")))
        {
            using namespace CaptureFormat;
            Writer Header;
            Header.Fixed32(Version);
            String Bytes = String(Magic, sizeof(Magic)) + Header.Bytes();
            const auto Block = [&Bytes](const BlockType t_Type, const Writer& t_Content)
            {
                Writer Start;
                Start.Fixed32(static_cast<uint32>(t_Type));
                Start.Fixed32(static_cast<uint32>(t_Content.Bytes().size()));
                Bytes += Start.Bytes() + t_Content.Bytes();
            };

            Writer Names;
            for (const auto& [Id, Name] : {std::pair{Frame, "Frame"}, {Earlier, "Test.Earlier"}, {Inner, "Test.Inner"}})
            {
                Names.Var(Id);
                Names.Text(Name);
            }
            Block(BlockType::Names, Names);

            Writer Thread;
            Thread.Var(0);
            Thread.Text("Main");
            for (int32 i = 0; i < 4; ++i)
            {
                Thread.Var(0);
            }
            Block(BlockType::Thread, Thread);

            Writer Events;
            Events.Var(0);
            Events.Var(t_Events.size());
            int64 PreviousNs = 0;
            for (const Event& Each : t_Events)
            {
                Events.Byte(static_cast<uint8>(static_cast<uint8>(EventKind::Scope) | (Each.Number ? HasNumber : 0)));
                Events.Var(Each.Name);
                Events.SignedVar(Each.StartNs - PreviousNs);
                PreviousNs = Each.StartNs;
                Events.Var(static_cast<uint64>(Each.DurationNs));
                Events.Var(Each.Depth);
                if (Each.Number != 0)
                {
                    Events.Var(Each.Number);
                }
            }
            Block(BlockType::Events, Events);

            if (t_HasNetwork)
            {
                // 1172 bytes at 1000 ns, of which the stream has 1000
                Writer Net;
                Net.Var(2);
                for (const auto& [Kind, Size] : {std::pair<uint32, uint32>{6, 8000}, {0, 1172}})
                {
                    Net.Byte(static_cast<uint8>(Kind));
                    Net.Var(1);
                    Net.SignedVar(Kind == 6 ? 1000 : 0);
                    Net.Var(Inner);
                    Net.Var(1);
                    Net.Var(Size);
                    Net.Var(0);
                }
                Block(BlockType::Net, Net);
            }

            Writer End;
            End.Var(2000);
            End.Var(0);
            Block(BlockType::End, End);

            std::ofstream(PathFromUtf8(m_Path), std::ios::binary | std::ios::trunc) << Bytes;
        }

        ~CaptureFile()
        {
            std::error_code Ignored;
            std::filesystem::remove(PathFromUtf8(m_Path), Ignored);
        }

        const String& Path() const { return m_Path; }

    private:
        String m_Path;
    };

    String FlingProf(const std::vector<String>& t_Arguments)
    {
        const ProcessResult Result = RunProcess(FLING_TEST_FLINGPROF, t_Arguments);
        INFO(Result.Output);
        REQUIRE(Result.Succeeded());
        return Result.Output;
    }
} // namespace

TEST_CASE("diff does not call a number that is 0 in both builds new", "[FlingProf]")
{
    const CaptureFile Capture("prof_diff", {{Frame, 0, 1000000, 0, 1}});
    const String Output = FlingProf({"diff", Capture.Path(), "--vs", Capture.Path(), "--all"});
    REQUIRE_THAT(Output, ContainsSubstring("Frame (self, per frame)"));
    REQUIRE_THAT(Output, !ContainsSubstring("new"));
}

TEST_CASE("frame leaves out the frame before that ends when it starts", "[FlingProf]")
{
    // A coarse clock can give the end of a frame and the start of the next one the same time
    const CaptureFile Capture(
        "prof_frame",
        {{Earlier, 900, 100, 1}, {Frame, 0, 1000, 0, 1}, {Inner, 1000, 100, 1}, {Frame, 1000, 1000, 0, 2}});
    const String Output = FlingProf({"frame", Capture.Path(), "2"});
    REQUIRE_THAT(Output, ContainsSubstring("Frame 2"));
    REQUIRE_THAT(Output, ContainsSubstring("Test.Inner"));
    REQUIRE_THAT(Output, !ContainsSubstring("Test.Earlier"));
    REQUIRE_THAT(Output, !ContainsSubstring("Frame 1"));
}

TEST_CASE("frame limits the indent of a scope with a damaged depth", "[FlingProf]")
{
    const CaptureFile Capture("prof_depth", {{Inner, 100, 100, 1u << 20}, {Frame, 0, 1000, 0, 1}});
    const String Output = FlingProf({"frame", Capture.Path(), "1"});
    REQUIRE_THAT(Output, ContainsSubstring("Test.Inner"));
    REQUIRE(Output.size() < 2000);
}

TEST_CASE("net shows the traffic, and says when the capture has none", "[FlingProf]")
{
    const CaptureFile Capture("prof_net", {{Frame, 0, 1000000, 0, 1}}, true);
    const String Output = FlingProf({"net", Capture.Path()});
    REQUIRE_THAT(Output, ContainsSubstring("1200"));
    REQUIRE_THAT(Output, ContainsSubstring("Test.Inner"));
    // 1000 of 1200 bytes, 172 and 28
    REQUIRE_THAT(Output, ContainsSubstring("83.3%"));
    REQUIRE_THAT(Output, ContainsSubstring("14.3%"));
    REQUIRE_THAT(Output, ContainsSubstring("2.3%"));
    REQUIRE_THAT(FlingProf({"net", Capture.Path(), "--json"}), ContainsSubstring("\"flingHeaderBytes\": 172"));
    REQUIRE_THAT(FlingProf({"summary", Capture.Path()}), ContainsSubstring("FlingProf net"));

    const String Packets = FlingProf({"net", Capture.Path(), "--packets", "--connection", "1", "--to", "1"});
    REQUIRE_THAT(Packets, ContainsSubstring("sent"));
    REQUIRE_THAT(Packets, ContainsSubstring("Test.Inner 1000.0"));
    REQUIRE_THAT(FlingProf({"net", Capture.Path(), "--packets", "--from", "1"}), !ContainsSubstring("Test.Inner"));
    REQUIRE_THAT(FlingProf({"net", Capture.Path(), "--packets", "--json"}), ContainsSubstring("\"bytes\": 1200"));
    REQUIRE_THAT(FlingProf({"frame", Capture.Path(), "1"}), ContainsSubstring("sent 1 packets with 1200 bytes"));
    for (const std::vector<String>& Wrong : {std::vector<String>{"--connection", "9"},
                                             std::vector<String>{"--connection"},
                                             std::vector<String>{"--from", "1"},
                                             std::vector<String>{"--what"}})
    {
        std::vector<String> Args = {"net", Capture.Path()};
        Args.insert(Args.end(), Wrong.begin(), Wrong.end());
        REQUIRE_FALSE(RunProcess(FLING_TEST_FLINGPROF, Args).Succeeded());
    }

    const CaptureFile Without("prof_no_net", {{Frame, 0, 1000000, 0, 1}});
    const ProcessResult Result = RunProcess(FLING_TEST_FLINGPROF, {"net", Without.Path()});
    REQUIRE_FALSE(Result.Succeeded());
    REQUIRE_THAT(Result.Output, ContainsSubstring("--profile-net"));
    REQUIRE_THAT(FlingProf({"diff", Capture.Path(), "--vs", Without.Path()}), ContainsSubstring("Warning: only some"));
}

TEST_CASE("A capture with impossible times is damaged", "[FlingProf]")
{
    constexpr int64 Most = std::numeric_limits<int64>::max();
    const CaptureFile Late("prof_late", {{Inner, Most, 1, 0}, {Frame, Most, 1, 0, 1}});
    const CaptureFile Early("prof_early", {{Inner, -Most, 1, 0}, {Frame, 0, 1, 0, 1}});
    const CaptureFile Long("prof_long", {{Frame, 0, Most, 0, 1}});
    for (const CaptureFile* File : {&Late, &Early, &Long})
    {
        const ProcessResult Result = RunProcess(FLING_TEST_FLINGPROF, {"summary", File->Path()});
        REQUIRE_FALSE(Result.Succeeded());
        REQUIRE_THAT(Result.Output, ContainsSubstring("damaged"));
    }
}
