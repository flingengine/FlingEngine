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
                    m_Out.RefusedNames = t_In.Var();
                    m_Out.Complete = true;
                    break;
                default:
                    return false;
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
                return std::ranges::all_of(m_Out.Samples, IsValid) && std::ranges::all_of(m_Out.Gpu.Scopes, IsValid) &&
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
                    TimeNs += t_In.SignedVar();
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

            ProfileCapture& m_Out;

        public:
            /** The latest time in the file, for a capture with no end. */
            int64 m_LastNs = 0;
        };

        /** Sort the scopes of a thread, find the parent of each, and what is its own. */
        void LinkScopes(ProfileCapture::ThreadData& t_Thread)
        {
            std::vector<ProfileCapture::Scope>& Scopes = t_Thread.Scopes;
            std::stable_sort(Scopes.begin(),
                             Scopes.end(),
                             [](const ProfileCapture::Scope& A, const ProfileCapture::Scope& B)
                             { return A.StartNs != B.StartNs ? A.StartNs < B.StartNs : A.Depth < B.Depth; });
            std::vector<uint32> Open;
            for (uint32 i = 0; i < Scopes.size(); ++i)
            {
                ProfileCapture::Scope& Each = Scopes[i];
                Each.SelfNs = Each.DurationNs;
                Each.SelfAllocations = Each.Allocations;
                Each.SelfAllocatedBytes = Each.AllocatedBytes;
                // The scope around a scope has a smaller depth and ends after it. The depth alone is not
                // enough: a parent that was still open when the capture stopped is not in the file
                while (!Open.empty() &&
                       (Scopes[Open.back()].Depth >= Each.Depth || Scopes[Open.back()].EndNs() < Each.EndNs()))
                {
                    Open.pop_back();
                }
                if (!Open.empty())
                {
                    ProfileCapture::Scope& Parent = Scopes[Open.back()];
                    Each.Parent = Open.back();
                    Parent.SelfNs -= Each.DurationNs;
                    Parent.SelfAllocations -= std::min(Parent.SelfAllocations, Each.Allocations);
                    Parent.SelfAllocatedBytes -= std::min(Parent.SelfAllocatedBytes, Each.AllocatedBytes);
                }
                Open.push_back(i);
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
        if (const uint32 FileVersion = In.Fixed32(); !In.Ok() || FileVersion != Version)
        {
            t_OutError = "the capture has version " + std::to_string(FileVersion) + ", and this build reads version " +
                         std::to_string(Version);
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
        return true;
    }
} // namespace Fling

#endif // WITH_PROFILER
