#include "Logger.h"
#include "MathUtils.h"
#include "NetHost.h"
#include "NetSerializer.h"
#include "PlatformTime.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace Fling
{
    namespace
    {
        constexpr int64 NsPerMs = 1'000'000;
        constexpr int64 NsPerSecond = 1'000'000'000;

        /** The start of a ConnectRequest, so that a stray packet of another program is not one. */
        constexpr uint32 RequestMagic = 0x474E4C46;

        constexpr uint32 CookieLifeMs = 10'000;

        /** A client whose cookie gets no answer for this long asks for a new one. */
        constexpr int64 CookieRetryNs = 3 * NsPerSecond;

        /** The new connections of one network: 20 per second, and 40 at once. */
        constexpr int64 ConnectStepNs = NsPerSecond / 20;
        constexpr int64 ConnectBurstNs = 40 * ConnectStepNs;

        constexpr uint32 FarewellCount = 3;

        /**
         * For a client that asks again after its connection has ended. Less than FarewellCount, so that a false sender
         * never gets more bytes than it sent. Not 1: with the Accepted that goes before it, the client stops asking.
         */
        constexpr uint32 RepeatedFarewellCount = 2;
        constexpr int64 FarewellStepNs = 50 * NsPerMs;

        /** The tick thread is taken for alive for this long. */
        constexpr int64 GameAliveNs = 2 * NsPerSecond;

        constexpr int64 BlockedNs = NsPerSecond;

        constexpr int64 ChallengeStepNs = 100 * NsPerMs;

        /** The time between two samples of the state of a connection, for the profiler. */
        constexpr int64 ProfileStepNs = 100 * NsPerMs;

        constexpr std::size_t ReceiveBatch = 32;
        /** So that a flood cannot keep the net thread from sending. */
        constexpr std::size_t MaxBatchesPerPump = 64;

        constexpr int64 MaxWaitNs = 10 * NsPerMs;

        constexpr uint32 HeartbeatBytes = PacketHeaderBytes + 1;

        uint32 Milliseconds(const int64 t_Ns)
        {
            return static_cast<uint32>(t_Ns / NsPerMs);
        }

        float ToMs(const int64 t_Ns)
        {
            return static_cast<float>(static_cast<double>(t_Ns) / static_cast<double>(NsPerMs));
        }

        /** One site usually has a /56 of IPv6, and can use each address in it. */
        constexpr std::size_t SiteBytesV6 = 7;

        /** IPv4: the same address. IPv6: the same site. */
        bool IsSameSite(const IpAddress& t_A, const IpAddress& t_B)
        {
            return t_A.IsV4() || t_B.IsV4()
                       ? t_A == t_B
                       : std::equal(t_A.Bytes.begin(), t_A.Bytes.begin() + SiteBytesV6, t_B.Bytes.begin());
        }

        /** What the other side sees. */
        NetDisconnectReason ReasonForRemote(const NetDisconnectReason t_Reason)
        {
            switch (t_Reason)
            {
            case NetDisconnectReason::TimedOut:
            case NetDisconnectReason::Kicked:
            case NetDisconnectReason::BadData:
                return t_Reason;
            default:
                return NetDisconnectReason::RemoteRequest;
            }
        }

        /** At most t_Max bytes, with no cut character. Empty when it is not UTF-8. */
        StringView CutText(StringView t_Text, const std::size_t t_Max)
        {
            if (!NetDetail::IsValidUtf8(t_Text))
            {
                return {};
            }
            if (t_Text.size() <= t_Max)
            {
                return t_Text;
            }
            std::size_t Size = t_Max;
            while (Size > 0 && (static_cast<uint8>(t_Text[Size]) & 0xC0) == 0x80)
            {
                --Size;
            }
            return t_Text.substr(0, Size);
        }
    } // namespace

    NetHost::NetHost(std::unique_ptr<NetTransport> t_Transport, NetHostDesc t_Desc)
        : m_Transport(std::move(t_Transport)),
          m_Desc(std::move(t_Desc)),
          m_LocalEndpoint(m_Transport->LocalEndpoint()),
          m_StartNs(PlatformTime::NowNanoseconds()),
          m_ReceiveMemory(ReceiveBatch * MaxPacketBytes),
          m_GameSeenNs(m_StartNs)
    {
    }

    void NetHost::Pump()
    {
        FLING_PROFILE_SCOPE("NetHost.Pump");
        const int64 CommandNs = PlatformTime::NowNanoseconds();
        m_Commands.Drain([this, CommandNs](NetCommand& t_Command) { TakeCommand(t_Command, CommandNs); });
        // Before the timers, so that after a stop of this thread the packets that wait count first
        ReceiveAll();

        const int64 Now = PlatformTime::NowNanoseconds();
        for (auto& [Handle, Item] : m_Peers)
        {
            UpdatePeer(*Item, Now);
        }
        std::erase_if(m_Peers, [](const auto& t_Item) { return t_Item.second->Now == Phase::Ended; });
        std::erase_if(m_ClosedNonces, [Now](const ClosedNonce& t_Item) { return t_Item.UntilNs <= Now; });
        UpdateFarewells(Now);
    }

    void NetHost::Wait()
    {
        const int64 Now = PlatformTime::NowNanoseconds();
        const int64 Next = NextWakeNs(Now);
        if (Next > Now)
        {
            m_Transport->Wait(std::chrono::nanoseconds(Next - Now));
        }
    }

    int64 NetHost::NextWakeNs(const int64 t_NowNs) const
    {
        // Not longer, because the credit of the tick thread grows here
        int64 Next = t_NowNs + MaxWaitNs;
        for (const auto& [Handle, Item] : m_Peers)
        {
            Next = Math::Min(Next,
                             Item->Now == Phase::Open ? Item->LastSentNs + m_Desc.Settings.HeartbeatMs * NsPerMs
                                                      : Item->NextTryNs);
        }
        // Never 0: a full buffer of the OS would else make this thread spin
        return Math::Max(Next, t_NowNs + NsPerMs / 2);
    }

    void NetHost::CloseAll()
    {
        const int64 Now = PlatformTime::NowNanoseconds();
        // A packet or a disconnect from just before the end
        m_Commands.Drain([this, Now](NetCommand& t_Command) { TakeCommand(t_Command, Now); });
        for (auto& [Handle, Item] : m_Peers)
        {
            if (Item->Now == Phase::Open)
            {
                SendQueued(*Item, Now);
            }
            if (Item->Now != Phase::Ended)
            {
                Close(*Item, NetDisconnectReason::LocalRequest, {}, true, Now);
            }
        }
        m_Peers.clear();
        m_ByNonce.clear();
        for (const Farewell& Item : m_Farewells)
        {
            for (uint32 Count = 0; Count < Item.Left; ++Count)
            {
                SendRaw(Item.Remote, Item.Local, Item.Bytes);
            }
        }
        m_Farewells.clear();
    }

    void NetHost::TakeCommand(NetCommand& t_Command, const int64 t_NowNs)
    {
        if (t_Command.What == NetCommand::Kind::Connect)
        {
            auto New = std::make_unique<Peer>(m_Desc.Settings, t_NowNs);
            New->Handle = t_Command.Handle;
            New->Shared = std::move(t_Command.Shared);
            New->Candidates = std::move(t_Command.Endpoints);
            New->Remote = New->Candidates.front();
            New->Nonce = NextSecret();
            New->StartNs = t_NowNs;
            New->NextTryNs = t_NowNs;
            // An older try to the same server ends now. The answers of two tries would cross, and the server could end
            // the one that this side keeps. This one can be the older one, when the lookup of its host name took long
            for (auto& [Handle, Item] : m_Peers)
            {
                const bool IsTry = Item->Now == Phase::Requesting || Item->Now == Phase::Responding;
                const bool IsOpen = Item->Now == Phase::Open && !Item->IsIncoming;
                if (IsTry && Handle < New->Handle &&
                    std::ranges::find_first_of(Item->Candidates, New->Candidates) != Item->Candidates.end())
                {
                    Close(*Item, NetDisconnectReason::LocalRequest, {}, false, t_NowNs);
                }
                else if ((IsTry || IsOpen) && Handle > New->Handle &&
                         std::ranges::find(New->Candidates, Item->Remote) != New->Candidates.end())
                {
                    Close(*New, NetDisconnectReason::LocalRequest, {}, false, t_NowNs);
                    return;
                }
            }
            m_ByNonce.emplace(std::pair(false, New->Nonce), New.get());
            m_Peers.emplace(t_Command.Handle, std::move(New));
            return;
        }

        Peer* Found = FindByHandle(t_Command.Handle);
        if (Found == nullptr)
        {
            // It ended, and the tick thread does not know it yet
            return;
        }
        switch (t_Command.What)
        {
        case NetCommand::Kind::Disconnect:
            if (Found->Now == Phase::Open)
            {
                // What the game sent just before, such as the result of a match
                SendQueued(*Found, t_NowNs);
            }
            Close(*Found, t_Command.Reason, t_Command.Text, true, t_NowNs);
            break;
        case NetCommand::Kind::Send:
            Found->Outgoing.push_back({t_Command.Packet, std::move(t_Command.Buffer)});
            break;
        default:
            Found->FreeBuffers.push_back(std::move(t_Command.Buffer));
            break;
        }
    }

    void NetHost::ReceiveAll()
    {
        std::array<Datagram, ReceiveBatch> Batch;
        for (std::size_t Count = 0; Count < MaxBatchesPerPump; ++Count)
        {
            for (std::size_t Index = 0; Index < ReceiveBatch; ++Index)
            {
                Batch[Index].Bytes = std::span(m_ReceiveMemory).subspan(Index * MaxPacketBytes, MaxPacketBytes);
            }
            SocketResult Result = SocketResult::Ok;
            uint32 Received = 0;
            {
                FLING_PROFILE_SCOPE_ID(NetProfile::SocketReceiveScope(), 0);
                Received = m_Transport->Receive(Batch, Result);
            }
            const int64 Now = PlatformTime::NowNanoseconds();
            for (const Datagram& Item : std::span(Batch).first(Received))
            {
                m_ArrivedAt = Item.Local;
                m_Arrival = NetProfile::OnDatagram();
                OnDatagram(Item.Remote, Item.Bytes, Now);
                NetProfile::OnReceived(
                    m_Arrival, static_cast<NetPacketType>(Item.Bytes.empty() ? 0 : Item.Bytes[0]), Item.Bytes.size());
            }
            if (Received < ReceiveBatch)
            {
                // That was all. What comes now ends the next Wait, and the next Pump reads it
                return;
            }
        }
    }

    void NetHost::OnDatagram(const NetEndpoint& t_From, const std::span<const uint8> t_Bytes, const int64 t_NowNs)
    {
        if (t_Bytes.empty())
        {
            m_Arrival.RefusedFor = "Malformed";
            return;
        }
        switch (static_cast<NetPacketType>(t_Bytes[0]))
        {
        case NetPacketType::ConnectRequest:
            OnConnectRequest(t_From, t_Bytes, t_NowNs);
            break;
        case NetPacketType::Challenge:
            OnChallenge(t_From, t_Bytes, t_NowNs);
            break;
        case NetPacketType::ChallengeResponse:
            OnChallengeResponse(t_From, t_Bytes, t_NowNs);
            break;
        case NetPacketType::Accepted:
            OnAccepted(t_From, t_Bytes, t_NowNs);
            break;
        case NetPacketType::Denied:
            OnDenied(t_From, t_Bytes, t_NowNs);
            break;
        default:
            OnConnectionPacket(t_From, t_Bytes, t_NowNs);
            break;
        }
    }

    // The handshake, server

    bool NetHost::AllowConnection(const IpAddress& t_Address, const int64 t_NowNs)
    {
        // A /24 of IPv4. Two networks can share a place: then they share the rate
        const std::size_t PrefixBytes = t_Address.IsV4() ? 15 : SiteBytesV6;
        const uint64 Hash = SipHash(m_Desc.CookieKey, std::span(t_Address.Bytes).first(PrefixBytes));
        int64& Next = m_ConnectTimes[Hash % m_ConnectTimes.size()];
        const int64 Time = Math::Max(Next, t_NowNs);
        if (Time - t_NowNs >= ConnectBurstNs)
        {
            return false;
        }
        Next = Time + ConnectStepNs;
        return true;
    }

    uint32 NetHost::CookieClock(const int64 t_NowNs) const
    {
        return Milliseconds(t_NowNs - m_StartNs);
    }

    uint64 NetHost::MakeCookie(const NetEndpoint& t_Endpoint, const uint64 t_Nonce, const uint32 t_Time) const
    {
        std::array<uint8, 30> Bytes{};
        BitWriter Out(Bytes);
        Out.Bytes(t_Endpoint.Address.Bytes);
        Out.Bits(t_Endpoint.Port, 16);
        Out.Bits(t_Nonce, 64);
        Out.Bits(t_Time, 32);
        return SipHash(m_Desc.CookieKey, Bytes);
    }

    void NetHost::OnConnectRequest(const NetEndpoint& t_From, const std::span<const uint8> t_Bytes, const int64 t_NowNs)
    {
        // A request has the full size, so an answer to a false address is always smaller than what it cost to send.
        // There is no limit to the rate here: false requests could use it up, and lock a real player out
        if (!m_Desc.AcceptsConnections || t_Bytes.size() != MaxPacketBytes)
        {
            m_Arrival.RefusedFor = m_Desc.AcceptsConnections ? "Malformed" : "NotAServer";
            return;
        }
        BitReader In(t_Bytes.subspan(1));
        const uint64 Magic = In.Bits(32);
        const uint64 Version = In.Bits(32);
        const uint64 Nonce = In.Bits(64);
        const uint64 Schema = In.Bits(64);
        if (Magic != RequestMagic)
        {
            m_Arrival.RefusedFor = "Malformed";
            return;
        }
        if (Version != NetProtocolVersion || Schema != m_Desc.Schema)
        {
            m_Arrival.RefusedFor = "VersionMismatch";
            SendDenied(t_From, Nonce, NetDisconnectReason::VersionMismatch);
            return;
        }
        if (Peer* Own = FindByNonce(false, Nonce); Own != nullptr)
        {
            m_Arrival.RefusedFor = "FromItself";
            F_LOG_ERROR("A NetDriver cannot connect to itself. Use one for the server and one for the client");
            Close(*Own, NetDisconnectReason::NoAnswer, {}, false, t_NowNs);
            return;
        }
        SendChallenge(t_From, Nonce, t_NowNs);
    }

    void NetHost::SendChallenge(const NetEndpoint& t_To, const uint64 t_Nonce, const int64 t_NowNs)
    {
        // Smaller than a heartbeat, which also makes one when it comes from a new address
        std::array<uint8, 21> Bytes{};
        static_assert(sizeof(Bytes) < HeartbeatBytes);
        const uint32 Time = CookieClock(t_NowNs);
        BitWriter Out(Bytes);
        Out.Bits(static_cast<uint8>(NetPacketType::Challenge), 8);
        Out.Bits(t_Nonce, 64);
        Out.Bits(Time, 32);
        Out.Bits(MakeCookie(t_To, t_Nonce, Time), 64);
        SendRaw(t_To, m_ArrivedAt, Out.Written());
    }

    void NetHost::SendDenied(const NetEndpoint& t_To, const uint64 t_Nonce, const NetDisconnectReason t_Reason)
    {
        std::array<uint8, 10> Bytes{};
        BitWriter Out(Bytes);
        Out.Bits(static_cast<uint8>(NetPacketType::Denied), 8);
        Out.Bits(t_Nonce, 64);
        Out.Bits(static_cast<uint8>(t_Reason), 8);
        SendRaw(t_To, m_ArrivedAt, Out.Written());
    }

    void NetHost::SendAccepted(const NetEndpoint& t_To, const uint64 t_Nonce, const uint64 t_ConnectionId)
    {
        std::array<uint8, MaxPacketBytes> Bytes{};
        BitWriter Out(Bytes);
        Out.Bits(static_cast<uint8>(NetPacketType::Accepted), 8);
        Out.Bits(t_Nonce, 64);
        Out.Bits(t_ConnectionId, 64);
        Out.Bits(m_Desc.SessionFacts.size(), 16);
        Out.Bytes(m_Desc.SessionFacts);
        SendRaw(t_To, m_ArrivedAt, Out.Written());
    }

    void
    NetHost::OnChallengeResponse(const NetEndpoint& t_From, const std::span<const uint8> t_Bytes, const int64 t_NowNs)
    {
        if (!m_Desc.AcceptsConnections || t_Bytes.size() != MaxPacketBytes)
        {
            m_Arrival.RefusedFor = m_Desc.AcceptsConnections ? "Malformed" : "NotAServer";
            return;
        }
        BitReader In(t_Bytes.subspan(1));
        const uint64 Nonce = In.Bits(64);
        const uint32 Time = static_cast<uint32>(In.Bits(32));
        const uint64 Cookie = In.Bits(64);
        if (CookieClock(t_NowNs) - Time >= CookieLifeMs || Cookie != MakeCookie(t_From, Nonce, Time))
        {
            m_Arrival.RefusedFor = "BadCookie";
            return;
        }

        // The cookie is younger than 10 s, so its full time is known, also when the 32 bits have gone round
        const int64 AnswerMs = (t_NowNs - m_StartNs) / NsPerMs - (CookieClock(t_NowNs) - Time);
        if (Peer* Known = FindByNonce(true, Nonce); Known != nullptr)
        {
            if (AnswerMs < Known->AnswerMs)
            {
                m_Arrival.RefusedFor = "LateHandshake";
                return;
            }
            Known->AnswerMs = AnswerMs;
            // The Accepted was lost, or the client has a new address
            if (Known->Remote != t_From)
            {
                if (t_NowNs < Known->NextMoveNs)
                {
                    m_Arrival.RefusedFor = "TooManyAttempts";
                    return;
                }
                Known->NextMoveNs = t_NowNs + ChallengeStepNs;
                if (!IsSameSite(Known->Remote.Address, t_From.Address) &&
                    CountFrom(t_From.Address) >= m_Desc.MaxConnectionsPerAddress)
                {
                    m_Arrival.RefusedFor = "TooManyConnections";
                    return;
                }
                Known->Remote = t_From;
                NetNotice Notice;
                Notice.What = NetNotice::Kind::Moved;
                Notice.Handle = Known->Handle;
                Notice.Remote = t_From;
                m_Notices.Push(std::move(Notice));
            }
            Known->Local = m_ArrivedAt;
            SendAccepted(t_From, Nonce, Known->ConnectionId);
            return;
        }
        if (const auto Closed = std::ranges::find(m_ClosedNonces, Nonce, &ClosedNonce::Nonce);
            Closed != m_ClosedNonces.end())
        {
            // The game ended it at once, as for a player who is banned, and the Accepted was lost. Without it, the
            // client does not know the id of the goodbye, and would never hear why
            const bool IsOnItsWay =
                std::ranges::find(m_Farewells, Closed->Goodbye, &Farewell::Bytes) != m_Farewells.end();
            if (!Closed->Goodbye.empty() && Closed->Remote == t_From && !IsOnItsWay)
            {
                SendAccepted(t_From, Nonce, Closed->ConnectionId);
                m_Farewells.push_back({t_From, m_ArrivedAt, Closed->Goodbye, RepeatedFarewellCount, t_NowNs});
            }
            else
            {
                m_Arrival.RefusedFor = "LateHandshake";
            }
            return;
        }

        const bool IsLate = std::ranges::any_of(m_Peers,
                                                [&](const auto& t_Item)
                                                {
                                                    const Peer& Item = *t_Item.second;
                                                    return Item.IsIncoming && Item.Now == Phase::Open &&
                                                           Item.Remote == t_From && AnswerMs <= Item.AnswerMs;
                                                });
        if (IsLate)
        {
            m_Arrival.RefusedFor = "LateHandshake";
            // From a try that the client gave up before it made the connection that is open now. Or from the same
            // millisecond: then nobody knows, and a client that still wants to connect soon has a newer cookie
            return;
        }

        uint32 Count = 0;
        for (auto& [Handle, Item] : m_Peers)
        {
            if (!Item->IsIncoming || Item->Now != Phase::Open)
            {
                continue;
            }
            if (Item->Remote == t_From)
            {
                // The program there has started again, so its old connection is dead
                Close(*Item, NetDisconnectReason::RemoteRequest, {}, false, t_NowNs);
                continue;
            }
            ++Count;
        }
        if (Count >= m_Desc.MaxConnections || CountFrom(t_From.Address) >= m_Desc.MaxConnectionsPerAddress)
        {
            m_Arrival.RefusedFor = "ServerFull";
            SendDenied(t_From, Nonce, NetDisconnectReason::ServerFull);
            return;
        }

        if (!AllowConnection(t_From.Address, t_NowNs))
        {
            // The client asks again soon
            m_Arrival.RefusedFor = "TooManyAttempts";
            return;
        }

        auto New = std::make_unique<Peer>(m_Desc.Settings, t_NowNs);
        New->Handle = NextHandle();
        New->IsIncoming = true;
        New->Shared = std::make_shared<NetPeerShared>();
        New->Remote = t_From;
        New->Nonce = Nonce;
        New->AnswerMs = AnswerMs;
        New->Local = m_ArrivedAt;
        NetNotice Notice;
        Notice.What = NetNotice::Kind::Accepted;
        Notice.Handle = New->Handle;
        Notice.Shared = New->Shared;
        Notice.Remote = t_From;
        m_Notices.Push(std::move(Notice));
        Open(*New, NextSecret(), t_NowNs);
        SendAccepted(t_From, Nonce, New->ConnectionId);
        m_ByNonce.emplace(std::pair(true, Nonce), New.get());
        m_Peers.emplace(New->Handle, std::move(New));
    }

    // The handshake, client

    void NetHost::SendHandshake(Peer& t_Peer, const int64 t_NowNs)
    {
        std::array<uint8, MaxPacketBytes> Bytes{};
        BitWriter Out(Bytes);
        if (t_Peer.Now == Phase::Responding && t_NowNs - t_Peer.CookieNs >= CookieRetryNs)
        {
            t_Peer.Now = Phase::Requesting;
        }
        if (t_Peer.Now == Phase::Requesting)
        {
            t_Peer.Remote = t_Peer.Candidates[t_Peer.Attempts % t_Peer.Candidates.size()];
            ++t_Peer.Attempts;
            Out.Bits(static_cast<uint8>(NetPacketType::ConnectRequest), 8);
            Out.Bits(RequestMagic, 32);
            Out.Bits(NetProtocolVersion, 32);
            Out.Bits(t_Peer.Nonce, 64);
            Out.Bits(m_Desc.Schema, 64);
        }
        else
        {
            Out.Bits(static_cast<uint8>(NetPacketType::ChallengeResponse), 8);
            Out.Bits(t_Peer.Nonce, 64);
            Out.Bits(t_Peer.CookieTime, 32);
            Out.Bits(t_Peer.Cookie, 64);
        }
        t_Peer.NextTryNs = t_NowNs + m_Desc.Settings.ConnectRetryMs * NsPerMs;
        SendRaw(t_Peer.Remote, t_Peer.Local, Bytes);
    }

    void NetHost::OnChallenge(const NetEndpoint& t_From, const std::span<const uint8> t_Bytes, const int64 t_NowNs)
    {
        BitReader In(t_Bytes.subspan(1));
        const uint64 Nonce = In.Bits(64);
        const uint32 Time = static_cast<uint32>(In.Bits(32));
        const uint64 Cookie = In.Bits(64);
        Peer* Found = FindByNonce(false, Nonce);
        if (In.HasFailed() || In.BitsLeft() != 0 || Found == nullptr)
        {
            m_Arrival.RefusedFor = "LateHandshake";
            return;
        }
        if (Found->Now == Phase::Requesting && std::ranges::find(Found->Candidates, t_From) != Found->Candidates.end())
        {
            Found->Now = Phase::Responding;
            Found->Remote = t_From;
            Found->CookieNs = t_NowNs;
        }
        else if (Found->Now != Phase::Open || Found->Remote != t_From)
        {
            m_Arrival.RefusedFor = "LateHandshake";
            return;
        }
        Found->Cookie = Cookie;
        Found->CookieTime = Time;
        // Also from an open connection: the server sees a new address of this client, and wants an answer from there
        SendHandshake(*Found, t_NowNs);
    }

    void NetHost::OnAccepted(const NetEndpoint& t_From, const std::span<const uint8> t_Bytes, const int64 t_NowNs)
    {
        BitReader In(t_Bytes.subspan(1));
        const uint64 Nonce = In.Bits(64);
        const uint64 ConnectionId = In.Bits(64);
        const std::size_t FactsSize = In.Bits(16);
        Peer* Found = FindByNonce(false, Nonce);
        const auto Cancelled = std::ranges::find(m_ClosedNonces, Nonce, &ClosedNonce::Nonce);
        if (!In.HasFailed() && Cancelled != m_ClosedNonces.end() && Cancelled->IsCancelled &&
            Cancelled->Remote == t_From)
        {
            // This side gave up before it knew that the server had a connection for it
            NetPacketHeader Header;
            Header.ConnectionId = ConnectionId;
            Header.Sequence = 1;
            AddFarewell(t_From, IpAddress::Any(), Header, NetDisconnectReason::LocalRequest, {}, t_NowNs);
            m_ClosedNonces.erase(Cancelled);
            return;
        }
        if (In.HasFailed() || FactsSize > MaxPacketBytes || In.BitsLeft() != FactsSize * 8 || Found == nullptr ||
            Found->Now != Phase::Responding || Found->Remote != t_From || ConnectionId == 0 ||
            m_ById.contains(ConnectionId))
        {
            m_Arrival.RefusedFor = "LateHandshake";
            return;
        }
        // The server keeps one connection for this address, so an older one is dead there. Only when this side has a
        // new address does the server keep the older one too, until its timeout
        for (auto& [Handle, Item] : m_Peers)
        {
            if (!Item->IsIncoming && Item->Now == Phase::Open && Item->Remote == t_From)
            {
                Close(*Item, NetDisconnectReason::LocalRequest, {}, false, t_NowNs);
            }
        }
        NetNotice Notice;
        Notice.What = NetNotice::Kind::Status;
        Notice.Handle = Found->Handle;
        Notice.Status = NetConnectionStatus::Connected;
        Notice.Remote = t_From;
        Notice.Facts.resize(FactsSize);
        In.Bytes(Notice.Facts);
        m_Notices.Push(std::move(Notice));
        Open(*Found, ConnectionId, t_NowNs);
    }

    void NetHost::OnDenied(const NetEndpoint& t_From, const std::span<const uint8> t_Bytes, const int64 t_NowNs)
    {
        BitReader In(t_Bytes.subspan(1));
        const uint64 Nonce = In.Bits(64);
        const auto Reason = static_cast<NetDisconnectReason>(In.Bits(8));
        Peer* Found = FindByNonce(false, Nonce);
        const bool IsKnown =
            Reason == NetDisconnectReason::ServerFull || Reason == NetDisconnectReason::VersionMismatch;
        if (In.HasFailed() || In.BitsLeft() != 0 || !IsKnown || Found == nullptr || Found->Now == Phase::Open ||
            std::ranges::find(Found->Candidates, t_From) == Found->Candidates.end())
        {
            m_Arrival.RefusedFor = "LateHandshake";
            return;
        }
        Close(*Found, Reason, {}, false, t_NowNs);
    }

    // The packets of a connection

    void
    NetHost::OnConnectionPacket(const NetEndpoint& t_From, const std::span<const uint8> t_Bytes, const int64 t_NowNs)
    {
        const std::optional<NetPacketHeader> Header = NetPacketHeader::Read(t_Bytes);
        if (!Header.has_value())
        {
            m_Arrival.RefusedFor = "Malformed";
            return;
        }
        const auto Found = m_ById.find(Header->ConnectionId);
        if (Found == m_ById.end())
        {
            m_Arrival.RefusedFor = "UnknownConnection";
            EndCancelled(t_From, Header->ConnectionId, t_NowNs);
            return;
        }
        Peer& Item = *Found->second;
        m_Arrival.Link = Item.Shared->ProfileLink;
        const std::optional<uint64> Sequence = Item.Received.Check(Header->Sequence);
        if (!Sequence.has_value())
        {
            m_Arrival.RefusedFor = "Duplicate";
            return;
        }
        m_Arrival.Sequence = *Sequence;
        if (Item.Remote != t_From)
        {
            m_Arrival.RefusedFor = "OtherAddress";
            // Maybe the client has a new address. It must show that it gets what is sent there
            if (Item.IsIncoming && t_NowNs >= Item.NextChallengeNs)
            {
                Item.NextChallengeNs = t_NowNs + ChallengeStepNs;
                SendChallenge(t_From, Item.Nonce, t_NowNs);
            }
            return;
        }

        const std::span<const uint8> Data = t_Bytes.subspan(PacketHeaderBytes);
        m_AckResult.Clear();
        const bool IsSizeGood = Header->Type == NetPacketType::Heartbeat ? Data.size() == 1 && Data[0] <= 1
                                                                         : Data.size() <= MaxPacketDataBytes;
        if (!IsSizeGood || !Item.Sent.ReadAcks(*Header, t_NowNs, m_AckResult))
        {
            m_Arrival.RefusedFor = "BadData";
            Close(Item, NetDisconnectReason::BadData, {}, true, t_NowNs);
            return;
        }
        OnAcks(Item, t_NowNs);
        if (Item.IsIncoming && *Sequence > Item.Received.Newest())
        {
            // This machine can get a new address too, behind a router that forwards to it. A late packet has the old
            // one
            Item.Local = m_ArrivedAt;
        }
        Item.LastReceivedNs = t_NowNs;
        Item.ReceivedBytes += static_cast<uint32>(t_Bytes.size()) + NetSendBudget::HeaderBytes;
        ++Item.ReceivedPackets;
        if (Item.IsUnstable)
        {
            Item.IsUnstable = false;
            NetNotice Notice;
            Notice.What = NetNotice::Kind::Status;
            Notice.Handle = Item.Handle;
            Notice.Status = NetConnectionStatus::Connected;
            Notice.Remote = Item.Remote;
            m_Notices.Push(std::move(Notice));
        }

        if (Header->Type == NetPacketType::Disconnect)
        {
            BitReader In(Data);
            NetReader Reader(In);
            NetDisconnectReason Reason = NetDisconnectReason::None;
            String Text;
            Reader.Enum(Reason, NetDisconnectReason::BadData);
            Reader.Text(Text, MaxDisconnectTextBytes);
            // Only a server kicks
            const bool IsGood = !Reader.HasFailed() && !(Item.IsIncoming && Reason == NetDisconnectReason::Kicked);
            Close(Item, ReasonForRemote(IsGood ? Reason : NetDisconnectReason::None), Text, false, t_NowNs);
            return;
        }
        if (Header->Type == NetPacketType::Heartbeat)
        {
            Item.Shared->IsRemoteGameAlive.store(Data[0] != 0, std::memory_order_relaxed);
        }
        else
        {
            Item.Shared->IsRemoteGameAlive.store(true, std::memory_order_relaxed);
            std::unique_ptr<NetPacketBuffer> Buffer;
            if (!Item.FreeBuffers.empty())
            {
                Buffer = std::move(Item.FreeBuffers.back());
                Item.FreeBuffers.pop_back();
            }
            else if (Item.BufferCount < MaxWaitingPackets)
            {
                Buffer = std::make_unique<NetPacketBuffer>();
                ++Item.BufferCount;
            }
            else
            {
                // The tick thread hangs. With no ack, the other side sees a loss, which is true
                m_Arrival.RefusedFor = "GameHangs";
                return;
            }
            std::memcpy(Buffer->Bytes.data(), t_Bytes.data(), t_Bytes.size());
            Buffer->Size = static_cast<uint32>(t_Bytes.size());
            NetNotice Notice;
            Notice.What = NetNotice::Kind::Packet;
            Notice.Handle = Item.Handle;
            Notice.Number = *Sequence;
            Notice.Buffer = std::move(Buffer);
            m_Notices.Push(std::move(Notice));
        }

        // Only now: nothing can lose it any more
        Item.Received.Record(*Sequence, t_NowNs);
        if (Item.Received.MustAckNow())
        {
            SendQueued(Item, t_NowNs);
            if (Item.Received.MustAckNow())
            {
                SendHeartbeat(Item, t_NowNs);
            }
        }
    }

    void NetHost::EndCancelled(const NetEndpoint& t_From, const uint64 t_ConnectionId, const int64 t_NowNs)
    {
        const auto Cancelled = std::ranges::find_if(m_ClosedNonces,
                                                    [&t_From](const ClosedNonce& t_Item)
                                                    { return t_Item.IsCancelled && t_Item.Remote == t_From; });
        if (Cancelled == m_ClosedNonces.end())
        {
            return;
        }
        // While this side asks again, it can also be the new connection, whose Accepted is late
        const bool IsAsking =
            std::ranges::any_of(m_Peers,
                                [&t_From](const auto& t_Item)
                                {
                                    const Peer& Item = *t_Item.second;
                                    return (Item.Now == Phase::Requesting || Item.Now == Phase::Responding) &&
                                           std::ranges::find(Item.Candidates, t_From) != Item.Candidates.end();
                                });
        if (IsAsking)
        {
            return;
        }
        NetPacketHeader Header;
        Header.ConnectionId = t_ConnectionId;
        Header.Sequence = 1;
        AddFarewell(t_From, IpAddress::Any(), Header, NetDisconnectReason::LocalRequest, {}, t_NowNs);
        m_ClosedNonces.erase(Cancelled);
    }

    void NetHost::OnAcks(Peer& t_Peer, const int64 t_NowNs)
    {
        if (m_AckResult.RoundTripNs.has_value())
        {
            t_Peer.Ping.Add(*m_AckResult.RoundTripNs, t_NowNs);
            t_Peer.Stats.PingMs = ToMs(t_Peer.Ping.PingNs());
            t_Peer.Stats.JitterMs = ToMs(t_Peer.Ping.JitterNs());
            t_Peer.Stats.LowestPingMs = ToMs(t_Peer.Ping.LowestNs());
            t_Peer.StatsChanged = true;
        }
        if (m_AckResult.DeliveredCount > 0)
        {
            t_Peer.LastDeliveredNs = t_NowNs;
        }
        t_Peer.DeliveredPackets += m_AckResult.DeliveredCount;
        t_Peer.LostPackets += m_AckResult.LostCount;
        t_Peer.Budget.OnAcks(m_AckResult, t_Peer.Ping, t_NowNs);
        NetProfile::OnAcks(t_Peer.Shared->ProfileLink, m_AckResult);

        NetNotice Notice;
        Notice.Handle = t_Peer.Handle;
        for (const PacketId Id : m_AckResult.Delivered)
        {
            Notice.What = NetNotice::Kind::Delivered;
            Notice.Number = Id;
            m_Notices.Push(std::move(Notice));
        }
        for (const PacketId Id : m_AckResult.Lost)
        {
            Notice.What = NetNotice::Kind::Lost;
            Notice.Number = Id;
            m_Notices.Push(std::move(Notice));
        }
    }

    bool NetHost::SendPacket(Peer& t_Peer,
                             const NetPacketType t_Type,
                             const PacketId t_Id,
                             const std::span<uint8> t_Packet,
                             const int64 t_NowNs)
    {
        if (t_Peer.Sent.IsFull())
        {
            m_AckResult.Clear();
            t_Peer.Sent.MakeRoom(m_AckResult);
            OnAcks(t_Peer, t_NowNs);
        }
        NetPacketHeader Header;
        Header.Type = t_Type;
        Header.ConnectionId = t_Peer.ConnectionId;
        Header.Sequence = static_cast<uint32>(t_Peer.Sent.NextSequence());
        t_Peer.Received.FillAcks(Header, t_NowNs);
        BitWriter Out(t_Packet.first(PacketHeaderBytes));
        Header.Write(Out);

        const Datagram Item{t_Peer.Remote, t_Packet, t_Peer.Local};
        SocketResult Result = SocketResult::Ok;
        uint32 SentCount = 0;
        {
            FLING_PROFILE_SCOPE_ID(NetProfile::SocketSendScope(), 0);
            SentCount = m_Transport->Send({&Item, 1}, Result);
        }
        if (SentCount == 0 && Result == SocketResult::WouldBlock)
        {
            return false;
        }
        NetProfile::OnSent(t_Peer.Shared->ProfileLink, t_Type, t_Id, t_Packet.size());
        // After any other error it counts as sent, and is found to be lost like every other packet
        t_Peer.Sent.Add(t_Id, t_Packet.size(), t_NowNs);
        t_Peer.Received.OnAcksSent();
        t_Peer.LastSentNs = t_NowNs;
        const uint32 WireBytes = static_cast<uint32>(t_Packet.size()) + NetSendBudget::HeaderBytes;
        t_Peer.Budget.OnSent(WireBytes);
        t_Peer.SentBytes += WireBytes;
        ++t_Peer.SentPackets;
        return true;
    }

    void NetHost::SendRaw(const NetEndpoint& t_To, const IpAddress& t_From, const std::span<const uint8> t_Bytes)
    {
        // Datagram is for both directions, so its bytes can be changed. Send does not
        std::array<uint8, MaxPacketBytes> Copy;
        std::memcpy(Copy.data(), t_Bytes.data(), t_Bytes.size());
        const Datagram Item{t_To, std::span(Copy).first(t_Bytes.size()), t_From};
        SocketResult Result = SocketResult::Ok;
        FLING_PROFILE_SCOPE_ID(NetProfile::SocketSendScope(), 0);
        if (m_Transport->Send({&Item, 1}, Result) > 0)
        {
            NetProfile::OnSent(0, static_cast<NetPacketType>(t_Bytes.empty() ? 0 : t_Bytes[0]), 0, t_Bytes.size());
        }
    }

    void NetHost::SendQueued(Peer& t_Peer, const int64 t_NowNs)
    {
        while (!t_Peer.Outgoing.empty())
        {
            QueuedPacket& First = t_Peer.Outgoing.front();
            if (!SendPacket(t_Peer,
                            NetPacketType::Payload,
                            First.Id,
                            std::span(First.Buffer->Bytes).first(First.Buffer->Size),
                            t_NowNs))
            {
                return;
            }
            NetNotice Notice;
            Notice.What = NetNotice::Kind::Return;
            Notice.Handle = t_Peer.Handle;
            Notice.Buffer = std::move(First.Buffer);
            m_Notices.Push(std::move(Notice));
            t_Peer.Outgoing.pop_front();
        }
    }

    void NetHost::SendHeartbeat(Peer& t_Peer, const int64 t_NowNs)
    {
        std::array<uint8, HeartbeatBytes> Bytes{};
        Bytes[PacketHeaderBytes] = t_NowNs - m_GameSeenNs.load(std::memory_order_relaxed) < GameAliveNs ? 1 : 0;
        if (SendPacket(t_Peer, NetPacketType::Heartbeat, 0, Bytes, t_NowNs))
        {
            t_Peer.Shared->CreditBytes.fetch_sub(HeartbeatBytes + NetSendBudget::HeaderBytes,
                                                 std::memory_order_relaxed);
        }
    }

    void NetHost::UpdatePeer(Peer& t_Peer, const int64 t_NowNs)
    {
        const NetSettings& Settings = m_Desc.Settings;
        if (t_Peer.Now == Phase::Requesting || t_Peer.Now == Phase::Responding)
        {
            if (Settings.ConnectTimeoutMs != 0 && t_NowNs - t_Peer.StartNs >= Settings.ConnectTimeoutMs * NsPerMs)
            {
                Close(t_Peer, NetDisconnectReason::NoAnswer, {}, false, t_NowNs);
            }
            else if (t_NowNs >= t_Peer.NextTryNs)
            {
                SendHandshake(t_Peer, t_NowNs);
            }
            return;
        }
        if (t_Peer.Now != Phase::Open)
        {
            return;
        }

        const int64 Silence = t_NowNs - t_Peer.LastReceivedNs;
        if (Settings.TimeoutMs != 0 && Silence >= Settings.TimeoutMs * NsPerMs)
        {
            Close(t_Peer, NetDisconnectReason::TimedOut, {}, true, t_NowNs);
            return;
        }
        if (!t_Peer.IsUnstable && Silence >= Settings.UnstableMs * NsPerMs)
        {
            t_Peer.IsUnstable = true;
            NetNotice Notice;
            Notice.What = NetNotice::Kind::Status;
            Notice.Handle = t_Peer.Handle;
            Notice.Status = NetConnectionStatus::Unstable;
            Notice.Remote = t_Peer.Remote;
            m_Notices.Push(std::move(Notice));
        }

        SendQueued(t_Peer, t_NowNs);
        if (t_NowNs - t_Peer.LastSentNs >= Settings.HeartbeatMs * NsPerMs)
        {
            SendHeartbeat(t_Peer, t_NowNs);
        }

        NetPeerShared& Shared = *t_Peer.Shared;
        // Acks come as often as the heartbeats, when both sides have nothing to send
        const int64 LongestNs = Math::Max(BlockedNs, 3 * t_Peer.Ping.PingNs(), 3 * Settings.HeartbeatMs * NsPerMs);
        const bool IsBlocked = t_NowNs - t_Peer.LastDeliveredNs > LongestNs;
        if (IsBlocked && !Shared.IsBlocked.load(std::memory_order_relaxed))
        {
            t_Peer.Budget.Reset();
        }
        Shared.IsBlocked.store(IsBlocked, std::memory_order_relaxed);
        // Only this thread adds, so the sum never goes over the limit. The streams that always write can spend more
        // than there is. That debt has a limit too, or the others would wait for a long time after a bad network
        const int64 Burst = t_Peer.Budget.BurstBytes();
        const int64 Credit = Shared.CreditBytes.load(std::memory_order_relaxed);
        const int64 NewCredit = Math::Clamp(Credit + t_Peer.Budget.Earn(t_NowNs), -Burst, Burst);
        Shared.CreditBytes.fetch_add(Math::Max<int64>(NewCredit - Credit, 0), std::memory_order_relaxed);
        Shared.ReserveBytes.store(t_Peer.Budget.BurstBytes() / 2, std::memory_order_relaxed);
        if (t_NowNs >= t_Peer.NextProfileNs)
        {
            t_Peer.NextProfileNs = t_NowNs + ProfileStepNs;
            NetProfile::OnState(
                t_Peer.Shared->ProfileLink, t_Peer.IsIncoming, t_Peer.Ping, t_Peer.Budget.BytesPerSecond());
        }
        UpdateStats(t_Peer, t_NowNs);
    }

    void NetHost::UpdateStats(Peer& t_Peer, const int64 t_NowNs)
    {
        NetStats& Stats = t_Peer.Stats;
        if (const int64 Time = t_NowNs - t_Peer.SecondStartNs; Time >= NsPerSecond)
        {
            const auto PerSecond = [Time](const uint32 t_Count)
            {
                return static_cast<uint32>(static_cast<int64>(t_Count) * NsPerMs / (Time / 1000));
            };
            Stats.SentBytesPerSecond = PerSecond(t_Peer.SentBytes);
            Stats.SentPacketsPerSecond = PerSecond(t_Peer.SentPackets);
            Stats.ReceivedBytesPerSecond = PerSecond(t_Peer.ReceivedBytes);
            Stats.ReceivedPacketsPerSecond = PerSecond(t_Peer.ReceivedPackets);
            const uint32 Known = t_Peer.DeliveredPackets + t_Peer.LostPackets;
            Stats.LossPercent =
                Known == 0 ? 0.0f : 100.0f * static_cast<float>(t_Peer.LostPackets) / static_cast<float>(Known);
            t_Peer.SentBytes = 0;
            t_Peer.SentPackets = 0;
            t_Peer.ReceivedBytes = 0;
            t_Peer.ReceivedPackets = 0;
            t_Peer.DeliveredPackets = 0;
            t_Peer.LostPackets = 0;
            t_Peer.SecondStartNs = t_NowNs;
            t_Peer.StatsChanged = true;
        }
        if (Stats.BudgetBytesPerSecond != t_Peer.Budget.BytesPerSecond())
        {
            Stats.BudgetBytesPerSecond = t_Peer.Budget.BytesPerSecond();
            t_Peer.StatsChanged = true;
        }
        if (t_Peer.StatsChanged)
        {
            t_Peer.StatsChanged = false;
            ScopedLock Lock(t_Peer.Shared->Lock);
            t_Peer.Shared->Stats = Stats;
        }
    }

    void NetHost::Open(Peer& t_Peer, const uint64 t_ConnectionId, const int64 t_NowNs)
    {
        t_Peer.Now = Phase::Open;
        t_Peer.ConnectionId = t_ConnectionId;
        t_Peer.LastSentNs = t_NowNs;
        t_Peer.LastReceivedNs = t_NowNs;
        t_Peer.LastDeliveredNs = t_NowNs;
        t_Peer.SecondStartNs = t_NowNs;
        t_Peer.Budget = NetSendBudget(m_Desc.Settings, t_NowNs);
        t_Peer.Shared->CreditBytes.store(t_Peer.Budget.BurstBytes(), std::memory_order_relaxed);
        t_Peer.Shared->ReserveBytes.store(t_Peer.Budget.BurstBytes() / 2, std::memory_order_relaxed);
        m_ById.emplace(t_ConnectionId, &t_Peer);
    }

    void NetHost::Close(Peer& t_Peer,
                        const NetDisconnectReason t_Reason,
                        const StringView t_Text,
                        const bool t_TellRemote,
                        const int64 t_NowNs)
    {
        if (t_Peer.Now == Phase::Ended)
        {
            return;
        }
        if (t_Peer.Now == Phase::Open)
        {
            m_ById.erase(t_Peer.ConnectionId);
            if (t_Peer.IsIncoming)
            {
                m_ClosedNonces.push_back(
                    {t_Peer.Nonce, t_NowNs + CookieLifeMs * NsPerMs, t_Peer.Remote, false, t_Peer.ConnectionId, {}});
            }
            if (t_TellRemote)
            {
                NetPacketHeader Header;
                Header.ConnectionId = t_Peer.ConnectionId;
                Header.Sequence = static_cast<uint32>(t_Peer.Sent.NextSequence());
                t_Peer.Received.FillAcks(Header, t_NowNs);
                const std::vector<uint8>& Goodbye =
                    AddFarewell(t_Peer.Remote, t_Peer.Local, Header, t_Reason, t_Text, t_NowNs);
                if (t_Peer.IsIncoming)
                {
                    m_ClosedNonces.back().Goodbye = Goodbye;
                }
            }
        }
        else if (!t_Peer.IsIncoming && t_Peer.CookieNs != 0)
        {
            m_ClosedNonces.push_back({t_Peer.Nonce, t_NowNs + CookieLifeMs * NsPerMs, t_Peer.Remote, true, 0, {}});
        }
        m_ByNonce.erase({t_Peer.IsIncoming, t_Peer.Nonce});
        NetProfile::OnEnded(t_Peer.Shared->ProfileLink, ToString(t_Reason), t_Peer.Sent);
        t_Peer.Now = Phase::Ended;
        NetNotice Notice;
        Notice.What = NetNotice::Kind::Status;
        Notice.Handle = t_Peer.Handle;
        Notice.Status = NetConnectionStatus::Disconnected;
        Notice.Reason = t_Reason;
        Notice.Text = String(t_Text);
        m_Notices.Push(std::move(Notice));
    }

    const std::vector<uint8>& NetHost::AddFarewell(const NetEndpoint& t_To,
                                                   const IpAddress& t_From,
                                                   NetPacketHeader t_Header,
                                                   const NetDisconnectReason t_Reason,
                                                   const StringView t_Text,
                                                   const int64 t_NowNs)
    {
        Farewell Item;
        Item.Remote = t_To;
        Item.Local = t_From;
        Item.Bytes.resize(MaxPacketBytes);
        t_Header.Type = NetPacketType::Disconnect;
        BitWriter Out(Item.Bytes);
        t_Header.Write(Out);
        NetWriter Writer(Out);
        Writer.Enum(ReasonForRemote(t_Reason), NetDisconnectReason::BadData);
        Writer.Text(CutText(t_Text, MaxDisconnectTextBytes), MaxDisconnectTextBytes);
        Item.Bytes.resize(Out.Written().size());
        Item.Left = FarewellCount;
        Item.NextNs = t_NowNs;
        m_Farewells.push_back(std::move(Item));
        return m_Farewells.back().Bytes;
    }

    uint32 NetHost::CountFrom(const IpAddress& t_Address) const
    {
        uint32 Count = 0;
        for (const auto& [Handle, Item] : m_Peers)
        {
            const bool IsOpen = Item->IsIncoming && Item->Now == Phase::Open;
            Count += IsOpen && IsSameSite(Item->Remote.Address, t_Address) ? 1 : 0;
        }
        return Count;
    }

    void NetHost::UpdateFarewells(const int64 t_NowNs)
    {
        for (Farewell& Item : m_Farewells)
        {
            if (t_NowNs >= Item.NextNs)
            {
                SendRaw(Item.Remote, Item.Local, Item.Bytes);
                Item.NextNs = t_NowNs + FarewellStepNs;
                --Item.Left;
            }
        }
        std::erase_if(m_Farewells, [](const Farewell& t_Item) { return t_Item.Left == 0; });
    }

    NetHost::Peer* NetHost::FindByHandle(const uint32 t_Handle)
    {
        const auto Found = m_Peers.find(t_Handle);
        return Found != m_Peers.end() && Found->second->Now != Phase::Ended ? Found->second.get() : nullptr;
    }

    NetHost::Peer* NetHost::FindByNonce(const bool t_IsIncoming, const uint64 t_Nonce)
    {
        const auto Found = m_ByNonce.find({t_IsIncoming, t_Nonce});
        return Found != m_ByNonce.end() ? Found->second : nullptr;
    }

    uint64 NetHost::NextSecret()
    {
        // The output of SipHash for a count is as hard to guess as its key
        uint64 Result = 0;
        while (Result == 0)
        {
            ++m_SecretCount;
            std::array<uint8, 8> Bytes{};
            BitWriter Out(Bytes);
            Out.Bits(m_SecretCount, 64);
            Result = SipHash(m_Desc.IdKey, Bytes);
        }
        return Result;
    }
} // namespace Fling
