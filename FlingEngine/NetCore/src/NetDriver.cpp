#include "Logger.h"
#include "MathUtils.h"
#include "NetDriver.h"
#include "NetHost.h"
#include "NetProfile.h"
#include "Platform/OsRandom.h"
#include "PlatformTime.h"
#include "Profiler.h"
#include "Strings/Hash.h"
#include "Threading/Runnable.h"
#include "Threading/Thread.h"

#include <atomic>
#include <utility>

namespace Fling
{
    namespace
    {
        /** In front of the bits of each stream: its index, and how many bits there are. */
        constexpr uint32 StreamIndexBits = 8;
        constexpr uint32 BitCountBits = 14;
        static_assert(MaxPacketDataBytes * 8 < (1u << BitCountBits));

        /** So many packets of one connection can wait to be sent. */
        constexpr uint32 MaxSendBuffers = 256;

        constexpr std::size_t MaxCandidates = 8;

        /**
         * A stream that could write nothing for so long gets a packet of its own, also with no budget. Else the streams
         * before it could use up a small budget, and a reliable message would never leave. At most one in this time.
         */
        constexpr int64 MaxStarvedNs = 250'000'000;

        class NetThread final : public Runnable
        {
        public:
            explicit NetThread(NetHost& t_Host) : m_Host(t_Host) {}

            uint32 Run() override
            {
                while (!m_IsStopping.load(std::memory_order_acquire))
                {
                    m_Host.Pump();
                    m_Host.Wait();
                }
                return 0;
            }

            void Stop() override
            {
                m_IsStopping.store(true, std::memory_order_release);
                m_Host.Wake();
            }

        private:
            NetHost& m_Host;
            std::atomic<bool> m_IsStopping{false};
        };

        void AddNumber(String& t_Out, const uint64 t_Value)
        {
            for (uint32 Shift = 0; Shift < 64; Shift += 8)
            {
                t_Out.push_back(static_cast<char>(t_Value >> Shift & 0xFF));
            }
        }

        uint64 HashSchema(const NetDriverDesc& t_Desc)
        {
            String Text;
            AddNumber(Text, NetProtocolVersion);
            AddNumber(Text, t_Desc.Schema);
            for (const NetStreamDesc& Item : t_Desc.Streams)
            {
                AddNumber(Text, Item.Name.size());
                Text += Item.Name;
                AddNumber(Text, Item.Schema);
            }
            return HashText(Text);
        }
    } // namespace

    std::unique_ptr<NetDriver>
    NetDriver::Create(std::unique_ptr<NetTransport> t_Transport, NetDriverDesc t_Desc, String& t_OutError)
    {
        t_OutError = t_Desc.Settings.Check();
        if (t_Transport == nullptr)
        {
            t_OutError = "A NetDriver needs a transport";
        }
        else if (t_Desc.Streams.size() > MaxNetStreams)
        {
            t_OutError = "A NetDriver has too many streams";
        }
        else if (t_Desc.SessionFacts.size() > MaxSessionFactsBytes)
        {
            t_OutError = "SessionFacts is too large";
        }
        for (const NetStreamDesc& Item : t_Desc.Streams)
        {
            if (!Item.Create)
            {
                t_OutError = "The stream " + Item.Name + " has no Create";
            }
        }
        if (!t_OutError.empty())
        {
            return nullptr;
        }

        NetHostDesc Host;
        Host.Settings = t_Desc.Settings;
        Host.Schema = HashSchema(t_Desc);
        Host.AcceptsConnections = t_Desc.AcceptsConnections;
        Host.MaxConnections = t_Desc.MaxConnections;
        Host.MaxConnectionsPerAddress = t_Desc.MaxConnectionsPerAddress;
        Host.SessionFacts = t_Desc.SessionFacts;
        std::array<uint8, 32> Random{};
        if (!FillOsRandom(Random))
        {
            t_OutError = "The OS gives no random numbers for the keys of the handshake";
            return nullptr;
        }
        BitReader Keys(Random);
        Host.CookieKey = {Keys.Bits(64), Keys.Bits(64)};
        Host.IdKey = {Keys.Bits(64), Keys.Bits(64)};
        return std::unique_ptr<NetDriver>(
            new NetDriver(std::move(t_Desc), std::make_unique<NetHost>(std::move(t_Transport), std::move(Host))));
    }

