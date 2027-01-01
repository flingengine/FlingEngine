#include "Profiler.h"

#if WITH_PROFILER

#include "FlingPaths.h"
#include "GitVersion.h"
#include "Logger.h"
#include "PlatformTime.h"
#include "Profiling/CaptureFormat.h"
#include "Profiling/ProfileCapture.h"
#include "Profiling/ProfilerBackend.h"
#include "Threading/Event.h"
#include "Threading/Mutex.h"
#include "Threading/Runnable.h"
#include "Threading/Thread.h"
#include "Threading/ThreadManager.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <new>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Fling
{
    using ProfilerBackend::InvalidName;
    using ProfilerBackend::MaxNames;

    namespace Detail
    {
        constinit std::atomic<uint32> g_ProfilerMode{0};
    }

    namespace
    {
        constexpr uint32 TotalsBit = 1;
        constexpr uint32 NetworkBit = 2;
        constexpr uint32 SessionShift = 2;

        uint32 SessionOf(const uint32 t_Mode)
        {
            return t_Mode >> SessionShift;
        }

        // ---------------------------------------------------------------- names

        struct NameTable
        {
            Mutex Lock;
            /** Id minus 1 to the name. A deque: a name does not move when others are added. */
            std::deque<String> Names FLING_GUARDED_BY(Lock);
            std::unordered_map<StringView, uint32> Ids FLING_GUARDED_BY(Lock);
            uint64 Refused FLING_GUARDED_BY(Lock) = 0;
        };

        // The profiler's shared state is never destroyed: a thread or a static object may still use it at exit
        NameTable& Names()
        {
            static NameTable* const s_Names = new NameTable;
            return *s_Names;
        }

        // ---------------------------------------------------------------- threads

        /** One thing that a thread recorded. */
        struct RecordedEvent
        {
            int64 StartNs;
            int64 DurationNs;
            uint64 Number;
            uint64 AllocatedBytes;
            double Value;
            uint32 Allocations;
            uint32 Frees;
            uint32 Name;
            uint32 Session;
            uint16 Depth;
            CaptureFormat::EventKind Kind;
        };

        /** One scope's totals on one thread. One writer (the thread), so a load and a store is enough. */
        struct TotalsSlot
        {
            std::atomic<int64> TotalNs;
            std::atomic<int64> MaxNs;
            std::atomic<uint64> Calls;
        };

        constexpr uint32 SlotsPerBlock = 256;
        constexpr uint32 BlockCount = MaxNames / SlotsPerBlock;

        /** Events that a thread can hold until the writer takes them, a few milliseconds later. */
        constexpr uint64 RingSize = 1u << 16;

        /**
         * What one thread records. Its memory comes from malloc, not operator new, so the memory
         * hook does not count the profiler. It is never freed: a thread that ends gives it to the
         * next new thread.
         */
        struct ThreadTrack
        {
            ThreadTrack* Next = nullptr;
            uint32 Index = 0;
            /** False when the thread ended. */
            std::atomic<bool> InUse{true};
            /** The capture that the numbers below belong to. */
            std::atomic<uint32> Session{0};

            char Name[64] = {};
            std::atomic<bool> HasName{false};

            std::atomic<uint64> Allocations{0};
            std::atomic<uint64> Frees{0};
            std::atomic<uint64> AllocatedBytes{0};
            std::atomic<uint64> Dropped{0};

            /** Open scopes. Only the thread uses it. */
            uint16 Depth = 0;

            /** The ring: the thread moves Head, the writer moves Tail. Made for the first event of a capture. */
            std::atomic<RecordedEvent*> Ring{nullptr};
            alignas(64) std::atomic<uint64> Head{0};
            alignas(64) std::atomic<uint64> Tail{0};

            std::atomic<TotalsSlot*> Totals[BlockCount] = {};
        };

        constinit std::atomic<ThreadTrack*> g_Tracks{nullptr};
        constinit std::atomic<uint32> g_TrackCount{0};
        constinit std::atomic<uint64> g_CurrentFrame{0};
        /** The newest capture that the writer has finished: it reads no track of that capture or an older one. */
        constinit std::atomic<uint32> g_WrittenSession{0};

        // Trivial types: they can be used at any time, also while the thread ends
        constinit thread_local ThreadTrack* t_Track = nullptr;
        constinit thread_local bool t_ThreadEnded = false;
        /** The profiler itself runs: its allocations are not the program's. */
        constinit thread_local bool t_InProfiler = false;

        class InProfilerScope
        {
        public:
            InProfilerScope() : m_Was(t_InProfiler) { t_InProfiler = true; }
            ~InProfilerScope() { t_InProfiler = m_Was; }

        private:
            bool m_Was;
        };

        /** Gives the track back when the thread ends. */
        struct TrackReturner
        {
            ~TrackReturner()
            {
                t_ThreadEnded = true;
                if (t_Track != nullptr)
                {
                    t_Track->InUse.store(false, std::memory_order_release);
                    t_Track = nullptr;
                }
            }
        };

        void SetTrackName(ThreadTrack& t_This, const StringView t_Name)
        {
            if (t_Name.empty() || t_This.HasName.load(std::memory_order_relaxed))
            {
                return;
            }
            const size_t Size = std::min(t_Name.size(), sizeof(t_This.Name) - 1);
            std::memcpy(t_This.Name, t_Name.data(), Size);
            t_This.Name[Size] = '\0';
            t_This.HasName.store(true, std::memory_order_release);
        }

        ThreadTrack* MakeTrack()
        {
            if (t_ThreadEnded)
            {
                return nullptr;
            }
            const InProfilerScope Quiet;
            // Before the returner, so that it is destroyed after it
            const String& EngineName = Thread::CurrentName();
            thread_local TrackReturner Returner;
            (void)Returner;

            // The track of a thread that ended. Not one of a capture whose file is not done: the writer reads the name
            // of the track, and the file would mix two threads
            ThreadTrack* Track = nullptr;
            for (ThreadTrack* Each = g_Tracks.load(std::memory_order_acquire); Each != nullptr; Each = Each->Next)
            {
                bool Expected = false;
                // Acquire, so that Session is the last value that the ended thread stored
                if (!Each->InUse.load(std::memory_order_acquire) &&
                    Each->Session.load(std::memory_order_relaxed) <= g_WrittenSession.load(std::memory_order_acquire) &&
                    Each->InUse.compare_exchange_strong(Expected, true, std::memory_order_acquire))
                {
                    Track = Each;
                    Track->HasName.store(false, std::memory_order_relaxed);
                    Track->Depth = 0;
                    break;
                }
            }
            if (Track == nullptr)
            {
                void* const Memory = std::malloc(sizeof(ThreadTrack) + alignof(ThreadTrack));
                if (Memory == nullptr)
                {
                    return nullptr;
                }
                void* Aligned = Memory;
                size_t Space = sizeof(ThreadTrack) + alignof(ThreadTrack);
                std::align(alignof(ThreadTrack), sizeof(ThreadTrack), Aligned, Space);
                Track = new (Aligned) ThreadTrack;
                Track->Index = g_TrackCount.fetch_add(1, std::memory_order_relaxed);
                Track->Next = g_Tracks.load(std::memory_order_relaxed);
                while (!g_Tracks.compare_exchange_weak(
                    Track->Next, Track, std::memory_order_release, std::memory_order_relaxed))
                {
                }
            }
            SetTrackName(*Track, EngineName);
            t_Track = Track;
            return Track;
        }

        ThreadTrack* LocalTrack()
        {
            return t_Track != nullptr ? t_Track : MakeTrack();
        }

        /** Start the thread's numbers again when a new capture began. */
        void EnterSession(ThreadTrack& t_This, const uint32 t_Session)
        {
            if (t_This.Session.load(std::memory_order_relaxed) == t_Session)
            {
                return;
            }
            t_This.Allocations.store(0, std::memory_order_relaxed);
            t_This.Frees.store(0, std::memory_order_relaxed);
            t_This.AllocatedBytes.store(0, std::memory_order_relaxed);
            t_This.Dropped.store(0, std::memory_order_relaxed);
            t_This.Session.store(t_Session, std::memory_order_release);
        }

        /** Add to a number that only this thread writes. */
        void Add(std::atomic<uint64>& t_Number, const uint64 t_Amount)
        {
            t_Number.store(t_Number.load(std::memory_order_relaxed) + t_Amount, std::memory_order_relaxed);
        }

        void Push(ThreadTrack& t_This, const RecordedEvent& t_Event)
        {
            RecordedEvent* Ring = t_This.Ring.load(std::memory_order_relaxed);
            if (Ring == nullptr)
            {
                Ring = static_cast<RecordedEvent*>(std::malloc(sizeof(RecordedEvent) * RingSize));
                t_This.Ring.store(Ring, std::memory_order_release);
            }
            const uint64 Head = t_This.Head.load(std::memory_order_relaxed);
            if (Ring == nullptr || Head - t_This.Tail.load(std::memory_order_acquire) >= RingSize)
            {
                Add(t_This.Dropped, 1);
                return;
            }
            Ring[Head % RingSize] = t_Event;
            t_This.Head.store(Head + 1, std::memory_order_release);
        }

        void AddTotals(ThreadTrack& t_This, const uint32 t_Name, const int64 t_DurationNs)
        {
            const uint32 Index = t_Name - 1;
            std::atomic<TotalsSlot*>& Block = t_This.Totals[Index / SlotsPerBlock];
            TotalsSlot* Slots = Block.load(std::memory_order_relaxed);
            if (Slots == nullptr)
            {
                void* const Memory = std::malloc(sizeof(TotalsSlot) * SlotsPerBlock);
                if (Memory == nullptr)
                {
                    return;
                }
                Slots = static_cast<TotalsSlot*>(Memory);
                for (uint32 i = 0; i < SlotsPerBlock; ++i)
                {
                    new (Slots + i) TotalsSlot{};
                }
                Block.store(Slots, std::memory_order_release);
            }
            TotalsSlot& S = Slots[Index % SlotsPerBlock];
            S.TotalNs.store(S.TotalNs.load(std::memory_order_relaxed) + t_DurationNs, std::memory_order_relaxed);
            Add(S.Calls, 1);
            if (t_DurationNs > S.MaxNs.load(std::memory_order_relaxed))
            {
                S.MaxNs.store(t_DurationNs, std::memory_order_relaxed);
            }
        }

        // ---------------------------------------------------------------- captures

        /** What the modules said about the run, for the next captures. */
        struct RunFacts
        {
            Mutex Lock;
            std::map<String, String> Metadata FLING_GUARDED_BY(Lock);
            std::map<String, std::vector<String>> Orders FLING_GUARDED_BY(Lock);
        };

        RunFacts& Facts()
        {
            static RunFacts* const s_Facts = new RunFacts;
            return *s_Facts;
        }

        void Log(const bool t_Ok, const StringView t_Text)
        {
            // A test or a tool can use the profiler with no logger
            if (Logger::GetCurrentConsole() == nullptr || Logger::GetCurrentLogFile() == nullptr)
            {
                return;
            }
            if (t_Ok)
            {
                F_LOG_TRACE("{}", t_Text);
            }
            else
            {
                F_LOG_ERROR("{}", t_Text);
            }
        }

        String TrackName(const ThreadTrack& t_Track)
        {
            return t_Track.HasName.load(std::memory_order_acquire) ? String(t_Track.Name)
                                                                   : "Thread #" + std::to_string(t_Track.Index);
        }

        /** The thread that moves events from the rings to the file, and closes it at the end. */
        class CaptureWriter final : public Runnable
        {
        public:
            CaptureWriter(String t_Path, std::ofstream t_File, const uint32 t_Session, const bool t_RecordNetwork)
                : m_Path(std::move(t_Path)),
                  m_File(std::move(t_File)),
                  m_Session(t_Session),
                  m_StartNs(PlatformTime::SteadyNanoseconds())
            {
                m_File.write(CaptureFormat::Magic, sizeof(CaptureFormat::Magic));
                m_Out.Fixed32(CaptureFormat::Version);
                m_File.write(m_Out.Bytes().data(), static_cast<std::streamsize>(m_Out.Bytes().size()));
                WriteFacts();
                if (t_RecordNetwork)
                {
                    // So that the loader can tell a run with no traffic from one that did not record it
                    m_Out.Clear();
                    m_Out.Var(0);
                    WriteBlock(CaptureFormat::BlockType::Net);
                }
            }

            void Stop() override
            {
                int64 NotSet = 0;
                m_EndNs.compare_exchange_strong(NotSet, PlatformTime::SteadyNanoseconds(), std::memory_order_acq_rel);
                m_Wake.Signal();
            }

            uint32 Run() override
            {
                t_InProfiler = true;
                while (m_EndNs.load(std::memory_order_acquire) == 0)
                {
                    m_Wake.WaitFor(std::chrono::milliseconds(2));
                    DrainAll();
                }
                DrainAll();
                Finish();
                return 0;
            }

            /** After the thread has ended. Empty: the file was written. */
            const String& GetError() const { return m_Error; }

        private:
            void DrainAll()
            {
                for (ThreadTrack* Each = g_Tracks.load(std::memory_order_acquire); Each != nullptr; Each = Each->Next)
                {
                    Drain(*Each);
                }
                m_File.flush();
            }

            void Drain(ThreadTrack& t_Track)
            {
                const uint64 Tail = t_Track.Tail.load(std::memory_order_relaxed);
                const uint64 Head = t_Track.Head.load(std::memory_order_acquire);
                if (Tail == Head)
                {
                    return;
                }
                if (t_Track.Index >= m_Seen.size())
                {
                    m_Seen.resize(t_Track.Index + 1, false);
                }
                const RecordedEvent* Ring = t_Track.Ring.load(std::memory_order_acquire);
                m_Events.Clear();
                m_Network.Clear();
                uint64 Count = 0;
                uint64 NetworkCount = 0;
                int64 PreviousNs = m_StartNs;
                int64 PreviousNetworkNs = m_StartNs;
                for (uint64 i = Tail; i != Head; ++i)
                {
                    const RecordedEvent& Each = Ring[i % RingSize];
                    // A thread that was late: the event is of the capture before
                    if (Each.Session != m_Session)
                    {
                        continue;
                    }
                    if (Each.Kind == CaptureFormat::EventKind::Network)
                    {
                        WriteNetworkEvent(Each, PreviousNetworkNs);
                        PreviousNetworkNs = Each.StartNs;
                        ++NetworkCount;
                    }
                    else
                    {
                        if (!m_Seen[t_Track.Index])
                        {
                            // Now, not only at the end, so a capture that a crash cuts off has the names. Only for a
                            // track of this capture: another one can go to a new thread while this runs
                            m_Seen[t_Track.Index] = true;
                            WriteThread(t_Track);
                        }
                        WriteEvent(Each, PreviousNs);
                        PreviousNs = Each.StartNs;
                        ++Count;
                    }
                }
                t_Track.Tail.store(Head, std::memory_order_release);
                if (Count + NetworkCount == 0)
                {
                    return;
                }
                // After the events were taken, so every id in them has its name in the file
                WriteNewNames();
                if (Count > 0)
                {
                    m_Out.Clear();
                    m_Out.Var(t_Track.Index);
                    m_Out.Var(Count);
                    WriteBlock(CaptureFormat::BlockType::Events, m_Events.Bytes());
                }
                if (NetworkCount > 0)
                {
                    m_Out.Clear();
                    m_Out.Var(NetworkCount);
                    WriteBlock(CaptureFormat::BlockType::Net, m_Network.Bytes());
                }
            }

            /** RecordNetwork says which value is where. */
            void WriteNetworkEvent(const RecordedEvent& t_Event, const int64 t_PreviousNs)
            {
                m_Network.Byte(static_cast<uint8>(t_Event.Depth));
                m_Network.Var(t_Event.Allocations);
                m_Network.SignedVar(t_Event.StartNs - t_PreviousNs);
                m_Network.Var(t_Event.Name);
                m_Network.Var(t_Event.Number);
                m_Network.Var(t_Event.Frees);
                m_Network.Var(t_Event.AllocatedBytes);
            }

            void WriteEvent(const RecordedEvent& t_Event, const int64 t_PreviousNs)
            {
                using namespace CaptureFormat;
                const bool bScope = t_Event.Kind != EventKind::Counter;
                const bool bMemory = bScope && (t_Event.Allocations | t_Event.Frees) != 0;
                const bool bNumber = bScope && t_Event.Number != 0;
                m_Events.Byte(static_cast<uint8>(static_cast<uint8>(t_Event.Kind) | (bNumber ? HasNumber : 0) |
                                                 (bMemory ? HasMemory : 0)));
                m_Events.Var(t_Event.Name);
                m_Events.SignedVar(t_Event.StartNs - t_PreviousNs);
                if (!bScope)
                {
                    m_Events.Fixed64(std::bit_cast<uint64>(t_Event.Value));
                    return;
                }
                m_Events.Var(static_cast<uint64>(std::max<int64>(t_Event.DurationNs, 0)));
                m_Events.Var(t_Event.Depth);
                if (bNumber)
                {
                    m_Events.Var(t_Event.Number);
                }
                if (bMemory)
                {
                    m_Events.Var(t_Event.Allocations);
                    m_Events.Var(t_Event.Frees);
                    m_Events.Var(t_Event.AllocatedBytes);
                }
            }

            void WriteNewNames()
            {
                m_Out.Clear();
                {
                    NameTable& Table = Names();
                    const ScopedLock Lock(Table.Lock);
                    for (; m_NamesWritten < Table.Names.size(); ++m_NamesWritten)
                    {
                        m_Out.Var(m_NamesWritten + 1);
                        m_Out.Text(Table.Names[m_NamesWritten]);
                    }
                }
                WriteBlock(CaptureFormat::BlockType::Names);
            }

            void WriteThread(const ThreadTrack& t_Track)
            {
                m_Out.Clear();
                m_Out.Var(t_Track.Index);
                m_Out.Text(TrackName(t_Track));
                m_Out.Var(t_Track.Allocations.load(std::memory_order_relaxed));
                m_Out.Var(t_Track.Frees.load(std::memory_order_relaxed));
                m_Out.Var(t_Track.AllocatedBytes.load(std::memory_order_relaxed));
                m_Out.Var(t_Track.Dropped.load(std::memory_order_relaxed));
                WriteBlock(CaptureFormat::BlockType::Thread);
            }

            void WriteFacts()
            {
                RunFacts& Run = Facts();
                const ScopedLock Lock(Run.Lock);
                m_Out.Clear();
                for (const auto& [Key, Value] : Run.Metadata)
                {
                    m_Out.Text(Key);
                    m_Out.Text(Value);
                }
                WriteBlock(CaptureFormat::BlockType::Meta);
                for (const auto& [Parent, Children] : Run.Orders)
                {
                    m_Out.Clear();
                    m_Out.Text(Parent);
                    m_Out.Var(Children.size());
                    for (const String& Child : Children)
                    {
                        m_Out.Text(Child);
                    }
                    WriteBlock(CaptureFormat::BlockType::Order);
                }
            }

            /** Write what is in m_Out, then t_Rest, as one block. Nothing when both are empty. */
            void WriteBlock(const CaptureFormat::BlockType t_Type, const StringView t_Rest = {})
            {
                const String& Start = m_Out.Bytes();
                if (Start.empty() && t_Rest.empty())
                {
                    return;
                }
                CaptureFormat::Writer Header;
                Header.Fixed32(static_cast<uint32>(t_Type));
                Header.Fixed32(static_cast<uint32>(Start.size() + t_Rest.size()));
                m_File.write(Header.Bytes().data(), static_cast<std::streamsize>(Header.Bytes().size()));
                m_File.write(Start.data(), static_cast<std::streamsize>(Start.size()));
                m_File.write(t_Rest.data(), static_cast<std::streamsize>(t_Rest.size()));
            }

            void Finish()
            {
                // Again: the level or the GPU may have changed since the start, and the threads have their last numbers
                WriteFacts();
                std::vector<String> Recorded;
                for (ThreadTrack* Each = g_Tracks.load(std::memory_order_acquire); Each != nullptr; Each = Each->Next)
                {
                    if (Each->Session.load(std::memory_order_acquire) == m_Session)
                    {
                        WriteThread(*Each);
                        Recorded.push_back(TrackName(*Each));
                    }
                }
                // The other threads of the engine, which recorded nothing
                uint32 Index = g_TrackCount.load(std::memory_order_relaxed);
                for (const ThreadInfo& Each : ThreadManager::GetThreads())
                {
                    if (Each.Id != Thread::CurrentId() && std::ranges::find(Recorded, Each.Name) == Recorded.end())
                    {
                        m_Out.Clear();
                        m_Out.Var(Index++);
                        m_Out.Text(Each.Name);
                        for (int i = 0; i < 4; ++i)
                        {
                            m_Out.Var(0);
                        }
                        WriteBlock(CaptureFormat::BlockType::Thread);
                    }
                }
                m_Out.Clear();
                m_Out.Var(static_cast<uint64>(m_EndNs.load(std::memory_order_relaxed) - m_StartNs));
                {
                    NameTable& Table = Names();
                    const ScopedLock Lock(Table.Lock);
                    m_Out.Var(Table.Refused);
                }
                WriteBlock(CaptureFormat::BlockType::End);
                // Every read of a track is done
                g_WrittenSession.store(m_Session, std::memory_order_release);
                m_File.close();
                if (m_File.fail())
                {
                    m_Error = "Cannot write all of " + m_Path;
                }
                Log(m_Error.empty(), m_Error.empty() ? "Profile capture saved to " + m_Path : m_Error);
            }

            const String m_Path;
            std::ofstream m_File;
            const uint32 m_Session;
            const int64 m_StartNs;
            std::atomic<int64> m_EndNs{0};
            Event m_Wake{EventReset::Auto};
            size_t m_NamesWritten = 0;
            std::vector<bool> m_Seen;
            CaptureFormat::Writer m_Out;
            CaptureFormat::Writer m_Events;
            CaptureFormat::Writer m_Network;
            String m_Error;
        };

        struct CaptureControl
        {
            Mutex Lock;
            std::shared_ptr<CaptureWriter> Writer FLING_GUARDED_BY(Lock);
            std::shared_ptr<Thread> WriterThread FLING_GUARDED_BY(Lock);
            uint32 LastSession FLING_GUARDED_BY(Lock) = 0;
            uint32 DefaultNames FLING_GUARDED_BY(Lock) = 0;
            bool RecordNetwork FLING_GUARDED_BY(Lock) = false;
        };

        CaptureControl& Control()
        {
            static CaptureControl* const s_Control = new CaptureControl;
            return *s_Control;
        }

        String LocalTime(const StringView t_Format)
        {
            const std::time_t Now = std::time(nullptr);
            std::tm Local = {};
#if defined(_WIN32)
            localtime_s(&Local, &Now);
#else
            localtime_r(&Now, &Local);
#endif
            std::ostringstream Text;
            Text << std::put_time(&Local, String(t_Format).c_str());
            return Text.str();
        }

        void SetBuildFacts()
        {
            ProfilerBackend::SetMetadata("build", FLING_BUILD_TYPE);
            ProfilerBackend::SetMetadata("commitAtConfigure", GIT_COMMIT_HASH);
#if defined(_WIN32)
            ProfilerBackend::SetMetadata("platform", "windows");
#else
            ProfilerBackend::SetMetadata("platform", "linux");
#endif
            ProfilerBackend::SetMetadata("startedAt", LocalTime("%Y-%m-%d %H:%M:%S"));
        }
    } // namespace

    // -------------------------------------------------------------------- Profiler

    String Profiler::StartCapture(const StringView t_Path)
    {
        const InProfilerScope Quiet;
        CaptureControl& C = Control();
        const ScopedLock Lock(C.Lock);
        if (IsCapturing())
        {
            Log(false, "Profile capture not started: one is recording");
            return {};
        }
        if (C.WriterThread)
        {
            // The file of the last capture
            C.WriterThread->Join();
            C.WriterThread.reset();
        }

        String Path = t_Path.empty() ? FlingPaths::ProjectSavedDir() + "/Profiles/" + LocalTime("%Y-%m-%d_%H-%M-%S") +
                                           "_" + std::to_string(++C.DefaultNames)
                                     : FlingPaths::ResolveProjectPath(t_Path);
        if (!Path.ends_with(ProfileCapture::Extension))
        {
            Path += ProfileCapture::Extension;
        }
        std::error_code Ignored;
        std::filesystem::create_directories(PathFromUtf8(Path).parent_path(), Ignored);
        std::ofstream File(PathFromUtf8(Path), std::ios::binary | std::ios::trunc);
        if (!File)
        {
            Log(false, "Profile capture not started: cannot write " + Path);
            return {};
        }

        SetBuildFacts();
        const uint32 Session = ++C.LastSession;
        C.Writer = std::make_shared<CaptureWriter>(Path, std::move(File), Session, C.RecordNetwork);
        C.WriterThread = Thread::Create(C.Writer, {.Name = "Profiler"});
        if (!C.WriterThread)
        {
            Log(false, "Profile capture not started: no thread to write it");
            C.Writer.reset();
            return {};
        }
        // The capture bits are 0 here. Not a store: SetTotalsEnabled can change its bit at the same time
        Detail::g_ProfilerMode.fetch_or((Session << SessionShift) | (C.RecordNetwork ? NetworkBit : 0),
                                        std::memory_order_acq_rel);
        Log(true, "Profile capture started: " + Path);
        return Path;
    }

    void Profiler::StopCapture()
    {
        CaptureControl& C = Control();
        const ScopedLock Lock(C.Lock);
        if (!IsCapturing())
        {
            return;
        }
        Detail::g_ProfilerMode.fetch_and(TotalsBit, std::memory_order_acq_rel);
        C.Writer->Stop();
    }

    bool Profiler::IsCapturing()
    {
        return ProfilerBackend::IsCapturing();
    }

    void Profiler::SetRecordNetwork(const bool t_On)
    {
        CaptureControl& C = Control();
        const ScopedLock Lock(C.Lock);
        C.RecordNetwork = t_On;
    }

    // -------------------------------------------------------------------- scopes and counters

    namespace Detail
    {
        namespace
        {
            uint32 IdOf(ProfileSite& t_Site)
            {
                uint32 Id = t_Site.Id.load(std::memory_order_relaxed);
                if (Id == 0) [[unlikely]]
                {
                    Id = ProfilerBackend::RegisterName(t_Site.Name);
                    t_Site.Id.store(Id, std::memory_order_relaxed);
                }
                return Id;
            }
        } // namespace

        uint32 ProfileScope::SiteId(ProfileSite& t_Site)
        {
            return IdOf(t_Site);
        }

        void ProfileScope::Begin(const uint32 t_Id, const uint64 t_Number)
        {
            ThreadTrack* const Track = LocalTrack();
            if (Track == nullptr || t_Id == InvalidName || t_Id == 0)
            {
                m_Mode = 0;
                return;
            }
            if (const uint32 Session = SessionOf(m_Mode); Session != 0)
            {
                EnterSession(*Track, Session);
            }
            m_Id = t_Id;
            m_Number = t_Number;
            m_Allocations = Track->Allocations.load(std::memory_order_relaxed);
            m_Frees = Track->Frees.load(std::memory_order_relaxed);
            m_AllocatedBytes = Track->AllocatedBytes.load(std::memory_order_relaxed);
            ++Track->Depth;
            m_StartNs = PlatformTime::SteadyNanoseconds();
        }

        void ProfileScope::End()
        {
            const int64 DurationNs = PlatformTime::SteadyNanoseconds() - m_StartNs;
            ThreadTrack* const Track = t_Track;
            if (Track == nullptr)
            {
                return;
            }
            --Track->Depth;
            if ((m_Mode & TotalsBit) != 0)
            {
                AddTotals(*Track, m_Id, DurationNs);
            }
            const uint32 Session = SessionOf(m_Mode);
            if (Session == 0 || Session != SessionOf(g_ProfilerMode.load(std::memory_order_relaxed)))
            {
                return;
            }
            RecordedEvent Done{};
            Done.StartNs = m_StartNs;
            Done.DurationNs = DurationNs;
            Done.Number = m_Number;
            Done.Allocations = static_cast<uint32>(Track->Allocations.load(std::memory_order_relaxed) - m_Allocations);
            Done.Frees = static_cast<uint32>(Track->Frees.load(std::memory_order_relaxed) - m_Frees);
            Done.AllocatedBytes = Track->AllocatedBytes.load(std::memory_order_relaxed) - m_AllocatedBytes;
            Done.Name = m_Id;
            Done.Session = Session;
            Done.Depth = Track->Depth;
            Done.Kind = CaptureFormat::EventKind::Scope;
            Push(*Track, Done);
        }

        void RecordCounter(ProfileSite& t_Site, const double t_Value)
        {
            ProfilerBackend::RecordCounter(IdOf(t_Site), t_Value);
        }
    } // namespace Detail

    // -------------------------------------------------------------------- ProfilerBackend

    namespace ProfilerBackend
    {
        namespace
        {
            /** Give an event that is not a scope of this thread to its ring. */
            void Record(const uint32 t_NameId, RecordedEvent t_Event)
            {
                const uint32 Session = SessionOf(Fling::Detail::g_ProfilerMode.load(std::memory_order_relaxed));
                if (Session == 0 || t_NameId == InvalidName || t_NameId == 0)
                {
                    return;
                }
                if (ThreadTrack* const Track = LocalTrack())
                {
                    EnterSession(*Track, Session);
                    t_Event.Name = t_NameId;
                    t_Event.Session = Session;
                    Push(*Track, t_Event);
                }
            }
        } // namespace

        uint32 RegisterName(const StringView t_Name)
        {
            const InProfilerScope Quiet;
            NameTable& Table = Names();
            const ScopedLock Lock(Table.Lock);
            if (const auto Found = Table.Ids.find(t_Name); Found != Table.Ids.end())
            {
                return Found->second;
            }
            if (Table.Names.size() >= MaxNames)
            {
                ++Table.Refused;
                return InvalidName;
            }
            Table.Names.emplace_back(t_Name);
            const uint32 Id = static_cast<uint32>(Table.Names.size());
            Table.Ids.emplace(Table.Names.back(), Id);
            return Id;
        }

        void RecordCounter(const uint32 t_NameId, const double t_Value)
        {
            RecordedEvent Sample{};
            Sample.StartNs = PlatformTime::SteadyNanoseconds();
            Sample.Value = t_Value;
            Sample.Kind = CaptureFormat::EventKind::Counter;
            Record(t_NameId, Sample);
        }

        void RecordNetwork(const ProfileNetEvent t_Event)
        {
            if (!IsRecordingNetwork())
            {
                return;
            }
            // In the values of a scope, so that the events of a scope are not larger for it
            RecordedEvent Net{};
            Net.StartNs = t_Event.TimeNs != 0 ? t_Event.TimeNs : PlatformTime::SteadyNanoseconds();
            Net.Number = t_Event.Packet;
            Net.AllocatedBytes = t_Event.Extra;
            Net.Allocations = t_Event.Link;
            Net.Frees = t_Event.Size;
            Net.Depth = static_cast<uint16>(t_Event.Kind);
            Net.Kind = CaptureFormat::EventKind::Network;
            Record(t_Event.Name, Net);
        }

        void RecordGpuScope(const uint32 t_NameId,
                            const int64 t_StartNs,
                            const int64 t_DurationNs,
                            const uint32 t_Depth,
                            const uint64 t_Frame)
        {
            RecordedEvent Pass{};
            Pass.StartNs = t_StartNs;
            Pass.DurationNs = t_DurationNs;
            Pass.Number = t_Frame;
            Pass.Depth = static_cast<uint16>(t_Depth);
            Pass.Kind = CaptureFormat::EventKind::GpuScope;
            Record(t_NameId, Pass);
        }

        void SetCurrentFrame(const uint64 t_Frame)
        {
            g_CurrentFrame.store(t_Frame, std::memory_order_relaxed);
        }

        uint64 CurrentFrame()
        {
            return g_CurrentFrame.load(std::memory_order_relaxed);
        }

        void SetMetadata(const StringView t_Key, const StringView t_Value)
        {
            RunFacts& Run = Facts();
            const ScopedLock Lock(Run.Lock);
            Run.Metadata[String(t_Key)] = String(t_Value);
        }

        void DeclareOrder(const StringView t_Parent, const std::span<const StringView> t_Names)
        {
            RunFacts& Run = Facts();
            const ScopedLock Lock(Run.Lock);
            Run.Orders[String(t_Parent)] = std::vector<String>(t_Names.begin(), t_Names.end());
        }

        bool WaitForCapture(String& t_OutError)
        {
            CaptureControl& C = Control();
            const ScopedLock Lock(C.Lock);
            if (C.WriterThread && !IsCapturing())
            {
                C.WriterThread->Join();
                C.WriterThread.reset();
            }
            t_OutError = C.Writer && !IsCapturing() ? C.Writer->GetError() : String{};
            return t_OutError.empty();
        }

        void FlushCapture()
        {
            for (const ThreadTrack* Each = g_Tracks.load(std::memory_order_acquire); Each != nullptr; Each = Each->Next)
            {
                const uint64 Head = Each->Head.load(std::memory_order_acquire);
                while (IsCapturing() && Each->Tail.load(std::memory_order_acquire) < Head)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        }

        void SetTotalsEnabled(const bool t_On)
        {
            if (t_On)
            {
                Fling::Detail::g_ProfilerMode.fetch_or(TotalsBit, std::memory_order_relaxed);
            }
            else
            {
                Fling::Detail::g_ProfilerMode.fetch_and(~TotalsBit, std::memory_order_relaxed);
            }
        }

        void ResetTotals()
        {
            for (ThreadTrack* Each = g_Tracks.load(std::memory_order_acquire); Each != nullptr; Each = Each->Next)
            {
                for (const std::atomic<TotalsSlot*>& Block : Each->Totals)
                {
                    TotalsSlot* const Slots = Block.load(std::memory_order_acquire);
                    for (uint32 i = 0; Slots != nullptr && i < SlotsPerBlock; ++i)
                    {
                        Slots[i].TotalNs.store(0, std::memory_order_relaxed);
                        Slots[i].MaxNs.store(0, std::memory_order_relaxed);
                        Slots[i].Calls.store(0, std::memory_order_relaxed);
                    }
                }
            }
        }

        String TotalsReport(const double t_WallSeconds)
        {
            struct Row
            {
                String Name;
                int64 TotalNs = 0;
                int64 MaxNs = 0;
                uint64 Calls = 0;
            };
            std::vector<Row> Rows;
            uint64 Refused = 0;
            {
                NameTable& Table = Names();
                const ScopedLock Lock(Table.Lock);
                Refused = Table.Refused;
                for (uint32 i = 0; i < Table.Names.size(); ++i)
                {
                    Row R;
                    for (ThreadTrack* Each = g_Tracks.load(std::memory_order_acquire); Each != nullptr;
                         Each = Each->Next)
                    {
                        const TotalsSlot* const Slots = Each->Totals[i / SlotsPerBlock].load(std::memory_order_acquire);
                        if (Slots == nullptr)
                        {
                            continue;
                        }
                        const TotalsSlot& S = Slots[i % SlotsPerBlock];
                        R.TotalNs += S.TotalNs.load(std::memory_order_relaxed);
                        R.MaxNs = std::max<int64>(R.MaxNs, S.MaxNs.load(std::memory_order_relaxed));
                        R.Calls += S.Calls.load(std::memory_order_relaxed);
                    }
                    if (R.Calls > 0)
                    {
                        R.Name = Table.Names[i];
                        Rows.push_back(std::move(R));
                    }
                }
            }
            std::sort(Rows.begin(), Rows.end(), [](const Row& A, const Row& B) { return A.TotalNs > B.TotalNs; });

            String Out = "Profile (ms; times add up across threads)\n";
            char Line[256];
            std::snprintf(Line,
                          sizeof(Line),
                          "%-40s %10s %10s %10s %10s %7s\n",
                          "scope",
                          "calls",
                          "total",
                          "avg",
                          "max",
                          "wall%");
            Out += Line;
            for (const Row& R : Rows)
            {
                const double TotalMs = static_cast<double>(R.TotalNs) * 1e-6;
                const double Share = t_WallSeconds > 0.0 ? TotalMs / (t_WallSeconds * 1000.0) * 100.0 : 0.0;
                std::snprintf(Line,
                              sizeof(Line),
                              "%-40.120s %10llu %10.2f %10.4f %10.4f %6.1f%%\n",
                              R.Name.c_str(),
                              static_cast<unsigned long long>(R.Calls),
                              TotalMs,
                              TotalMs / static_cast<double>(R.Calls),
                              static_cast<double>(R.MaxNs) * 1e-6,
                              Share);
                Out += Line;
            }
            if (Refused > 0)
            {
                Out += "Not recorded: more than " + std::to_string(MaxNames) + " different names\n";
            }
            return Out;
        }

        void NameThisThread(const StringView t_Name)
        {
            if (t_Track != nullptr)
            {
                SetTrackName(*t_Track, t_Name);
            }
        }

        void CountAllocation(const size_t t_Bytes)
        {
            if (t_InProfiler)
            {
                return;
            }
            const uint32 Session = SessionOf(Fling::Detail::g_ProfilerMode.load(std::memory_order_relaxed));
            ThreadTrack* const Track = LocalTrack();
            if (Track == nullptr || Session == 0)
            {
                return;
            }
            EnterSession(*Track, Session);
            Add(Track->Allocations, 1);
            Add(Track->AllocatedBytes, t_Bytes);
        }

        void CountFree()
        {
            if (t_InProfiler)
            {
                return;
            }
            const uint32 Session = SessionOf(Fling::Detail::g_ProfilerMode.load(std::memory_order_relaxed));
            ThreadTrack* const Track = LocalTrack();
            if (Track == nullptr || Session == 0)
            {
                return;
            }
            EnterSession(*Track, Session);
            Add(Track->Frees, 1);
        }
    } // namespace ProfilerBackend
} // namespace Fling

#endif // WITH_PROFILER
