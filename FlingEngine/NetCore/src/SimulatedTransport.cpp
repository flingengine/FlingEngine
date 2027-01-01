#include "MathUtils.h"
#include "Misc/CommandLine.h"
#include "PlatformTime.h"
#include "SimulatedTransport.h"
#include "Strings/StringUtils.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <optional>

namespace Fling
{
    namespace
    {
        constexpr int64 NsPerMs = 1'000'000;
        constexpr uint32 MaxTimeMs = 10'000;

        /** What the IPv4 and UDP headers add to each datagram on the wire. */
        constexpr uint64 HeaderBytes = 28;

        /** A datagram that is held back waits up to this much longer. */
        constexpr int64 ReorderNs = 30 * NsPerMs;

        /** A pipe that is this far behind loses new datagrams, as the buffer of a router does. */
        constexpr int64 MaxPipeNs = 250 * NsPerMs;

        /** The most datagrams held each way. */
        constexpr std::size_t MaxHeld = 16384;

        /** A random part of t_MaxNs, from 32 random bits. t_MaxNs is at most 10 s, so it is scaled in microseconds. */
        int64 PartOf(const int64 t_MaxNs, const uint64 t_Random)
        {
            return static_cast<int64>(((t_Random >> 32) * static_cast<uint64>(t_MaxNs / 1000)) >> 32) * 1000;
        }

        /** A whole number that is all of t_Text. */
        std::optional<uint64> ParseWhole(const StringView t_Text)
        {
            uint64 Value = 0;
            const auto [End, Error] = std::from_chars(t_Text.data(), t_Text.data() + t_Text.size(), Value);
            return Error == std::errc() && End == t_Text.data() + t_Text.size() ? std::optional(Value) : std::nullopt;
        }

        std::optional<float> ParsePercent(const StringView t_Text)
        {
            float Value = 0.0f;
            const auto [End, Error] = std::from_chars(t_Text.data(), t_Text.data() + t_Text.size(), Value);
            const bool Valid =
                Error == std::errc() && End == t_Text.data() + t_Text.size() && Value >= 0.0f && Value <= 100.0f;
            return Valid ? std::optional(Value) : std::nullopt;
        }
    } // namespace

    bool NetSimSettings::Parse(const StringView t_Text, NetSimSettings& t_Out, String& t_OutError)
    {
        NetSimSettings Result;
        StringView Rest = t_Text;
        while (!Rest.empty())
        {
            const std::size_t Comma = Rest.find(',');
            const StringView Item = Rest.substr(0, Comma);
            Rest = Comma == StringView::npos ? StringView() : Rest.substr(Comma + 1);

            const std::size_t Equals = Item.find('=');
            const StringView Key = Item.substr(0, Equals);
            const StringView Value = Equals == StringView::npos ? StringView() : Item.substr(Equals + 1);

            bool Valid = false;
            if (Key == "lag" || Key == "jitter")
            {
                const std::optional<uint64> Milliseconds = ParseWhole(Value);
                Valid = Milliseconds.has_value() && *Milliseconds <= MaxTimeMs;
                if (Valid)
                {
                    (Key == "lag" ? Result.LagMs : Result.JitterMs) = static_cast<uint32>(*Milliseconds);
                }
            }
            else if (Key == "loss" || Key == "dup" || Key == "reorder")
            {
                const std::optional<float> Percent = ParsePercent(Value);
                Valid = Percent.has_value();
                if (Valid)
                {
                    float& Target = Key == "loss"  ? Result.LossPercent
                                    : Key == "dup" ? Result.DuplicatePercent
                                                   : Result.ReorderPercent;
                    Target = *Percent;
                }
            }
            else if (Key == "rate")
            {
                Valid = StringUtils::TryParseUint32(Value, Result.BytesPerSecond);
            }
            else if (Key == "seed")
            {
                const std::optional<uint64> Seed = ParseWhole(Value);
                Valid = Seed.has_value();
                Result.Seed = Seed.value_or(0);
            }

            if (!Valid)
            {
                t_OutError = "not a valid network simulation setting: '" + String(Item) +
                             "'. Use for example lag=100,jitter=10,loss=5,dup=1,reorder=2,rate=65536,seed=7";
                return false;
            }
        }
        t_Out = Result;
        return true;
    }

