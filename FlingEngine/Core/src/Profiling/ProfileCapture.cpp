#include "Profiling/ProfileCapture.h"

#if WITH_PROFILER

#include "Profiling/CaptureFormat.h"

#include <algorithm>
#include <bit>
#include <fstream>
#include <iterator>

namespace Fling
{
    namespace
    {
        using namespace CaptureFormat;

        /** A name id larger than any that the writer makes means a damaged file, not a table to allocate. */
        constexpr uint64 MaxNameId = 1u << 20;
        constexpr uint64 MaxThreads = 1u << 16;

        class Parser
        {
        public:
            explicit Parser(ProfileCapture& t_Out) : m_Out(t_Out) {}

            bool Block(const BlockType t_Type, Reader& t_In)
            {
                switch (t_Type)
                {
                case BlockType::Meta:
                    while (!t_In.AtEnd() && t_In.Ok())
                    {
                        const String Key(t_In.Text());
                        m_Out.Metadata[Key] = String(t_In.Text());
                    }
                    break;
                case BlockType::Names:
                    while (!t_In.AtEnd() && t_In.Ok())
                    {
                        const uint64 Id = t_In.Var();
                        if (Id > MaxNameId)
                        {
                            return false;
                        }
                        if (Id >= m_Out.Names.size())
                        {
                            m_Out.Names.resize(Id + 1);
                        }
                        m_Out.Names[Id] = String(t_In.Text());
                    }
                    break;
                case BlockType::Thread:
                    if (ProfileCapture::ThreadData* const Thread = ThreadAt(t_In.Var()))
                    {
                        Thread->Name = String(t_In.Text());
                        Thread->Allocations = t_In.Var();
                        Thread->Frees = t_In.Var();
                        Thread->AllocatedBytes = t_In.Var();
                        Thread->Dropped = t_In.Var();
                        break;
                    }
                    return false;
                case BlockType::Order:
                {
                    std::vector<String>& Order = m_Out.Orders[String(t_In.Text())];
                    Order.clear();
                    t_In.Var();
                    while (!t_In.AtEnd() && t_In.Ok())
                    {
                        Order.emplace_back(t_In.Text());
                    }
                    break;
                }
                case BlockType::Events:
                    return Events(t_In);
                case BlockType::End:
                    m_Out.DurationNs = static_cast<int64>(t_In.Var());
                    if (!IsTime(m_Out.DurationNs))
                    {
                        return false;
                    }
                    m_Out.RefusedNames = t_In.Var();
                    m_Out.Complete = true;
                    break;
                case BlockType::Net:
                    return Network(t_In);
                default:
                    // From a newer build
                    ++m_Out.UnknownBlocks;
                    break;
                }
                return t_In.Ok();
            }

            /** Every event names something in the file. */
            bool NamesAreValid() const
            {
                const auto IsValid = [this](const auto& t_Each)
                {
                    return t_Each.Name < m_Out.Names.size();
                };
                return std::ranges::all_of(m_Out.Samples, IsValid) && std::ranges::all_of(m_Out.Network, IsValid) &&
                       std::ranges::all_of(m_Out.Gpu.Scopes, IsValid) &&
                       std::ranges::all_of(m_Out.Threads,
                                           [&](const ProfileCapture::ThreadData& t_Thread)
                                           { return std::ranges::all_of(t_Thread.Scopes, IsValid); });
            }

        private:
            ProfileCapture::ThreadData* ThreadAt(const uint64 t_Index)
            {
                if (t_Index >= MaxThreads)
                {
                    return nullptr;
                }
                if (t_Index >= m_Out.Threads.size())
                {
                    m_Out.Threads.resize(t_Index + 1);
                }
                return &m_Out.Threads[t_Index];
            }

            /** Times of more than a year are damage. With this limit, a time plus a duration cannot overflow. */
            static bool IsTime(const int64 t_Ns)
            {
                constexpr int64 MaxNs = int64{1} << 55;
                return t_Ns >= -MaxNs && t_Ns <= MaxNs;
            }

            /** The times in a block are steps from the one before. */
            static bool AddStep(Reader& t_In, int64& t_TimeNs)
            {
                const int64 StepNs = t_In.SignedVar();
                if (!IsTime(StepNs))
                {
                    return false;
                }
                t_TimeNs += StepNs;
                return IsTime(t_TimeNs);
            }