    NetDriver::NetDriver(NetDriverDesc t_Desc, std::unique_ptr<NetHost> t_Host)
        : m_Desc(std::move(t_Desc)), m_Host(std::move(t_Host)), m_Scratch(MaxPacketDataBytes)
    {
        for (const NetStreamDesc& Item : m_Desc.Streams)
        {
            m_ProfileNames.push_back(NetProfile::NamesOf(Item.Name));
        }
    }

    NetDriver::~NetDriver()
    {
        if (m_Thread != nullptr)
        {
            m_Thread->Kill();
        }
        m_Host->CloseAll();
        while (!m_Connections.empty())
        {
            End(m_Connections.begin()->second, NetDisconnectReason::LocalRequest);
        }
    }

    bool NetDriver::Start()
    {
        if (m_Thread == nullptr)
        {
            ThreadDesc Desc;
            // A profile shows the two apart when one program has both
            Desc.Name = m_Desc.AcceptsConnections ? "Net Server" : "Net Client";
            m_Thread = Thread::Create(std::make_shared<NetThread>(*m_Host), Desc);
        }
        return m_Thread != nullptr;
    }

    void NetDriver::Pump()
    {
        if (m_Thread != nullptr)
        {
            F_LOG_ERROR("NetDriver::Pump was called, but the net thread runs");
            return;
        }
        m_Host->Pump();
    }

    std::shared_ptr<NetConnection>
    NetDriver::Add(const uint32 t_Handle, std::shared_ptr<NetPeerShared> t_Shared, const bool t_IsIncoming)
    {
        std::shared_ptr<NetConnection> New(new NetConnection());
        New->m_Driver = this;
        New->m_IsIncoming = t_IsIncoming;
        New->m_Handle = t_Handle;
        New->m_Shared = std::move(t_Shared);
        for (const NetStreamDesc& Item : m_Desc.Streams)
        {
            NetConnection::StreamSlot& Slot = New->m_Streams.emplace_back();
            Slot.Stream = Item.Create(t_IsIncoming);
            Slot.Budget = Item.Budget;
        }
        m_Connections.emplace(t_Handle, New);
        return New;
    }

    std::shared_ptr<NetConnection> NetDriver::Connect(const NetEndpoint& t_Server)
    {
        std::shared_ptr<NetConnection> New = Add(m_Host->NextHandle(), std::make_shared<NetPeerShared>(), false);
        New->m_Remote = t_Server;
        SetStatus(New, NetConnectionStatus::Connecting);
        NetCommand Command;
        Command.What = NetCommand::Kind::Connect;
        Command.Handle = New->m_Handle;
        Command.Shared = New->m_Shared;
        Command.Endpoints.push_back(t_Server);
        m_Host->Push(std::move(Command));
        m_Host->Wake();
        return New;
    }

    std::shared_ptr<NetConnection> NetDriver::Connect(const StringView t_Host, const uint16 t_Port)
    {
        if (m_Resolver == nullptr)
        {
            m_Resolver = m_Desc.LookupHost ? std::make_unique<HostResolver>(m_Desc.LookupHost)
                                           : std::make_unique<HostResolver>();
        }
        std::shared_ptr<NetConnection> New = Add(m_Host->NextHandle(), std::make_shared<NetPeerShared>(), false);
        New->m_Remote.Port = t_Port;
        New->m_Lookup = m_Resolver->Resolve(t_Host, t_Port);
        SetStatus(New, NetConnectionStatus::Resolving);
        return New;
    }