    bool NetSimSettings::FromCommandLine(const CommandLine& t_CommandLine,
                                         NetSimSettings& t_Out,
                                         bool& t_OutEnabled,
                                         String& t_OutError)
    {
        const std::optional<StringView> Value = t_CommandLine.GetValueAsString("net-sim");
        t_OutEnabled = false;
        if (!Value.has_value())
        {
            return true;
        }
#ifdef FLING_SHIPPING
        t_OutError = "--net-sim is not in shipping builds";
        return false;
#else
        t_OutEnabled = Parse(*Value, t_Out, t_OutError);
        return t_OutEnabled;
#endif
    }

    SimulatedTransport::SimulatedTransport(std::unique_ptr<NetTransport> t_Inner, const NetSimSettings& t_Settings)
        : m_Inner(std::move(t_Inner)),
          m_Settings(t_Settings),
          m_Outgoing(t_Settings.Seed, SimRandom::StreamOf("NetCore.Simulated.Outgoing")),
          m_Incoming(t_Settings.Seed, SimRandom::StreamOf("NetCore.Simulated.Incoming")),
          m_ReceiveBuffer(MaxDatagramBytes)
    {
    }

    SimulatedTransport::~SimulatedTransport()
    {
        FlushSend(std::numeric_limits<int64>::max() - 1);
    }

    void SimulatedTransport::SetSettings(const NetSimSettings& t_Settings)
    {
        m_Settings = t_Settings;
        for (Direction* const Way : {&m_Outgoing, &m_Incoming})
        {
            // Else the first new datagrams wait for the last one of the old settings
            Way->LastDueNs = 0;
            Way->PipeFreeNs = 0;
        }
    }

    void SimulatedTransport::Direction::Add(const NetSimSettings& t_Settings,
                                            const int64 t_NowNs,
                                            const Datagram& t_Datagram)
    {
        // Always the same number of draws, so a change of one setting does not change what the others do
        const bool Lost = Random.NextFloat01() * 100.0f < t_Settings.LossPercent;
        const bool Duplicated = Random.NextFloat01() * 100.0f < t_Settings.DuplicatePercent;
        const bool HeldBack = Random.NextFloat01() * 100.0f < t_Settings.ReorderPercent;
        const int64 JitterNs = PartOf(t_Settings.JitterMs * NsPerMs / 2, Random.NextU64());
        const int64 HeldBackNs = PartOf(ReorderNs, Random.NextU64()) + 1;
        const int64 DuplicateNs = PartOf(ReorderNs, Random.NextU64());

        // A lost datagram uses the pipe too: it is lost after it
        int64 LeavesNs = t_NowNs;
        if (t_Settings.BytesPerSecond > 0)
        {
            const int64 StartNs = Math::Max(t_NowNs, PipeFreeNs);
            if (StartNs - t_NowNs > MaxPipeNs)
            {
                return;
            }
            const uint64 Bytes = t_Datagram.Bytes.size() + HeaderBytes;
            LeavesNs = StartNs + static_cast<int64>(Bytes * 1'000'000'000ull / t_Settings.BytesPerSecond);
            PipeFreeNs = LeavesNs;
        }
        if (Lost || Held.size() + 2 > MaxHeld)
        {
            return;
        }

        int64 DueNs = LeavesNs + t_Settings.LagMs * NsPerMs / 2 + JitterNs;
        if (HeldBack)
        {
            DueNs = Math::Max(DueNs, LastDueNs) + HeldBackNs;
        }
        else
        {
            DueNs = Math::Max(DueNs, LastDueNs);
            LastDueNs = DueNs;
        }

        HeldDatagram Copy{t_Datagram.Remote, {t_Datagram.Bytes.begin(), t_Datagram.Bytes.end()}, t_Datagram.Local};
        if (Duplicated)
        {
            Held.emplace(std::pair(DueNs + DuplicateNs, NextOrder + 1), Copy);
        }
        Held.emplace(std::pair(DueNs, NextOrder), std::move(Copy));
        NextOrder += 2;
    }

    int64 SimulatedTransport::Direction::NextDueNs() const
    {
        return Held.empty() ? std::numeric_limits<int64>::max() : Held.begin()->first.first;
    }

    void SimulatedTransport::FlushSend(const int64 t_NowNs)
    {
        while (m_Outgoing.NextDueNs() <= t_NowNs)
        {
            HeldDatagram& First = m_Outgoing.Held.begin()->second;
            const Datagram Item{First.Remote, First.Bytes, First.Local};
            SocketResult Ignored = SocketResult::Ok;
            m_Inner->Send({&Item, 1}, Ignored);
            m_Outgoing.Held.erase(m_Outgoing.Held.begin());
        }
    }

    void SimulatedTransport::PullReceive(const int64 t_NowNs)
    {
        // A limit, so that a flood cannot keep the caller here
        for (std::size_t Count = 0; Count < MaxHeld; ++Count)
        {
            Datagram Item{{}, m_ReceiveBuffer};
            SocketResult Result = SocketResult::Ok;
            if (m_Inner->Receive({&Item, 1}, Result) == 0)
            {
                return;
            }
            m_Incoming.Add(m_Settings, t_NowNs, Item);
        }
    }

    uint32 SimulatedTransport::Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        const int64 NowNs = PlatformTime::NowNanoseconds();
        t_OutResult = SocketResult::Ok;
        uint32 Taken = 0;
        for (const Datagram& Item : t_Datagrams)
        {
            if (Item.Bytes.size() > MaxDatagramBytes)
            {
                t_OutResult = SocketResult::TooBig;
                break;
            }
            m_Outgoing.Add(m_Settings, NowNs, Item);
            ++Taken;
        }
        FlushSend(NowNs);
        return Taken;
    }

