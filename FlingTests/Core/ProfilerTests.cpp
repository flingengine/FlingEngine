#include "Profiler.h"

#include <catch2/catch_test_macros.hpp>

using namespace Fling;

TEST_CASE("Profiler calls compile in every build", "[Profiler]")
{
    // As game code writes them, with no #if
    int Value = 3;
    FLING_PROFILE_SCOPE("ProfilerTest.Api");
    FLING_PROFILE_COUNTER("ProfilerTest.ApiCounter", ++Value);
    // The value is not evaluated while nothing records
    REQUIRE(Value == 3);
    Profiler::StopCapture();
    REQUIRE_FALSE(Profiler::IsCapturing());
}

#if WITH_PROFILER

#include "FlingPaths.h"
#include "PlatformTime.h"
#include "Profiling/ProfileCapture.h"
#include "Profiling/ProfilerBackend.h"
#include "Strings/String.h"
#include "Threading/Thread.h"

#include <atomic>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <latch>
#include <thread>

#if defined(__linux__)
#include <sys/stat.h>
#endif

namespace
{
    using Catch::Matchers::ContainsSubstring;

    /** A file in the temporary folder, removed at the end of the test. */
    class TempCapture
    {
    public:
        explicit TempCapture(const StringView t_Name)
            : m_Path(PathToUtf8(std::filesystem::temp_directory_path() / ("fling_" + String(t_Name) + ".flingprof")))
        {
            Remove();
        }
        ~TempCapture() { Remove(); }

        const String& Path() const { return m_Path; }

        void Remove() const
        {
            std::error_code Ignored;
            std::filesystem::remove(PathFromUtf8(m_Path), Ignored);
        }

    private:
        String m_Path;
    };