    void NetDriver::Disconnect(NetConnection& t_Connection, const NetDisconnectReason t_Reason, const StringView t_Text)
    {
        if (t_Connection.m_IsEnding)
        {
            return;
        }
        t_Connection.m_IsEnding = true;
        if (t_Connection.m_Status == NetConnectionStatus::Resolving)
        {
            // The net thread does not know it yet. TakeLookups ends it
            return;
        }
        NetCommand Command;
        Command.What = NetCommand::Kind::Disconnect;
        Command.Handle = t_Connection.m_Handle;
        Command.Reason = t_Reason;
        Command.Text = String(t_Text);
        m_Host->Push(std::move(Command));
        m_Host->Wake();
    }

    void NetDriver::SetStatus(const std::shared_ptr<NetConnection>& t_Connection,
                              const NetConnectionStatus t_Status,
                              const NetDisconnectReason t_Reason)
    {
        t_Connection->m_Status = t_Status;
        t_Connection->m_Reason = t_Reason;
        m_Events.push_back({t_Connection, t_Status, t_Reason});
    }

    void NetDriver::End(const std::shared_ptr<NetConnection>& t_Connection, const NetDisconnectReason t_Reason)
    {
        // A copy, because the argument can be the one in the map
        const std::shared_ptr<NetConnection> Ended = t_Connection;
        m_Connections.erase(Ended->m_Handle);
        Ended->m_Driver = nullptr;
        Ended->m_IsEnding = true;
        SetStatus(Ended, NetConnectionStatus::Disconnected, t_Reason);
        Ended->LoseAll();
    }

    void NetDriver::TakeLookups()
    {
        if (m_Resolver == nullptr)
        {
            return;
        }
        std::vector<std::shared_ptr<NetConnection>> Waiting;
        for (const auto& [Handle, Item] : m_Connections)
        {
            if (Item->m_Status == NetConnectionStatus::Resolving)
            {
                Waiting.push_back(Item);
            }
        }
        for (const std::shared_ptr<NetConnection>& Item : Waiting)
        {
            if (Item->m_IsEnding)
            {
                m_Resolver->Cancel(Item->m_Lookup);
                End(Item, NetDisconnectReason::LocalRequest);
            }
        }
        HostResult Result;
        while (m_Resolver->Poll(Result))
        {
            for (const std::shared_ptr<NetConnection>& Item : Waiting)
            {
                if (Item->m_Lookup != Result.Request || Item->m_Status != NetConnectionStatus::Resolving)
                {
                    continue;
                }
                if (Result.Endpoints.empty())
                {
                    F_LOG_WARN("Cannot connect: {}", Result.Error);
                    End(Item, NetDisconnectReason::HostNotFound);
                    continue;
                }
                Result.Endpoints.resize(Math::Min(Result.Endpoints.size(), MaxCandidates));
                Item->m_Remote = Result.Endpoints.front();
                SetStatus(Item, NetConnectionStatus::Connecting);
                NetCommand Command;
                Command.What = NetCommand::Kind::Connect;
                Command.Handle = Item->m_Handle;
                Command.Shared = Item->m_Shared;
                Command.Endpoints = std::move(Result.Endpoints);
                m_Host->Push(std::move(Command));
                m_Host->Wake();
            }
        }
    }