    uint32 SimulatedTransport::Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        const int64 NowNs = PlatformTime::NowNanoseconds();
        FlushSend(NowNs);
        PullReceive(NowNs);

        uint32 Received = 0;
        while (Received < t_Datagrams.size() && m_Incoming.NextDueNs() <= NowNs)
        {
            const HeldDatagram& From = m_Incoming.Held.begin()->second;
            Datagram& To = t_Datagrams[Received++];
            To.Remote = From.Remote;
            To.Local = From.Local;
            To.Bytes = To.Bytes.first(From.Bytes.size() <= To.Bytes.size() ? From.Bytes.size() : 0);
            std::copy_n(From.Bytes.begin(), To.Bytes.size(), To.Bytes.begin());
            m_Incoming.Held.erase(m_Incoming.Held.begin());
        }
        t_OutResult = Received > 0 ? SocketResult::Ok : SocketResult::WouldBlock;
        return Received;
    }

    bool SimulatedTransport::Wait(const std::chrono::nanoseconds t_Timeout)
    {
        const int64 NowNs = PlatformTime::NowNanoseconds();
        FlushSend(NowNs);

        // Do not sleep past the time that something held is due
        const int64 NextNs = Math::Min(m_Outgoing.NextDueNs(), m_Incoming.NextDueNs());
        const int64 UntilNextNs =
            NextNs == std::numeric_limits<int64>::max() ? NextNs : Math::Max<int64>(NextNs - NowNs, 0);
        const bool Arrived = m_Inner->Wait(Math::Min(t_Timeout, std::chrono::nanoseconds(UntilNextNs)));

        const int64 AfterNs = PlatformTime::NowNanoseconds();
        FlushSend(AfterNs);
        return Arrived || m_Incoming.NextDueNs() <= AfterNs;
    }

    void SimulatedTransport::Wake()
    {
        m_Inner->Wake();
    }

    NetEndpoint SimulatedTransport::LocalEndpoint() const
    {
        return m_Inner->LocalEndpoint();
    }
} // namespace Fling
