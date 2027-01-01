#pragma once

#include "LoopbackTransport.h"
#include "MessageStream.h"
#include "NetDriver.h"
#include "PlatformTime.h"
#include "SimulatedTransport.h"

#include <catch2/catch_all.hpp>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace Fling::NetTest
{
    constexpr int64 NsPerMs = 1'000'000;

    /** A client or server sees its traffic through this, so that a test can drop, count and change packets. */
    struct Wire
    {
        /** False drops the datagram. It can also change it. */
        std::function<bool(std::vector<uint8>&)> OnSend;
        std::function<bool(std::span<const uint8>)> OnReceive;
        /** When set, the traffic goes over this one, as when a phone changes its network. */
        std::unique_ptr<NetTransport> NewPath;
    };

    class WireTransport final : public NetTransport
    {
    public:
        WireTransport(std::unique_ptr<NetTransport> t_Inner, std::shared_ptr<Wire> t_Wire)
            : m_Inner(std::move(t_Inner)), m_Wire(std::move(t_Wire))
        {
        }

        uint32 Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult) override
        {
            t_OutResult = SocketResult::Ok;
            for (const Datagram& Item : t_Datagrams)
            {
                std::vector<uint8> Bytes(Item.Bytes.begin(), Item.Bytes.end());
                if (!m_Wire->OnSend || m_Wire->OnSend(Bytes))
                {
                    const Datagram Changed{Item.Remote, Bytes, Item.Local};
                    Path().Send({&Changed, 1}, t_OutResult);
                }
            }
            return static_cast<uint32>(t_Datagrams.size());
        }

        uint32 Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_OutResult) override
        {
            const uint32 Count = Path().Receive(t_Datagrams, t_OutResult);
            for (Datagram& Item : t_Datagrams.first(Count))
            {
                if (m_Wire->OnReceive && !m_Wire->OnReceive(Item.Bytes))
                {
                    Item.Bytes = {};
                }
            }
            return Count;
        }

        bool Wait(const std::chrono::nanoseconds t_Timeout) override { return Path().Wait(t_Timeout); }
        void Wake() override { Path().Wake(); }
        NetEndpoint LocalEndpoint() const override { return m_Inner->LocalEndpoint(); }

    private:
        NetTransport& Path() { return m_Wire->NewPath != nullptr ? *m_Wire->NewPath : *m_Inner; }

        std::unique_ptr<NetTransport> m_Inner;
        std::shared_ptr<Wire> m_Wire;
    };

    /** What one RecorderStream saw. */
    struct Record
    {
        uint64 NextNumber = 1;
        std::map<PacketId, uint64> Written;
        std::map<PacketId, uint32> Delivered;
        std::map<PacketId, uint32> Lost;
        std::set<uint64> Read;
        uint32 ReadTwice = 0;
        /** Extra bytes in each packet. */
        uint32 Padding = 0;
        /** So many packets in each Send. */
        uint32 PacketsPerSend = 1;
        uint32 WrittenInSend = 0;
        bool IsSilent = false;
        bool RefusesAll = false;
        bool WritesTooMuch = false;
    };

    /** Writes a new number into each packet, and keeps a record of all calls. */
    class RecorderStream final : public NetStream
    {
    public:
        explicit RecorderStream(std::shared_ptr<Record> t_Record) : m_Record(std::move(t_Record)) {}

        static NetStreamDesc Describe(std::shared_ptr<Record> t_Record,
                                      const NetStreamBudget t_Budget = NetStreamBudget::Normal)
        {
            return {"Recorder",
                    0,
                    t_Budget,
                    [t_Record](bool)
                    {
                        return std::make_unique<RecorderStream>(t_Record);
                    }};
        }

        StreamWriteResult Write(BitWriter& t_Out, const NetWriteInfo& t_Info) override
        {
            if (m_Record->IsSilent)
            {
                return StreamWriteResult::NoData;
            }
            if (t_Info.NowNs != m_LastNs)
            {
                m_LastNs = t_Info.NowNs;
                m_Record->WrittenInSend = 0;
            }
            m_Record->Written[t_Info.Packet] = m_Record->NextNumber;
            t_Out.Bits(m_Record->NextNumber++, 40);
            for (uint32 Count = 0; Count < m_Record->Padding; ++Count)
            {
                t_Out.Bits(Count, 8);
            }
            if (m_Record->WritesTooMuch)
            {
                t_Out.Bits(0, static_cast<uint32>(t_Out.BitsLeft() % 64) + 1);
                while (!t_Out.HasOverflowed())
                {
                    t_Out.Bits(0, 64);
                }
            }
            return ++m_Record->WrittenInSend < m_Record->PacketsPerSend ? StreamWriteResult::HasMore
                                                                        : StreamWriteResult::Done;
        }

        bool Read(BitReader& t_In, uint64) override
        {
            m_Record->ReadTwice += m_Record->Read.insert(t_In.Bits(40)).second ? 0 : 1;
            while (t_In.BitsLeft() > 0)
            {
                t_In.Bits(8);
            }
            return !m_Record->RefusesAll;
        }

        void OnDelivered(const PacketId t_Packet) override { ++m_Record->Delivered[t_Packet]; }
        void OnLost(const PacketId t_Packet) override { ++m_Record->Lost[t_Packet]; }

    private:
        std::shared_ptr<Record> m_Record;
        int64 m_LastNs = -1;
    };

    /** Each packet of t_Sender has exactly one report, and each delivered one was read by t_Receiver, unless that
     * ended. */
    inline void
    CheckReports(const Record& t_Sender, const Record& t_Receiver, const bool t_IsAtEnd, const bool t_IsAllRead = true)
    {
        uint32 Wrong = 0;
        for (const auto& [Packet, Number] : t_Sender.Written)
        {
            const auto Delivered = t_Sender.Delivered.find(Packet);
            const auto Lost = t_Sender.Lost.find(Packet);
            const uint32 Reports = (Delivered == t_Sender.Delivered.end() ? 0 : Delivered->second) +
                                   (Lost == t_Sender.Lost.end() ? 0 : Lost->second);
            Wrong += t_IsAtEnd ? Reports != 1 : Reports > 1;
            Wrong += t_IsAllRead && Delivered != t_Sender.Delivered.end() && !t_Receiver.Read.contains(Number);
        }
        CHECK(Wrong == 0);
        CHECK(t_Receiver.ReadTwice == 0);
        CHECK(t_Sender.Delivered.size() + t_Sender.Lost.size() <= t_Sender.Written.size());
    }

    /** A driver, and what it did. */
    struct Node
    {
        std::shared_ptr<Wire> Cable = std::make_shared<Wire>();
        std::unique_ptr<NetDriver> Driver;
        std::vector<NetEvent> Events;
        /** False: its tick thread hangs. */
        bool IsGameRunning = true;
        /** False: the whole program stands still, as in a debugger. */
        bool IsProgramRunning = true;
        /** The time between two sim frames. */
        int64 StepNs = 10 * NsPerMs;
        int64 NextStepNs = 0;
        std::function<void()> OnStep;

        std::vector<NetConnectionStatus> StatusList() const
        {
            std::vector<NetConnectionStatus> Result;
            for (const NetEvent& Item : Events)
            {
                Result.push_back(Item.Status);
            }
            return Result;
        }

        NetDisconnectReason LastReason() const
        {
            return Events.empty() ? NetDisconnectReason::None : Events.back().Reason;
        }
    };

    /** Drivers on one network in memory, on a virtual clock. */
    class NetWorld
    {
    public:
        static constexpr uint16 ServerPort = 7777;

        NetWorld() = default;
        NetWorld(const NetWorld&) = delete;
        NetWorld& operator=(const NetWorld&) = delete;

        ~NetWorld()
        {
            // A driver sends its goodbye when it is destroyed, and what these functions use is gone by then
            for (const std::unique_ptr<Node>& Item : m_Nodes)
            {
                Item->Cable->OnSend = {};
                Item->Cable->OnReceive = {};
            }
        }

        NetEndpoint ServerEndpoint() const { return {IpAddress::Loopback(), ServerPort}; }

        std::unique_ptr<LoopbackTransport> Open(const NetEndpoint& t_Local = {})
        {
            return LoopbackTransport::Open(m_Network, t_Local);
        }

        Node& Add(NetDriverDesc t_Desc, const NetEndpoint& t_Local = {}, const NetSimSettings* t_Sim = nullptr)
        {
            auto New = std::make_unique<Node>();
            std::unique_ptr<NetTransport> Transport = Open(t_Local);
            REQUIRE(Transport != nullptr);
            if (t_Sim != nullptr)
            {
                Transport = std::make_unique<SimulatedTransport>(std::move(Transport), *t_Sim);
            }
            Transport = std::make_unique<WireTransport>(std::move(Transport), New->Cable);
            String Error;
            New->Driver = NetDriver::Create(std::move(Transport), std::move(t_Desc), Error);
            INFO(Error);
            REQUIRE(New->Driver != nullptr);
            m_Nodes.push_back(std::move(New));
            return *m_Nodes.back();
        }

        Node& AddServer(NetDriverDesc t_Desc)
        {
            t_Desc.AcceptsConnections = true;
            return Add(std::move(t_Desc), ServerEndpoint());
        }

        void Run(const int64 t_Ms)
        {
            const int64 End = m_Clock.Clock().Now() + t_Ms * NsPerMs;
            while (m_Clock.Clock().Now() < End)
            {
                m_Clock.Clock().Advance(PumpNs);
                for (const std::unique_ptr<Node>& Item : m_Nodes)
                {
                    if (Item->Driver != nullptr && Item->IsProgramRunning)
                    {
                        Update(*Item);
                    }
                }
            }
        }

        int64 NowMs() const { return PlatformTime::NowNanoseconds() / NsPerMs; }

        /** The time between two calls of Pump. */
        int64 PumpNs = NsPerMs / 2;

    private:
        void Update(Node& t_Node)
        {
            t_Node.Driver->Pump();
            const int64 Now = m_Clock.Clock().Now();
            if (!t_Node.IsGameRunning || Now < t_Node.NextStepNs)
            {
                return;
            }
            t_Node.NextStepNs = Now + t_Node.StepNs;
            t_Node.Driver->Receive();
            NetEvent Event;
            while (t_Node.Driver->PollEvent(Event))
            {
                t_Node.Events.push_back(Event);
            }
            if (t_Node.OnStep)
            {
                t_Node.OnStep();
            }
            t_Node.Driver->Send();
            t_Node.Driver->Pump();
        }

        PlatformTime::ScopedVirtualClock m_Clock{1'000 * NsPerMs};
        std::shared_ptr<LoopbackNetwork> m_Network = std::make_shared<LoopbackNetwork>();
        std::vector<std::unique_ptr<Node>> m_Nodes;
    };
} // namespace Fling::NetTest