    void NetDriver::Receive()
    {
        FLING_PROFILE_SCOPE("NetDriver.Receive");
        m_Host->OnGameSeen(PlatformTime::NowNanoseconds());
        TakeLookups();

        m_Host->Notices().Drain(
            [this](NetNotice& t_Notice)
            {
                if (t_Notice.What == NetNotice::Kind::Accepted)
                {
                    const std::shared_ptr<NetConnection> New = Add(t_Notice.Handle, std::move(t_Notice.Shared), true);
                    New->m_Remote = t_Notice.Remote;
                    SetStatus(New, NetConnectionStatus::Connected);
                    return;
                }
                const auto Found = m_Connections.find(t_Notice.Handle);
                if (Found == m_Connections.end())
                {
                    return;
                }
                const std::shared_ptr<NetConnection> Item = Found->second;
                switch (t_Notice.What)
                {
                case NetNotice::Kind::Status:
                    if (t_Notice.Status == NetConnectionStatus::Disconnected)
                    {
                        Item->m_ReasonText = std::move(t_Notice.Text);
                        End(Item, t_Notice.Reason);
                        break;
                    }
                    Item->m_Remote = t_Notice.Remote;
                    if (!t_Notice.Facts.empty())
                    {
                        Item->m_SessionFacts = std::move(t_Notice.Facts);
                    }
                    SetStatus(Item, t_Notice.Status);
                    break;
                case NetNotice::Kind::Moved:
                    Item->m_Remote = t_Notice.Remote;
                    break;
                case NetNotice::Kind::Packet:
                {
                    if (!Item->m_IsEnding)
                    {
                        ReadPacket(
                            *Item,
                            std::span(t_Notice.Buffer->Bytes).first(t_Notice.Buffer->Size).subspan(PacketHeaderBytes),
                            t_Notice.Number);
                    }
                    NetCommand Command;
                    Command.What = NetCommand::Kind::Return;
                    Command.Handle = t_Notice.Handle;
                    Command.Buffer = std::move(t_Notice.Buffer);
                    m_Host->Push(std::move(Command));
                    break;
                }
                case NetNotice::Kind::Delivered:
                    Item->ReportPacket(t_Notice.Number, true);
                    break;
                case NetNotice::Kind::Lost:
                    Item->ReportPacket(t_Notice.Number, false);
                    break;
                default:
                    Item->m_FreeBuffers.push_back(std::move(t_Notice.Buffer));
                    break;
                }
            });

        uint64 SentBytes = 0;
        uint64 ReceivedBytes = 0;
        for (const auto& [Handle, Item] : m_Connections)
        {
            Item->m_IsRemoteGameAlive = Item->m_Shared->IsRemoteGameAlive.load(std::memory_order_relaxed);
            {
                ScopedLock Lock(Item->m_Shared->Lock);
                Item->m_Stats = Item->m_Shared->Stats;
            }
            SentBytes += Item->m_Stats.SentBytesPerSecond;
            ReceivedBytes += Item->m_Stats.ReceivedBytesPerSecond;
        }
        FLING_PROFILE_COUNTER("Net.Connections", m_Connections.size());
        FLING_PROFILE_COUNTER("Net.SentBytesPerSecond", SentBytes);
        FLING_PROFILE_COUNTER("Net.ReceivedBytesPerSecond", ReceivedBytes);
    }

    void
    NetDriver::ReadPacket(NetConnection& t_Connection, const std::span<const uint8> t_Data, const uint64 t_Sequence)
    {
        BitReader In(t_Data);
        // The bits that fill up the last byte are fewer than an index
        int64 LastIndex = -1;
        while (In.BitsLeft() >= StreamIndexBits && !t_Connection.m_IsEnding)
        {
            const std::size_t Index = In.Bits(StreamIndexBits);
            const std::size_t BitCount = In.Bits(BitCountBits);
            BitReader Section = In.Section(BitCount);
            bool IsGood = !In.HasFailed() && BitCount > 0 && static_cast<int64>(Index) > LastIndex &&
                          Index < t_Connection.m_Streams.size();
            if (IsGood)
            {
                NetConnection::StreamSlot& Slot = t_Connection.m_Streams[Index];
                Slot.Stats.ReceivedBits += BitCount;
                NetProfile::OnStreamRead(
                    t_Connection.m_Shared->ProfileLink, m_ProfileNames[Index], t_Sequence, BitCount);
                FLING_PROFILE_SCOPE_ID(NetProfile::ScopeId(m_ProfileNames[Index].ReadScope), 0);
                IsGood = Slot.Stream->Read(Section, t_Sequence) && !Section.HasFailed() && Section.BitsLeft() == 0;
            }
            if (!IsGood)
            {
                F_LOG_WARN("Bad data from {}, stream {}", t_Connection.Remote().ToString(), Index);
                Disconnect(t_Connection, NetDisconnectReason::BadData, {});
                return;
            }
            LastIndex = static_cast<int64>(Index);
        }
    }

    bool NetDriver::PollEvent(NetEvent& t_Out)
    {
        if (m_Events.empty())
        {
            return false;
        }
        t_Out = std::move(m_Events.front());
        m_Events.erase(m_Events.begin());
        return true;
    }