            bool Events(Reader& t_In)
            {
                const uint64 Index = t_In.Var();
                const uint64 Count = t_In.Var();
                if (ThreadAt(Index) == nullptr)
                {
                    return false;
                }
                int64 TimeNs = 0;
                for (uint64 i = 0; i < Count && t_In.Ok(); ++i)
                {
                    const uint8 Tag = t_In.Byte();
                    const EventKind Kind = static_cast<EventKind>(Tag & KindMask);
                    const uint32 Name = static_cast<uint32>(std::min<uint64>(t_In.Var(), 0xFFFFFFFFu));
                    if (!AddStep(t_In, TimeNs))
                    {
                        return false;
                    }
                    m_LastNs = std::max(m_LastNs, TimeNs);
                    if (Kind == EventKind::Counter)
                    {
                        m_Out.Samples.push_back({TimeNs, std::bit_cast<double>(t_In.Fixed64()), Name});
                        continue;
                    }
                    if (Kind != EventKind::Scope && Kind != EventKind::GpuScope)
                    {
                        return false;
                    }
                    ProfileCapture::Scope Each;
                    Each.StartNs = TimeNs;
                    Each.Name = Name;
                    Each.DurationNs = static_cast<int64>(t_In.Var());
                    if (!IsTime(Each.DurationNs))
                    {
                        return false;
                    }
                    Each.Depth = static_cast<uint32>(t_In.Var());
                    Each.Number = (Tag & HasNumber) != 0 ? t_In.Var() : 0;
                    if ((Tag & HasMemory) != 0)
                    {
                        Each.Allocations = static_cast<uint32>(t_In.Var());
                        Each.Frees = static_cast<uint32>(t_In.Var());
                        Each.AllocatedBytes = t_In.Var();
                    }
                    m_LastNs = std::max(m_LastNs, Each.EndNs());
                    (Kind == EventKind::GpuScope ? m_Out.Gpu : m_Out.Threads[Index]).Scopes.push_back(Each);
                }
                return t_In.Ok();
            }

            bool Network(Reader& t_In)
            {
                m_Out.HasNetwork = true;
                const uint64 Count = t_In.Var();
                int64 TimeNs = 0;
                for (uint64 i = 0; i < Count && t_In.Ok(); ++i)
                {
                    ProfileNetEvent Each;
                    Each.Kind = static_cast<ProfileNetKind>(t_In.Byte());
                    Each.Link = static_cast<uint32>(t_In.Var());
                    if (!AddStep(t_In, TimeNs))
                    {
                        return false;
                    }
                    Each.TimeNs = TimeNs;
                    Each.Name = static_cast<uint32>(std::min<uint64>(t_In.Var(), 0xFFFFFFFFu));
                    Each.Packet = t_In.Var();
                    Each.Size = static_cast<uint32>(t_In.Var());
                    Each.Extra = t_In.Var();
                    m_LastNs = std::max(m_LastNs, TimeNs);
                    if (Each.Kind <= ProfileNetKind::Ended)
                    {
                        m_Out.Network.push_back(Each);
                    }
                }
                return t_In.Ok();
            }

            ProfileCapture& m_Out;

        public:
            /** The latest time in the file, for a capture with no end. */
            int64 m_LastNs = 0;
        };

        /**
         * Put the scopes of a thread in start order, a parent before its children, and find the
         * parent of each and what is its own.
         *
         * A scope is recorded when it ends, so in the file it comes right after what is inside it, and the depths
         * give the exact tree. The times alone do not: a clock can give a scope and the next one the same time.
         */
        void LinkScopes(ProfileCapture::ThreadData& t_Thread)
        {
            using Scope = ProfileCapture::Scope;
            const std::vector<Scope> Ended = std::move(t_Thread.Scopes);
            std::vector<std::vector<uint32>> Children(Ended.size());
            // Scopes with no parent yet
            std::vector<uint32> Roots;
            for (uint32 i = 0; i < Ended.size(); ++i)
            {
                // The time is for a scope whose parent is not in the file (it was open when the capture
                // stopped, or it was dropped): a later scope is not its parent
                size_t First = Roots.size();
                while (First > 0 && Ended[Roots[First - 1]].Depth > Ended[i].Depth &&
                       Ended[Roots[First - 1]].StartNs >= Ended[i].StartNs)
                {
                    --First;
                }
                Children[i].assign(Roots.begin() + static_cast<std::ptrdiff_t>(First), Roots.end());
                Roots.resize(First);
                Roots.push_back(i);
            }
            std::ranges::stable_sort(Roots, {}, [&](const uint32 t_Root) { return Ended[t_Root].StartNs; });

            std::vector<Scope>& Scopes = t_Thread.Scopes;
            Scopes.clear();
            Scopes.reserve(Ended.size());
            // What to add next is at the back: the index in Ended, and the parent in Scopes
            std::vector<std::pair<uint32, uint32>> Next;
            for (const uint32 Root : Roots)
            {
                Next.emplace_back(Root, ProfileCapture::NoParent);
                while (!Next.empty())
                {
                    const auto [From, Parent] = Next.back();
                    Next.pop_back();
                    const uint32 Index = static_cast<uint32>(Scopes.size());
                    Scope Each = Ended[From];
                    Each.Parent = Parent;
                    Each.SelfNs = Each.DurationNs;
                    Each.SelfAllocations = Each.Allocations;
                    Each.SelfAllocatedBytes = Each.AllocatedBytes;
                    if (Parent != ProfileCapture::NoParent)
                    {
                        Scope& Around = Scopes[Parent];
                        Around.SelfNs -= Each.DurationNs;
                        Around.SelfAllocations -= std::min(Around.SelfAllocations, Each.Allocations);
                        Around.SelfAllocatedBytes -= std::min(Around.SelfAllocatedBytes, Each.AllocatedBytes);
                    }
                    Scopes.push_back(Each);
                    for (auto Child = Children[From].rbegin(); Child != Children[From].rend(); ++Child)
                    {
                        Next.emplace_back(*Child, Index);
                    }
                }
            }
        }
    } // namespace