    String ReadFile(const StringView t_Path)
    {
        std::ifstream File(PathFromUtf8(t_Path), std::ios::binary);
        return String((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    }

    /** Record what t_Work does, and load the file. */
    template <typename WorkFn>
    ProfileCapture Record(const TempCapture& t_File, WorkFn&& t_Work)
    {
        REQUIRE(Profiler::StartCapture(t_File.Path()) == t_File.Path());
        t_Work();
        Profiler::StopCapture();
        String Error;
        REQUIRE(ProfilerBackend::WaitForCapture(Error));
        ProfileCapture Capture;
        const bool bLoaded = ProfileCapture::Load(t_File.Path(), Capture, Error);
        INFO(Error);
        REQUIRE(bLoaded);
        REQUIRE(Capture.Complete);
        return Capture;
    }

    const ProfileCapture::ThreadData* ThreadNamed(const ProfileCapture& t_Capture, const StringView t_Name)
    {
        for (const ProfileCapture::ThreadData& Each : t_Capture.Threads)
        {
            if (Each.Name == t_Name)
            {
                return &Each;
            }
        }
        return nullptr;
    }

    /** Builds a capture by hand, with one thread. */
    class FakeCapture
    {
    public:
        uint32 Name(const StringView t_Name)
        {
            for (uint32 i = 0; i < Data.Names.size(); ++i)
            {
                if (Data.Names[i] == t_Name)
                {
                    return i;
                }
            }
            Data.Names.emplace_back(t_Name);
            return static_cast<uint32>(Data.Names.size() - 1);
        }

        /** Returns the index of the scope. */
        uint32 Scope(const StringView t_Name,
                     const int64 t_StartNs,
                     const int64 t_DurationNs,
                     const uint32 t_Parent = ProfileCapture::NoParent,
                     const uint64 t_Number = 0)
        {
            ProfileCapture::Scope Each;
            Each.Name = Name(t_Name);
            Each.StartNs = t_StartNs;
            Each.DurationNs = Each.SelfNs = t_DurationNs;
            Each.Parent = t_Parent;
            Each.Number = t_Number;
            Data.Threads.resize(1);
            Data.Threads[0].Name = "Main";
            std::vector<ProfileCapture::Scope>& Scopes = Data.Threads[0].Scopes;
            if (t_Parent != ProfileCapture::NoParent)
            {
                Each.Depth = Scopes[t_Parent].Depth + 1;
                Scopes[t_Parent].SelfNs -= t_DurationNs;
            }
            Scopes.push_back(Each);
            return static_cast<uint32>(Scopes.size() - 1);
        }

        ProfileCapture Data;
    };
} // namespace

TEST_CASE("Profiler counts scopes only while it is on", "[Profiler]")
{
    ProfilerBackend::SetTotalsEnabled(false);
    ProfilerBackend::ResetTotals();
    {
        FLING_PROFILE_SCOPE("ProfilerTest.Off");
    }
    REQUIRE(ProfilerBackend::TotalsReport(0.0).find("ProfilerTest.Off") == String::npos);

    ProfilerBackend::SetTotalsEnabled(true);
    for (int i = 0; i < 3; ++i)
    {
        FLING_PROFILE_SCOPE("ProfilerTest.On");
    }
    std::thread Other([]() { FLING_PROFILE_SCOPE("ProfilerTest.On"); });
    Other.join();
    ProfilerBackend::SetTotalsEnabled(false);

    // Scopes with one name add up, across threads: 3 calls here and 1 on the other thread
    const String Report = ProfilerBackend::TotalsReport(1.0);
    const size_t Row = Report.find("ProfilerTest.On");
    REQUIRE(Row != String::npos);
    REQUIRE(Report.find(" 4 ", Row) != String::npos);
    ProfilerBackend::ResetTotals();
}

TEST_CASE("Profiler keeps every name apart past 256", "[Profiler]")
{
    ProfilerBackend::ResetTotals();
    ProfilerBackend::SetTotalsEnabled(true);
    for (int i = 0; i < 600; ++i)
    {
        const uint32 Id = ProfilerBackend::RegisterName("ProfilerTest.Many" + std::to_string(i));
        REQUIRE(Id != ProfilerBackend::InvalidName);
        REQUIRE(Id == ProfilerBackend::RegisterName("ProfilerTest.Many" + std::to_string(i)));
        FLING_PROFILE_SCOPE_ID(Id, 0);
    }
    ProfilerBackend::SetTotalsEnabled(false);
    const String Report = ProfilerBackend::TotalsReport(0.0);
    for (const StringView Name : {"ProfilerTest.Many0 ", "ProfilerTest.Many300 ", "ProfilerTest.Many599 "})
    {
        REQUIRE_THAT(Report, ContainsSubstring(String(Name)));
    }
    ProfilerBackend::ResetTotals();
}

TEST_CASE("A capture has the scopes, their nesting and the counters of every thread", "[Profiler]")
{
    const TempCapture File("nesting");
    ProfilerBackend::SetMetadata("testKey", "testValue");
    const uint32 NumberedId = ProfilerBackend::RegisterName("ProfilerTest.Numbered");

    const ProfileCapture Capture =
        Record(File,
               [&]()
               {
                   const auto Work = [&]()
                   {
                       for (uint64 i = 1; i <= 1000; ++i)
                       {
                           FLING_PROFILE_SCOPE_ID(NumberedId, i);
                           {
                               FLING_PROFILE_SCOPE("ProfilerTest.First");
                               FLING_PROFILE_SCOPE("ProfilerTest.Inner");
                           }
                           FLING_PROFILE_SCOPE("ProfilerTest.Second");
                       }
                       FLING_PROFILE_COUNTER("ProfilerTest.Counter", -2.5);
                   };
                   const std::shared_ptr<Thread> A = Thread::Create({.Name = "Capture test A"}, Work);
                   const std::shared_ptr<Thread> B = Thread::Create({.Name = "Capture test B"}, Work);
                   A->Join();
                   B->Join();
               });

    REQUIRE(Capture.DroppedEvents() == 0);
    REQUIRE(Capture.Metadata.at("testKey") == "testValue");
    REQUIRE(Capture.Samples.size() == 2);
    REQUIRE(Capture.Samples[0].Value == -2.5);
    REQUIRE(Capture.Names[Capture.Samples[0].Name] == "ProfilerTest.Counter");

    for (const StringView Name : {"Capture test A", "Capture test B"})
    {
        const ProfileCapture::ThreadData* const Thread = ThreadNamed(Capture, Name);
        REQUIRE(Thread != nullptr);
        REQUIRE(Thread->Scopes.size() == 4000);
        bool bAllRight = true;
        for (uint32 i = 0; i < 4000; i += 4)
        {
            const ProfileCapture::Scope* const S = &Thread->Scopes[i];
            bAllRight = bAllRight && S[0].Number == i / 4 + 1 && S[0].Parent == ProfileCapture::NoParent &&
                        Capture.NameOf(S[0]) == "ProfilerTest.Numbered" &&
                        Capture.NameOf(S[1]) == "ProfilerTest.First" && S[1].Parent == i &&
                        Capture.NameOf(S[2]) == "ProfilerTest.Inner" && S[2].Parent == i + 1 &&
                        Capture.NameOf(S[3]) == "ProfilerTest.Second" && S[3].Parent == i &&
                        S[0].SelfNs == S[0].DurationNs - S[1].DurationNs - S[3].DurationNs;
        }
        REQUIRE(bAllRight);
    }

    const String Summary = SummarizeCapture(Capture);
    REQUIRE_THAT(Summary, ContainsSubstring("\"fling-profile-summary\""));
    REQUIRE_THAT(Summary, ContainsSubstring("ProfilerTest.Inner"));
    REQUIRE_THAT(ExportPerfetto(Capture), ContainsSubstring("\"traceEvents\""));
}

TEST_CASE("One capture at a time, and each has only its own events", "[Profiler]")
{
    const TempCapture First("first");
    const TempCapture Second("second");
    const ProfileCapture A = Record(First,
                                    [&]()
                                    {
                                        REQUIRE(Profiler::IsCapturing());
                                        REQUIRE(Profiler::StartCapture(Second.Path()).empty());
                                        FLING_PROFILE_SCOPE("ProfilerTest.InFirst");
                                    });
    const ProfileCapture B = Record(Second, []() { FLING_PROFILE_SCOPE("ProfilerTest.InSecond"); });
    REQUIRE(A.Find("ProfilerTest.InFirst").size() == 1);
    REQUIRE(B.Find("ProfilerTest.InFirst").empty());
    REQUIRE(B.Find("ProfilerTest.InSecond").size() == 1);
}

TEST_CASE("Captures start and stop while threads record", "[Profiler]")
{
    std::atomic<bool> bStop{false};
    const auto Work = [&bStop]()
    {
        while (!bStop.load(std::memory_order_relaxed))
        {
            FLING_PROFILE_SCOPE("ProfilerTest.Busy");
            ProfilerBackend::OnAllocate(16);
            std::this_thread::yield();
        }
    };
    std::thread A(Work);
    std::thread B(Work);
    const TempCapture File("restart");
    for (int i = 0; i < 10; ++i)
    {
        const ProfileCapture Capture =
            Record(File, []() { std::this_thread::sleep_for(std::chrono::milliseconds(3)); });
        // An event of the capture before would start before this one
        for (const ProfileCapture::Scope* Each : Capture.Find("ProfilerTest.Busy"))
        {
            REQUIRE(Each->StartNs >= -1'000'000);
        }
    }
    bStop = true;
    A.join();
    B.join();
}

TEST_CASE("A full buffer drops events and counts them", "[Profiler]")
{
    const TempCapture File("dropped");
    constexpr uint64 Count = 3'000'000;
    const ProfileCapture Capture = Record(File,
                                          []()
                                          {
                                              for (uint64 i = 0; i < Count; ++i)
                                              {
                                                  FLING_PROFILE_COUNTER("ProfilerTest.Flood", i);
                                              }
                                          });
    // How many depends on the machine. None is lost without being counted
    REQUIRE(Capture.Samples.size() + Capture.DroppedEvents() == Count);
}

TEST_CASE("A flush lets a capture keep more events than a buffer holds", "[Profiler]")
{
    // Four buffers of 65536 events, each part less than one buffer
    constexpr int PartCount = 8;
    constexpr int PerPart = 32'768;
    const TempCapture File("flush");
    const ProfileCapture Capture = Record(File,
                                          []()
                                          {
                                              for (int Part = 0; Part < PartCount; ++Part)
                                              {
                                                  for (int i = 0; i < PerPart; ++i)
                                                  {
                                                      FLING_PROFILE_COUNTER("ProfilerTest.Flush", i);
                                                  }
                                                  ProfilerBackend::FlushCapture();
                                              }
                                          });
    CHECK(Capture.DroppedEvents() == 0);
    CHECK(Capture.Samples.size() == size_t{PartCount} * PerPart);
    // No capture: it returns at once
    ProfilerBackend::FlushCapture();
}

TEST_CASE("Allocations belong to the scope that made them", "[Profiler]")
{
    const TempCapture File("memory");
    const ProfileCapture Capture = Record(File,
                                          []()
                                          {
                                              FLING_PROFILE_SCOPE("ProfilerTest.Outer");
                                              ProfilerBackend::OnAllocate(100);
                                              FLING_PROFILE_SCOPE("ProfilerTest.Allocates");
                                              ProfilerBackend::OnAllocate(30);
                                              ProfilerBackend::OnAllocate(12);
                                              ProfilerBackend::OnFree();
                                          });
    const ProfileCapture::Scope& Outer = *Capture.Find("ProfilerTest.Outer").at(0);
    const ProfileCapture::Scope& Inner = *Capture.Find("ProfilerTest.Allocates").at(0);
    REQUIRE(Inner.Allocations == 2);
    REQUIRE(Inner.AllocatedBytes == 42);
    REQUIRE(Inner.Frees == 1);
    REQUIRE(Outer.Allocations == 3);
    REQUIRE(Outer.SelfAllocations == 1);
    REQUIRE(Outer.SelfAllocatedBytes == 100);
}

TEST_CASE("GPU passes are on a thread of their own, with their frame", "[Profiler]")
{
    const TempCapture File("gpu");
    const uint32 Pass = ProfilerBackend::RegisterName("ProfilerTest.Pass");
    const uint32 Part = ProfilerBackend::RegisterName("ProfilerTest.Part");
    const ProfileCapture Capture = Record(File,
                                          [&]()
                                          {
                                              ProfilerBackend::RecordGpuScope(Part, 6000, 1000, 1, 7);
                                              ProfilerBackend::RecordGpuScope(Pass, 5000, 3000, 0, 7);
                                              ProfilerBackend::RecordGpuScope(Pass, 9000, 1000, 0, 7);
                                          });
    REQUIRE(Capture.Gpu.Scopes.size() == 3);
    REQUIRE(Capture.Gpu.Scopes[1].Parent == 0);
    REQUIRE(Capture.Gpu.Scopes[0].SelfNs == 2000);
    REQUIRE(ProfileGpuFrames(Capture) == std::map<uint64, int64>{{7, 5000}});
}

TEST_CASE("Scopes with the same time keep their parents", "[Profiler]")
{
    // A clock with large steps, as on Windows: everything starts and ends at one time
    const TempCapture File("same_time");
    const uint32 Outer = ProfilerBackend::RegisterName("ProfilerTest.SameOuter");
    const uint32 Inner = ProfilerBackend::RegisterName("ProfilerTest.SameInner");
    const ProfileCapture Capture = Record(File,
                                          [&]()
                                          {
                                              for (uint64 i = 1; i <= 3; ++i)
                                              {
                                                  ProfilerBackend::RecordGpuScope(Inner, 5000, 0, 1, i);
                                                  ProfilerBackend::RecordGpuScope(Inner, 5000, 0, 1, i);
                                                  ProfilerBackend::RecordGpuScope(Outer, 5000, 0, 0, i);
                                              }
                                              // Its parent never ended
                                              ProfilerBackend::RecordGpuScope(Inner, 5000, 0, 1, 4);
                                          });
    REQUIRE(Capture.Gpu.Scopes.size() == 10);
    for (uint32 i = 0; i < 9; ++i)
    {
        const ProfileCapture::Scope& Each = Capture.Gpu.Scopes[i];
        REQUIRE(Each.Number == i / 3 + 1);
        REQUIRE(Each.Parent == (i % 3 == 0 ? ProfileCapture::NoParent : i / 3 * 3));
    }
    REQUIRE(Capture.Gpu.Scopes[9].Parent == ProfileCapture::NoParent);
}

TEST_CASE("The loader refuses what it cannot read, and keeps what a crash left", "[Profiler]")
{
    const TempCapture File("damaged");
    Record(File,
           []()
           {
               for (int i = 0; i < 100; ++i)
               {
                   FLING_PROFILE_SCOPE("ProfilerTest.Kept");
               }
           });
    const String Bytes = ReadFile(File.Path());
    ProfileCapture Capture;
    String Error;

    REQUIRE_FALSE(ProfileCapture::Parse("not a capture", Capture, Error));
    REQUIRE_THAT(Error, ContainsSubstring("not a profile capture"));

    String OtherVersion = Bytes;
    OtherVersion[8] = 99;
    REQUIRE_FALSE(ProfileCapture::Parse(OtherVersion, Capture, Error));
    REQUIRE_THAT(Error, ContainsSubstring("version 99"));
    OtherVersion[8] = 0;
    REQUIRE_FALSE(ProfileCapture::Parse(OtherVersion, Capture, Error));

    // Cut anywhere, it loads what is whole or says no, and never crashes
    for (size_t Size = 0; Size < Bytes.size(); ++Size)
    {
        if (ProfileCapture::Parse(StringView(Bytes).substr(0, Size), Capture, Error))
        {
            REQUIRE_FALSE(Capture.Complete);
        }
    }
    REQUIRE(ProfileCapture::Parse(StringView(Bytes).substr(0, Bytes.size() - 1), Capture, Error));
    REQUIRE(Capture.Find("ProfilerTest.Kept").size() == 100);

    // Any changed byte: no crash
    for (size_t At = 12; At < Bytes.size(); ++At)
    {
        String Changed = Bytes;
        Changed[At] = static_cast<char>(Changed[At] ^ 0xFF);
        ProfileCapture::Parse(Changed, Capture, Error);
    }
}

TEST_CASE("The loader skips blocks that a newer build added", "[Profiler]")
{
    const TempCapture File("newer");
    Record(File, []() { FLING_PROFILE_SCOPE("ProfilerTest.Known"); });
    const String Bytes = ReadFile(File.Path());
    // After the magic and the version: a block of type 200 with 3 bytes
    const String Newer = Bytes.substr(0, 12) + String("\xC8\0\0\0\x03\0\0\0abc", 11) + Bytes.substr(12);
    ProfileCapture Capture;
    String Error;
    REQUIRE(ProfileCapture::Parse(Newer, Capture, Error));
    REQUIRE(Capture.UnknownBlocks == 1);
    REQUIRE(Capture.Complete);
    REQUIRE(Capture.Find("ProfilerTest.Known").size() == 1);
}

// The captures in FlingTests/Core/Data, one for each version of the format. After a change that raises the
// version, make the new one from the repo root with CoreTests "[MakeCaptureFile]". Never make an old one again: the
// test is that files which exist still load.
TEST_CASE("Make the capture file of this version", "[.][MakeCaptureFile]")
{
    const uint32 Tick = ProfilerBackend::RegisterName("Old.Tick");
    const uint32 Pass = ProfilerBackend::RegisterName("Old.Pass");
    const uint32 Part = ProfilerBackend::RegisterName("Old.Part");
    const StringView Order[] = {"Old.First", "Old.Second"};
    ProfilerBackend::DeclareOrder("Old.Tick", Order);
    ProfilerBackend::SetMetadata("level", "Levels/Old.json");

    const String Path = Profiler::StartCapture("FlingTests/Core/Data/new_version.flingprof");
    REQUIRE_FALSE(Path.empty());
    const std::shared_ptr<Thread> Worker = Thread::Create({.Name = "Old thread"},
                                                          [&]()
                                                          {
                                                              for (uint64 i = 1; i <= 3; ++i)
                                                              {
                                                                  FLING_PROFILE_SCOPE_ID(Tick, i);
                                                                  {
                                                                      FLING_PROFILE_SCOPE("Old.First");
                                                                      ProfilerBackend::OnAllocate(100);
                                                                      ProfilerBackend::OnFree();
                                                                  }
                                                                  FLING_PROFILE_SCOPE("Old.Second");
                                                                  FLING_PROFILE_COUNTER("Old.Counter", 2.5);
                                                              }
                                                          });
    Worker->Join();
    const int64 NowNs = PlatformTime::SteadyNanoseconds();
    ProfilerBackend::RecordGpuScope(Part, NowNs + 1000, 500, 1, 7);
    ProfilerBackend::RecordGpuScope(Pass, NowNs, 2000, 0, 7);
    Profiler::StopCapture();
    String Error;
    REQUIRE(ProfilerBackend::WaitForCapture(Error));
    WARN("Made " << Path << ". Give it the name capture_v<version>.flingprof");
}

TEST_CASE("Captures of every version that was released still load", "[Profiler]")
{
    for (const uint32 Version : {1u})
    {
        const String Path =
            FlingPaths::ResolveProjectPath("FlingTests/Core/Data/capture_v" + std::to_string(Version) + ".flingprof");
        ProfileCapture Capture;
        String Error;
        const bool bLoaded = ProfileCapture::Load(Path, Capture, Error);
        INFO(Path << ": " << Error);
        REQUIRE(bLoaded);
        REQUIRE(Capture.Version == Version);
        REQUIRE(Capture.Complete);
        REQUIRE(Capture.UnknownBlocks == 0);
        REQUIRE(Capture.DurationNs > 0);
        REQUIRE(Capture.Metadata.at("level") == "Levels/Old.json");

        const ProfileCapture::ThreadData* const Thread = ThreadNamed(Capture, "Old thread");
        REQUIRE(Thread != nullptr);
        REQUIRE(Thread->Scopes.size() == 9);
        REQUIRE(Thread->Allocations == 3);
        REQUIRE(Thread->Frees == 3);
        REQUIRE(Thread->AllocatedBytes == 300);
        for (uint32 i = 0; i < 9; i += 3)
        {
            const ProfileCapture::Scope* const S = &Thread->Scopes[i];
            REQUIRE(Capture.NameOf(S[0]) == "Old.Tick");
            REQUIRE(S[0].Number == i / 3 + 1);
            REQUIRE(S[0].Parent == ProfileCapture::NoParent);
            REQUIRE(Capture.NameOf(S[1]) == "Old.First");
            REQUIRE(S[1].Parent == i);
            REQUIRE(S[1].AllocatedBytes == 100);
            REQUIRE(S[1].Allocations == 1);
            REQUIRE(S[1].Frees == 1);
            REQUIRE(Capture.NameOf(S[2]) == "Old.Second");
            REQUIRE(S[2].Parent == i);
        }
        REQUIRE(Capture.Samples.size() == 3);
        REQUIRE(Capture.Samples[0].Value == 2.5);
        REQUIRE(Capture.Gpu.Scopes.size() == 2);
        REQUIRE(Capture.Gpu.Scopes[0].DurationNs == 2000);
        REQUIRE(Capture.Gpu.Scopes[0].Number == 7);
        REQUIRE(Capture.Gpu.Scopes[1].Parent == 0);
        REQUIRE(CheckProfileOrder(Capture).Ok());
        REQUIRE(CheckProfileOrder(Capture).Checked == 3);
    }
}

TEST_CASE("check-order finds a system that ran too late or twice", "[Profiler]")
{
    FakeCapture Fake;
    Fake.Data.Orders["Tick"] = {"Move", "Collide", "Never"};
    const auto Tick = [&](const uint64 t_Number, const std::vector<StringView>& t_Systems)
    {
        const int64 Start = static_cast<int64>(t_Number) * 1000;
        const uint32 Parent = Fake.Scope("Tick", Start, 900, ProfileCapture::NoParent, t_Number);
        int64 At = Start;
        for (const StringView System : t_Systems)
        {
            // Inside another scope, as a system inside a stage
            const uint32 Stage = Fake.Scope("Stage", At, 100, Parent);
            Fake.Scope(System, At, 100, Stage);
            At += 100;
        }
    };
    REQUIRE_FALSE(CheckProfileOrder(Fake.Data).Ok());

    Tick(1, {"Move", "Collide"});
    Tick(2, {"Collide"});
    ProfileOrderCheck Check = CheckProfileOrder(Fake.Data);
    REQUIRE(Check.Ok());
    REQUIRE(Check.Checked == 2);
    REQUIRE(Check.Notes.size() == 1);
    REQUIRE_THAT(Check.Notes[0], ContainsSubstring("Never"));

    // A scope of the system's own, with the name of the system
    Fake.Scope("Collide", 2010, 10, static_cast<uint32>(Fake.Data.Threads[0].Scopes.size() - 1));
    REQUIRE(CheckProfileOrder(Fake.Data).Ok());

    Tick(3, {"Collide", "Move"});
    Tick(4, {"Move", "Move", "Collide"});
    Check = CheckProfileOrder(Fake.Data);
    REQUIRE(Check.ErrorCount == 2);
    REQUIRE(Check.Errors[0] == "Tick 3: Move ran after Collide, but is declared before it");
    REQUIRE(Check.Errors[1] == "Tick 4: Move ran twice");
}

TEST_CASE("diff reports a change, and not the noise between runs of one build", "[Profiler]")
{
    // 100 frames of 10 ms, with a system that takes t_SystemMs of it, give or take t_Noise
    const auto Run = [](const double t_SystemMs, const double t_Noise)
    {
        FakeCapture Fake;
        for (uint64 i = 0; i < 100; ++i)
        {
            const int64 Start = static_cast<int64>(i) * 20'000'000;
            const uint32 Frame = Fake.Scope("Frame", Start, 10'000'000, ProfileCapture::NoParent, i + 1);
            Fake.Scope("System", Start, static_cast<int64>((t_SystemMs + t_Noise) * 1e6), Frame);
        }
        return Fake.Data;
    };
    const auto ChangeOf = [](const std::vector<ProfileCapture>& t_A, const std::vector<ProfileCapture>& t_B)
    {
        for (const ProfileDiffRow& Row : DiffProfiles(t_A, t_B))
        {
            if (Row.Metric == "System (self, per frame)" && Row.Unit == "ms")
            {
                return Row.Change;
            }
        }
        FAIL("no row for the system");
        return ProfileChange::None;
    };
    const std::vector<ProfileCapture> Base = {Run(2.0, -0.1), Run(2.0, 0.0), Run(2.0, 0.1)};
    const std::vector<ProfileCapture> Same = {Run(2.0, 0.12), Run(2.0, 0.02), Run(2.0, -0.05)};
    const std::vector<ProfileCapture> Slow = {Run(4.0, -0.1), Run(4.0, 0.0), Run(4.0, 0.1)};
    REQUIRE(ChangeOf(Base, Same) == ProfileChange::None);
    REQUIRE(ChangeOf(Base, Slow) == ProfileChange::Slower);
    REQUIRE(ChangeOf(Slow, Base) == ProfileChange::Faster);
    // One run of each cannot tell
    REQUIRE(ChangeOf({Base[1]}, {Slow[1]}) == ProfileChange::Unknown);
}

TEST_CASE("A capture records the network only when it is asked to", "[Profiler][ProfilerNetwork]")
{
    const uint32 Payload = ProfilerBackend::RegisterName("ProfilerTest.Payload");
    const auto RecordTwo = [Payload]()
    {
        const std::shared_ptr<Thread> Other =
            Thread::Create({.Name = "Net test"},
                           [Payload]()
                           {
                               FLING_PROFILE_SCOPE("ProfilerTest.InBetween");
                               ProfilerBackend::RecordNetwork({.Packet = 1ull << 40,
                                                               .Extra = 7,
                                                               .Size = 1200,
                                                               .Link = 3,
                                                               .Name = Payload,
                                                               .Kind = ProfileNetKind::Sent});
                           });
        Other->Join();
        ProfilerBackend::RecordNetwork({.TimeNs = PlatformTime::SteadyNanoseconds() - 1000,
                                        .Packet = 5,
                                        .Name = Payload,
                                        .Kind = ProfileNetKind::Received});
    };

    const TempCapture Without("net_without");
    const ProfileCapture No = Record(Without, RecordTwo);
    CHECK_FALSE(No.HasNetwork);
    CHECK(No.Network.empty());
    CHECK(No.Find("ProfilerTest.InBetween").size() == 1);
    CHECK_THAT(SummarizeCapture(No), !ContainsSubstring("\"network\""));

    Profiler::SetRecordNetwork(true);
    const TempCapture With("net_with");
    const ProfileCapture Yes = Record(With,
                                      [&]()
                                      {
                                          CHECK(ProfilerBackend::IsRecordingNetwork());
                                          // It is for the next capture
                                          Profiler::SetRecordNetwork(false);
                                          CHECK(ProfilerBackend::IsRecordingNetwork());
                                          RecordTwo();
                                      });
    CHECK_FALSE(ProfilerBackend::IsRecordingNetwork());
    REQUIRE(Yes.HasNetwork);
    REQUIRE(Yes.Network.size() == 2);
    CHECK(Yes.Find("ProfilerTest.InBetween").size() == 1);
    const ProfileNetEvent& Sent = Yes.Network[Yes.Network[0].Kind == ProfileNetKind::Sent ? 0 : 1];
    CHECK(Sent.Packet == 1ull << 40);
    CHECK(Sent.Extra == 7);
    CHECK(Sent.Size == 1200);
    CHECK(Sent.Link == 3);
    CHECK(Yes.Names[Sent.Name] == "ProfilerTest.Payload");
    CHECK(Sent.TimeNs >= 0);
    CHECK(Yes.DurationNs >= Sent.TimeNs);

    // A run with no traffic is not the same as one that did not record it
    Profiler::SetRecordNetwork(true);
    const TempCapture Quiet("net_quiet");
    const ProfileCapture None = Record(Quiet, []() {});
    Profiler::SetRecordNetwork(false);
    CHECK(None.HasNetwork);
    CHECK(None.Network.empty());
    CHECK(ProfileNetwork(None).Sent.Packets == 0);
}

TEST_CASE("The numbers of the network are exact", "[Profiler][ProfilerNetwork]")
{
    constexpr int64 Ms = 1'000'000;
    FakeCapture Fake;
    Fake.Data.HasNetwork = true;
    Fake.Data.DurationNs = 2000 * Ms;
    const auto Add = [&Fake](const ProfileNetKind t_Kind,
                             const int64 t_TimeNs,
                             const uint64 t_Packet,
                             const uint32 t_Size,
                             const StringView t_Name,
                             const uint64 t_Extra = 0)
    {
        Fake.Data.Network.push_back({t_TimeNs, t_Packet, t_Extra, t_Size, 1, Fake.Name(t_Name), t_Kind});
    };
    using Kind = ProfileNetKind;
    Add(Kind::State, 0, 2 * Ms, 32'000, "Outgoing", 40 * Ms);
    // Two streams in packet 1, which leaves 3 ms after the first of them wrote
    Add(Kind::StreamWritten, 10 * Ms, 1, 800, "Messages");
    Add(Kind::StreamWritten, 11 * Ms, 1, 1600, "Bulk");
    Add(Kind::Sent, 13 * Ms, 1, 340, "Payload");
    // Packet 2 has half of it again, and is lost
    Add(Kind::StreamWritten, 20 * Ms, 2, 800, "Messages", 400);
    Add(Kind::Sent, 21 * Ms, 2, 140, "Payload");
    Add(Kind::Sent, 1500 * Ms, 0, 28, "Heartbeat");
    Add(Kind::Delivered, 60 * Ms, 1, 0, "Payload");
    Add(Kind::RoundTrip, 60 * Ms, 0, 0, "Payload", 47 * Ms);
    Add(Kind::Lost, 90 * Ms, 2, 0, "Payload");
    // Packet 1 of the other side is not packet 1 of this one
    Add(Kind::Received, 100 * Ms, 1, 72, "Payload");
    Add(Kind::StreamRead, 108 * Ms, 1, 80, "Messages");
    Add(Kind::StreamRead, 109 * Ms, 1, 80, "Bulk");
    Add(Kind::Received, 110 * Ms, 0, 72, "Payload");
    Add(Kind::Refused, 110 * Ms, 0, 72, "Duplicate");
    Add(Kind::State, 1000 * Ms, 2 * Ms, 16'000, "Outgoing", 50 * Ms);
    const uint32 Pump = Fake.Scope("NetHost.Pump", 0, 10 * Ms);
    Fake.Scope("Net.SocketSend", 0, 4 * Ms, Pump);
    Fake.Scope("Net.Write Messages", 12 * Ms, 2 * Ms);
    Fake.Scope("Physics.Step", 20 * Ms, 100 * Ms);

    const ProfileNetStats Net = ProfileNetwork(Fake.Data);
    CHECK(Net.Seconds == 2.0);
    CHECK(Net.Sent.Packets == 3);
    CHECK(Net.Sent.Bytes == 340 + 140 + 28 + 3 * 28);
    CHECK(Net.SentByType.at("Heartbeat").Bytes == 56);
    CHECK(Net.Received.Bytes == 200);
    CHECK(Net.Refused.at("Duplicate").Packets == 1);
    // Packets 1 and 2 are in one second, and the heartbeat is not
    CHECK(Net.PeakSentPerSecond == 340 + 140 + 2 * 28);
    CHECK(Net.UdpHeaders == 84);
    CHECK(Net.FlingHeaders == 40 + 40 + 28);
    CHECK(Net.Delivered == 1);
    CHECK(Net.Lost == 1);
    CHECK(Net.LossPercent() == 50.0);
    CHECK(Net.RoundTrip.P50Ms == 47.0);
    REQUIRE(Net.WaitToSend.Count == 2);
    CHECK(Net.WaitToSend.MaxMs == 3.0);
    REQUIRE(Net.WaitToRead.Count == 1);
    CHECK(Net.WaitToRead.MaxMs == 8.0);

    REQUIRE(Net.Streams.size() == 2);
    const ProfileNetStats::Stream& Messages = Net.Streams[Net.Streams[0].Name == "Messages" ? 0 : 1];
    const ProfileNetStats::Stream& Bulk = Net.Streams[Net.Streams[0].Name == "Messages" ? 1 : 0];
    CHECK(Messages.SentBits == 1600);
    CHECK(Messages.ResentBits == 400);
    CHECK(Messages.LostBits == 800);
    CHECK(Messages.ReceivedBits == 80);
    CHECK(Messages.Packets == 2);
    CHECK(Bulk.SentBits == 1600);
    CHECK(Bulk.LostBits == 0);

    REQUIRE(Net.Links.size() == 1);
    CHECK(Net.Links[0].Id == 1);
    CHECK_FALSE(Net.Links[0].IsIncoming);
    CHECK(Net.Links[0].AverageBudget == 24'000.0);
    CHECK(Net.Links[0].LowestBudget == 16'000);
    REQUIRE(Net.Threads.size() == 1);
    CHECK(Net.Threads[0].BusyNs == 12 * Ms);
    CHECK(Net.Threads[0].SocketNs == 4 * Ms);
    CHECK(Net.Threads[0].StreamNs == 2 * Ms);
    REQUIRE(Net.Timeline.size() == ProfileNetStats::Parts);
    CHECK(Net.Timeline[0].SentBytes == Net.PeakSentPerSecond);
    CHECK(Net.Timeline[0].Lost == 1);
    CHECK(Net.Timeline[15].SentBytes == 56);

    CHECK_THAT(SummarizeCapture(Fake.Data), ContainsSubstring("\"network\""));
    CHECK_THAT(SummarizeNetwork(Fake.Data), ContainsSubstring("\"resentBytes\": 50"));
    CHECK_THAT(ExportPerfetto(Fake.Data), ContainsSubstring("Net KB/s"));
    CHECK_THAT(ExportPerfetto(Fake.Data), ContainsSubstring("\"jitter\""));
    CHECK_THAT(ExportPerfetto(Fake.Data), ContainsSubstring("Sent Payload"));
    CHECK(Net.Links[0].AverageJitterMs == 2.0);
    CHECK(Messages.WriteNs == 2 * Ms);
    CHECK(Bulk.WriteNs == 0);

    // The packets one by one
    const std::vector<ProfileNetPacket> Packets = ProfileNetPackets(Fake.Data, 0, 0, 1000 * Ms);
    using Fate = ProfileNetPacket::Fate;
    REQUIRE(Packets.size() == 4);
    CHECK(Packets[0].IsSent);
    CHECK(Packets[0].Type == "Payload");
    CHECK(Packets[0].Bytes == 340 + 28);
    CHECK(Packets[0].Result == Fate::Delivered);
    CHECK(Packets[0].FateNs == 47 * Ms);
    REQUIRE(Packets[0].Parts.size() == 2);
    CHECK(Packets[0].Parts[1].Stream == "Bulk");
    CHECK(Packets[1].Result == Fate::Lost);
    REQUIRE(Packets[1].Parts.size() == 1);
    CHECK(Packets[1].Parts[0].ResentBits == 400);
    CHECK_FALSE(Packets[2].IsSent);
    CHECK(Packets[2].Result == Fate::Read);
    CHECK(Packets[2].FateNs == 8 * Ms);
    CHECK(Packets[2].Parts.size() == 2);
    CHECK(Packets[3].Result == Fate::Refused);
    CHECK(Packets[3].Reason == "Duplicate");
    CHECK(ProfileNetPackets(Fake.Data, 2, 0, 1000 * Ms).empty());
    // A damaged file can have one number many times. That must not copy the parts for each
    ProfileCapture Repeated = Fake.Data;
    Repeated.Network.insert(Repeated.Network.end(), Fake.Data.Network.begin(), Fake.Data.Network.end());
    size_t PartCount = 0;
    for (const ProfileNetPacket& Each : ProfileNetPackets(Repeated, 0, 0, 1000 * Ms))
    {
        PartCount += Each.Parts.size();
    }
    CHECK(PartCount == 10);
    CHECK(ProfileNetPackets(Fake.Data, 1, 14 * Ms, 50 * Ms).size() == 1);
    CHECK_THAT(NetPacketsToJson(Packets), ContainsSubstring("\"reason\": \"Duplicate\""));

    // diff sees that a build sends more
    const auto Runs = [&Fake](const uint32 t_Extra)
    {
        std::vector<ProfileCapture> Result;
        for (uint32 i = 0; i < MinDiffRuns; ++i)
        {
            Result.push_back(Fake.Data);
            Result.back().Network[3].Size += 1000 * t_Extra + i;
        }
        return Result;
    };
    bool HasRow = false;
    for (const ProfileDiffRow& Row : DiffProfiles(Runs(0), Runs(1)))
    {
        if (Row.Metric == "Net sent")
        {
            HasRow = true;
            CHECK(Row.Unit == "KB/s");
            CHECK(Row.Change == ProfileChange::Slower);
        }
    }
    CHECK(HasRow);
}

TEST_CASE("The rates of a connection are for the time that it lived", "[Profiler][ProfilerNetwork]")
{
    constexpr int64 Ms = 1'000'000;
    FakeCapture Fake;
    Fake.Data.HasNetwork = true;
    Fake.Data.DurationNs = 10'000 * Ms;
    const uint32 Payload = Fake.Name("Payload");
    const uint32 TimedOut = Fake.Name("TimedOut");
    // Both send 972 + 28 bytes each 100 ms. The second one is there from 6 s to 8 s
    for (int64 TimeMs = 0; TimeMs <= 10'000; TimeMs += 100)
    {
        Fake.Data.Network.push_back({TimeMs * Ms, 0, 0, 972, 1, Payload, ProfileNetKind::Sent});
        if (TimeMs >= 6000 && TimeMs < 8000)
        {
            Fake.Data.Network.push_back({TimeMs * Ms, 0, 0, 972, 2, Payload, ProfileNetKind::Sent});
        }
        if (TimeMs == 8000)
        {
            Fake.Data.Network.push_back({TimeMs * Ms, 7, 0, 0, 2, TimedOut, ProfileNetKind::Ended});
        }
    }
    const ProfileNetStats All = ProfileNetwork(Fake.Data);
    REQUIRE(All.Links.size() == 2);
    CHECK(All.Links[0].Seconds == 10.0);
    CHECK(All.Links[0].EndedFor.empty());
    CHECK(All.Links[1].StartNs == 6000 * Ms);
    CHECK(All.Links[1].Seconds == 2.0);
    CHECK(All.Links[1].Sent.Bytes == 20'000);
    CHECK(All.Links[1].EndedFor == "TimedOut");
    CHECK(All.Links[1].Unanswered == 7);
    CHECK_THAT(SummarizeNetwork(Fake.Data), ContainsSubstring("\"bytesPerSecond\": 10000.0"));

    const ProfileNetStats One = ProfileNetwork(Fake.Data, 2);
    CHECK(One.StartNs == 6000 * Ms);
    CHECK(One.Seconds == 2.0);
    CHECK(One.Sent.Packets == 20);
    CHECK(One.Links.size() == 1);
    CHECK(One.Timeline[0].SentBytes == 1000);
    CHECK(One.Threads.empty());

    // There is no peak below the average
    Fake.Data.DurationNs = 200 * Ms;
    Fake.Data.Network.resize(2);
    CHECK(ProfileNetwork(Fake.Data).PeakSentPerSecond == 10'000);
}

TEST_CASE("The CPU time of threads with one name is added", "[Profiler][ProfilerNetwork]")
{
    FakeCapture Fake;
    Fake.Data.HasNetwork = true;
    Fake.Data.DurationNs = 1'000'000'000;
    Fake.Scope("NetHost.Pump", 0, 8'000'000);
    Fake.Data.Threads.push_back(Fake.Data.Threads[0]);
    Fake.Data.Threads[1].Scopes[0].SelfNs = 1'000'000;
    const ProfileNetStats Net = ProfileNetwork(Fake.Data);
    REQUIRE(Net.Threads.size() == 1);
    CHECK(Net.Threads[0].Count == 2);
    CHECK(Net.Threads[0].BusyNs == 9'000'000);
    bool HasRow = false;
    const std::vector<ProfileCapture> Runs = {Fake.Data};
    for (const ProfileDiffRow& Row : DiffProfiles(Runs, Runs))
    {
        if (Row.Metric.starts_with("Net CPU per second"))
        {
            HasRow = true;
            CHECK(Row.A == 9.0);
        }
    }
    CHECK(HasRow);
}

TEST_CASE("A loader skips a kind of network event that it does not know", "[Profiler][ProfilerNetwork]")
{
    const uint32 Name = ProfilerBackend::RegisterName("ProfilerTest.Net");
    Profiler::SetRecordNetwork(true);
    const TempCapture File("net_kinds");
    Record(File,
           [Name]()
           {
               ProfilerBackend::RecordNetwork({.Size = 1, .Name = Name, .Kind = static_cast<ProfileNetKind>(200)});
               ProfilerBackend::RecordNetwork({.Size = 2, .Name = Name});
           });
    Profiler::SetRecordNetwork(false);
    ProfileCapture Capture;
    String Error;
    REQUIRE(ProfileCapture::Load(File.Path(), Capture, Error));
    REQUIRE(Capture.Network.size() == 1);
    CHECK(Capture.Network[0].Size == 2);
}

TEST_CASE("The worst frames with one duration are listed in file order", "[Profiler]")
{
    FakeCapture Fake;
    // Frame 100 is the slowest. The others have one duration
    for (uint64 Number = 1; Number <= 100; ++Number)
    {
        const int64 Start = static_cast<int64>(Number) * 1'000;
        Fake.Scope("Frame", Start, Number == 100 ? 900 : 500, ProfileCapture::NoParent, Number);
    }
    const String Summary = SummarizeCapture(Fake.Data);

    std::vector<uint64> Worst;
    const StringView Key = "\"frame\": ";
    for (size_t At = Summary.find(Key, Summary.find("\"worstFrames\"")); At != String::npos;
         At = Summary.find(Key, At + 1))
    {
        Worst.push_back(std::stoull(Summary.substr(At + Key.size())));
    }
    CHECK(Worst == std::vector<uint64>{100, 1, 2, 3, 4});
}

#if defined(__linux__)
// The capture goes to a pipe that nobody reads, so the writer stops in its last step, before it writes the threads.
// A thread that starts then must not take the track, and the name, of the thread that recorded
TEST_CASE("A new thread does not take the track of a capture that is being written", "[Profiler]")
{
    const TempCapture File("reuse");
    REQUIRE(mkfifo(File.Path().c_str(), 0600) == 0);
    std::latch Read(1);
    String Bytes;
    std::thread Reader(
        [&]()
        {
            std::ifstream Pipe(PathFromUtf8(File.Path()), std::ios::binary);
            Read.wait();
            Bytes.assign(std::istreambuf_iterator<char>(Pipe), std::istreambuf_iterator<char>());
        });
    REQUIRE_FALSE(Profiler::StartCapture(File.Path()).empty());
    // More than a pipe holds. The writer writes it again at the end
    ProfilerBackend::SetMetadata("test.big", String(1 << 20, 'x'));
    const auto Work = []()
    {
        FLING_PROFILE_SCOPE("ProfilerTest.Reuse");
    };
    Thread::Create({.Name = "First"}, Work)->Join();
    Profiler::StopCapture();

    ProfilerBackend::SetTotalsEnabled(true);
    Thread::Create({.Name = "Second"}, Work)->Join();
    ProfilerBackend::SetTotalsEnabled(false);

    Read.count_down();
    String Error;
    CHECK(ProfilerBackend::WaitForCapture(Error));
    // The value stays for the next captures of this process, and another test reads its file once for each byte
    ProfilerBackend::SetMetadata("test.big", "");
    Reader.join();
    ProfileCapture Capture;
    REQUIRE(ProfileCapture::Parse(Bytes, Capture, Error));
    const ProfileCapture::ThreadData* const First = ThreadNamed(Capture, "First");
    REQUIRE(First != nullptr);
    CHECK(First->Scopes.size() == 1);
}
#endif

TEST_CASE("Percentiles are times that happened", "[Profiler]")
{
    std::vector<int64> Durations;
    for (int64 i = 100; i >= 1; --i)
    {
        Durations.push_back(i * 1'000'000);
    }
    const ProfileTimes Times = ProfileTimes::Of(Durations);
    REQUIRE(Times.Count == 100);
    REQUIRE_THAT(Times.P50Ms, Catch::Matchers::WithinAbs(50.0, 1e-9));
    REQUIRE_THAT(Times.P95Ms, Catch::Matchers::WithinAbs(95.0, 1e-9));
    REQUIRE_THAT(Times.P99Ms, Catch::Matchers::WithinAbs(99.0, 1e-9));
    REQUIRE_THAT(Times.MaxMs, Catch::Matchers::WithinAbs(100.0, 1e-9));
    REQUIRE_THAT(Times.AverageMs, Catch::Matchers::WithinAbs(50.5, 1e-9));
    REQUIRE(ProfileTimes::Of({}).Count == 0);
}

TEST_CASE("The cost of a scope", "[.][ProfilerCost]")
{
    // Not a pass or fail: ./CoreTests "[ProfilerCost]" in a Release build prints it
    const auto NsPerScope = []()
    {
        constexpr int Count = 2'000'000;
        const auto Start = std::chrono::steady_clock::now();
        for (int i = 0; i < Count; ++i)
        {
            FLING_PROFILE_SCOPE("ProfilerTest.Cost");
        }
        return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - Start).count() / Count;
    };
    const double Off = NsPerScope();
    ProfilerBackend::SetTotalsEnabled(true);
    const double Totals = NsPerScope();
    ProfilerBackend::SetTotalsEnabled(false);
    double Recording = 0.0;
    const TempCapture File("cost");
    const ProfileCapture Capture = Record(File, [&]() { Recording = NsPerScope(); });
    WARN("One scope: off " << Off << " ns, --profile " << Totals << " ns, in a capture " << Recording << " ns ("
                           << Capture.DroppedEvents() << " dropped)");
}

#endif // WITH_PROFILER