    void NetDriver::Send()
    {
        FLING_PROFILE_SCOPE("NetDriver.Send");
        const int64 Now = PlatformTime::NowNanoseconds();
        m_StepNs = Now - m_LastSendNs;
        m_LastSendNs = Now;
        for (const auto& [Handle, Item] : m_Connections)
        {
            if (Item->IsOpen() && !Item->m_IsEnding)
            {
                SendTo(*Item, Now);
            }
        }
        m_Host->Wake();
    }

    void NetDriver::SendTo(NetConnection& t_Connection, const int64 t_NowNs)
    {
        NetPeerShared& Shared = *t_Connection.m_Shared;
        const bool IsBlocked = Shared.IsBlocked.load(std::memory_order_relaxed);
        for (NetConnection::StreamSlot& Slot : t_Connection.m_Streams)
        {
            Slot.WantsMore = true;
        }

        for (bool IsFirst = true;; IsFirst = false)
        {
            const int64 Credit = Shared.CreditBytes.load(std::memory_order_relaxed);
            const bool HasBudget = Credit > 0 && !IsBlocked;
            const bool HasSpare = HasBudget && Credit > Shared.ReserveBytes.load(std::memory_order_relaxed);
            if (!HasBudget && !IsFirst)
            {
                break;
            }
            uint64 MayWrite = 0;
            for (std::size_t Index = 0; Index < t_Connection.m_Streams.size(); ++Index)
            {
                const NetStreamBudget Budget = t_Connection.m_Streams[Index].Budget;
                const bool IsAllowed =
                    Budget == NetStreamBudget::Always || (Budget == NetStreamBudget::Normal ? HasBudget : HasSpare);
                MayWrite |= uint64{IsAllowed} << Index;
            }
            if (!FillPacket(t_Connection, MayWrite, t_NowNs))
            {
                break;
            }
        }

        // The one that waited longest, so that each of them gets its turn. When nothing comes through, a turn is no use
        while (!IsBlocked && !t_Connection.m_IsEnding && t_NowNs - t_Connection.m_LastTurnNs >= MaxStarvedNs)
        {
            std::size_t Longest = t_Connection.m_Streams.size();
            int64 Since = t_NowNs - MaxStarvedNs;
            for (std::size_t Index = 0; Index < t_Connection.m_Streams.size(); ++Index)
            {
                const NetConnection::StreamSlot& Slot = t_Connection.m_Streams[Index];
                if (Slot.WantsMore && Slot.LastServedNs <= Since)
                {
                    Longest = Index;
                    Since = Slot.LastServedNs - 1;
                }
            }
            if (Longest == t_Connection.m_Streams.size())
            {
                return;
            }
            if (FillPacket(t_Connection, uint64{1} << Longest, t_NowNs))
            {
                t_Connection.m_LastTurnNs = t_NowNs;
            }
            // Also when it had nothing to write. Then the next one is asked
            t_Connection.m_Streams[Longest].LastServedNs = t_NowNs;
        }
    }