    uint64 ProfileCapture::DroppedEvents() const
    {
        uint64 Dropped = 0;
        for (const ThreadData& Each : Threads)
        {
            Dropped += Each.Dropped;
        }
        return Dropped;
    }

    std::vector<const ProfileCapture::Scope*> ProfileCapture::Find(const StringView t_Name) const
    {
        std::vector<const Scope*> Found;
        const auto Name = std::ranges::find(Names, t_Name);
        if (Name == Names.end())
        {
            return Found;
        }
        const uint32 Id = static_cast<uint32>(Name - Names.begin());
        for (const ThreadData& Thread : Threads)
        {
            for (const Scope& Each : Thread.Scopes)
            {
                if (Each.Name == Id)
                {
                    Found.push_back(&Each);
                }
            }
        }
        std::ranges::stable_sort(Found, {}, [](const Scope* t_Scope) { return t_Scope->StartNs; });
        return Found;
    }

    bool ProfileCapture::Load(const StringView t_Path, ProfileCapture& t_Out, String& t_OutError)
    {
        std::ifstream File(PathFromUtf8(t_Path), std::ios::binary);
        if (!File)
        {
            t_OutError = "Cannot read " + String(t_Path);
            return false;
        }
        const String Bytes((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
        if (!Parse(Bytes, t_Out, t_OutError))
        {
            t_OutError = String(t_Path) + ": " + t_OutError;
            return false;
        }
        return true;
    }

    bool ProfileCapture::Parse(const StringView t_Bytes, ProfileCapture& t_Out, String& t_OutError)
    {
        t_Out = ProfileCapture{};
        t_OutError.clear();
        Reader In(t_Bytes);
        if (In.Bytes(sizeof(Magic)) != StringView(Magic, sizeof(Magic)))
        {
            t_OutError = "not a profile capture";
            return false;
        }
        t_Out.Version = In.Fixed32();
        if (!In.Ok() || t_Out.Version < CaptureFormat::MinVersion || t_Out.Version > CaptureFormat::Version)
        {
            t_OutError = "the capture has version " + std::to_string(t_Out.Version) +
                         ", and this build reads versions " + std::to_string(CaptureFormat::MinVersion) + " to " +
                         std::to_string(CaptureFormat::Version);
            return false;
        }

        t_Out.Gpu.Name = "GPU";
        Parser Blocks(t_Out);
        while (!In.AtEnd())
        {
            const BlockType Type = static_cast<BlockType>(In.Fixed32());
            const uint32 Size = In.Fixed32();
            const StringView Content = In.Bytes(Size);
            if (!In.Ok())
            {
                // The run ended while it wrote this block: keep what is before it
                break;
            }
            Reader Block(Content);
            if (!Blocks.Block(Type, Block))
            {
                t_OutError = "the capture is damaged";
                return false;
            }
        }
        if (!Blocks.NamesAreValid())
        {
            t_OutError = "the capture is damaged: an event has no name";
            return false;
        }
        if (!t_Out.Complete)
        {
            t_Out.DurationNs = Blocks.m_LastNs;
        }
        for (ThreadData& Thread : t_Out.Threads)
        {
            LinkScopes(Thread);
        }
        // A thread that the file does not describe (its index is of a thread of an earlier capture)
        std::erase_if(t_Out.Threads,
                      [](const ThreadData& t_Thread) { return t_Thread.Name.empty() && t_Thread.Scopes.empty(); });
        LinkScopes(t_Out.Gpu);
        std::ranges::stable_sort(t_Out.Samples, {}, &Sample::TimeNs);
        std::ranges::stable_sort(t_Out.Network, {}, &ProfileNetEvent::TimeNs);
        return true;
    }
} // namespace Fling

#endif // WITH_PROFILER