    bool NetDriver::FillPacket(NetConnection& t_Connection, const uint64 t_MayWrite, const int64 t_NowNs)
    {
        std::unique_ptr<NetPacketBuffer> Buffer;
        if (!t_Connection.m_FreeBuffers.empty())
        {
            Buffer = std::move(t_Connection.m_FreeBuffers.back());
            t_Connection.m_FreeBuffers.pop_back();
        }
        else if (t_Connection.m_BufferCount < MaxSendBuffers)
        {
            Buffer = std::make_unique<NetPacketBuffer>();
            ++t_Connection.m_BufferCount;
        }
        else
        {
            return false;
        }

        NetWriteInfo Info;
        Info.Packet = ++t_Connection.m_LastPacket;
        Info.NowNs = t_NowNs;
        Info.StepNs = m_StepNs;
        Info.PingNs = static_cast<int64>(static_cast<double>(t_Connection.m_Stats.PingMs) * 1'000'000.0);
        Info.HeartbeatNs = static_cast<int64>(m_Desc.Settings.HeartbeatMs) * 1'000'000;
        Info.TimeoutNs = static_cast<int64>(m_Desc.Settings.TimeoutMs) * 1'000'000;
        NetConnection::FilledPacket Filled{Info.Packet, 0};
        BitWriter Out(std::span(Buffer->Bytes).subspan(PacketHeaderBytes, MaxPacketDataBytes));
        for (std::size_t Index = 0; Index < t_Connection.m_Streams.size(); ++Index)
        {
            NetConnection::StreamSlot& Slot = t_Connection.m_Streams[Index];
            const bool MayWrite = (t_MayWrite >> Index & 1) != 0;
            if (!Slot.WantsMore || !MayWrite || Out.BitsLeft() < StreamIndexBits + BitCountBits + 8)
            {
                continue;
            }
            // Into memory of its own, so a stream cannot touch the part of another
            const std::size_t Space = (Out.BitsLeft() - StreamIndexBits - BitCountBits) / 8;
            BitWriter Part(std::span<uint8>(m_Scratch).first(Space));
            const uint64 ResentBefore = Slot.Stream->ResentBits();
            StreamWriteResult Result = StreamWriteResult::NoData;
            {
                FLING_PROFILE_SCOPE_ID(NetProfile::ScopeId(m_ProfileNames[Index].WriteScope), 0);
                Result = Slot.Stream->Write(Part, Info);
            }
            Slot.WantsMore = Result == StreamWriteResult::HasMore;
            if (!Slot.WantsMore || Part.BitCount() > 0)
            {
                Slot.LastServedNs = t_NowNs;
            }
            if (Part.HasOverflowed())
            {
                F_LOG_ERROR("The stream {} wrote more than fits into a packet", m_Desc.Streams[Index].Name);
                Slot.Stream->OnLost(Info.Packet);
            }
            else if (Part.BitCount() > 0)
            {
                Out.Bits(Index, StreamIndexBits);
                Out.Bits(Part.BitCount(), BitCountBits);
                Out.Append(Part);
                const uint64 ResentBits = Slot.Stream->ResentBits() - ResentBefore;
                Slot.Stats.SentBits += Part.BitCount();
                Slot.Stats.ResentBits += ResentBits;
                NetProfile::OnStreamWritten(t_Connection.m_Shared->ProfileLink,
                                            m_ProfileNames[Index],
                                            Info.Packet,
                                            Part.BitCount(),
                                            ResentBits);
                Filled.Streams |= uint64{1} << Index;
            }
            if (Result == StreamWriteResult::Failed)
            {
                Disconnect(t_Connection, NetDisconnectReason::TimedOut, m_Desc.Streams[Index].Name);
            }
        }
        if (Filled.Streams != 0)
        {
            t_Connection.m_Filled.push_back(Filled);
        }
        if (Filled.Streams == 0 || t_Connection.m_IsEnding)
        {
            // What it has is reported as lost when the connection ends
            t_Connection.m_FreeBuffers.push_back(std::move(Buffer));
            return false;
        }

        Buffer->Size = PacketHeaderBytes + static_cast<uint32>(Out.Written().size());
        t_Connection.m_Shared->CreditBytes.fetch_sub(Buffer->Size + NetSendBudget::HeaderBytes,
                                                     std::memory_order_relaxed);
        NetCommand Command;
        Command.What = NetCommand::Kind::Send;
        Command.Handle = t_Connection.m_Handle;
        Command.Packet = Info.Packet;
        Command.Buffer = std::move(Buffer);
        m_Host->Push(std::move(Command));
        return true;
    }

    std::vector<std::shared_ptr<NetConnection>> NetDriver::Connections() const
    {
        std::vector<std::shared_ptr<NetConnection>> Result;
        for (const auto& [Handle, Item] : m_Connections)
        {
            Result.push_back(Item);
        }
        return Result;
    }

    NetEndpoint NetDriver::LocalEndpoint() const
    {
        return m_Host->LocalEndpoint();
    }
} // namespace Fling
