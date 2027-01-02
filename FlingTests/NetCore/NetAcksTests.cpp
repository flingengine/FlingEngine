#include "MathUtils.h"
#include "NetAcks.h"
#include "NetPacket.h"
#include "SimRandom.h"

#include <algorithm>
#include <array>
#include <catch2/catch_all.hpp>
#include <map>
#include <random>
#include <set>
#include <vector>

using namespace Fling;

namespace
{
    constexpr int64 Ms = 1'000'000;

    /** The header that a receiver would send. */
    NetPacketHeader AcksOf(NetReceiveWindow& t_Window, const int64 t_NowNs = 0)
    {
        NetPacketHeader Header;
        t_Window.FillAcks(Header, t_NowNs);
        t_Window.OnAcksSent();
        return Header;
    }

    bool Receive(NetReceiveWindow& t_Window, const uint64 t_Sequence, const int64 t_NowNs = 0)
    {
        const std::optional<uint64> Full = t_Window.Check(static_cast<uint32>(t_Sequence));
        if (Full.has_value())
        {
            CHECK(*Full == t_Sequence);
            t_Window.Record(*Full, t_NowNs);
        }
        return Full.has_value();
    }
} // namespace

TEST_CASE("The packet header", "[NetCore][NetAcks]")
{
    NetPacketHeader Header;
    Header.Type = NetPacketType::Payload;
    Header.ConnectionId = 0x1122334455667788ull;
    Header.Sequence = 0x778899AA;
    Header.Ack = 0x99AABBCC;
    Header.AckBits = 0xDDEEFF0011223344ull;
    Header.AckDelay = 0x5566;
    std::array<uint8, MaxPacketBytes + 1> Buffer{};
    BitWriter Out(Buffer);
    Header.Write(Out);
    REQUIRE(Out.BitCount() == PacketHeaderBytes * 8);
    CHECK(MaxPacketDataBytes == 1157);
    // Little-endian, after the type
    CHECK(Buffer[1] == 0x88);
    CHECK(Buffer[9] == 0xAA);

    const std::optional<NetPacketHeader> Read = NetPacketHeader::Read(Out.Written());
    REQUIRE(Read.has_value());
    CHECK(Read->Type == Header.Type);
    CHECK(Read->ConnectionId == Header.ConnectionId);
    CHECK(Read->Sequence == Header.Sequence);
    CHECK(Read->Ack == Header.Ack);
    CHECK(Read->AckBits == Header.AckBits);
    CHECK(Read->AckDelay == Header.AckDelay);

    CHECK_FALSE(NetPacketHeader::Read(Out.Written().first(PacketHeaderBytes - 1)).has_value());
    CHECK_FALSE(NetPacketHeader::Read({}).has_value());
    CHECK(NetPacketHeader::Read(std::span(Buffer).first(MaxPacketBytes)).has_value());
    CHECK_FALSE(NetPacketHeader::Read(Buffer).has_value());
    for (const uint8 Type : {0, 1, 5, 9, 255})
    {
        Buffer[0] = Type;
        CHECK_FALSE(NetPacketHeader::Read(Out.Written()).has_value());
    }
}

TEST_CASE("The low bits of a sequence become the full one", "[NetCore][NetAcks]")
{
    const auto Expand16 = [](const uint32 t_Wire, const uint64 t_Near)
    {
        return ExpandSequence(static_cast<uint16>(t_Wire), t_Near);
    };
    CHECK(Expand16(5, 3) == 5);
    CHECK(Expand16(3, 5) == 3);
    CHECK(Expand16(0, 0xFFFF) == 0x10000);
    CHECK(Expand16(0xFFFF, 0x10000) == 0xFFFF);
    CHECK(Expand16(1, 0x5FFFE) == 0x60001);
    CHECK(Expand16(0xFFFE, 0x60001) == 0x5FFFE);
    // Before the first packet
    CHECK(Expand16(0, 0) == 0);
    CHECK(Expand16(0xFFFF, 3) == 0);

    CHECK(ExpandSequence(uint32{50'000}, 3) == 50'000);
    CHECK(ExpandSequence(uint32{2}, 0xFFFFFFFFull) == 0x100000002ull);
    CHECK(ExpandSequence(0xFFFFFFFEu, 0x100000001ull) == 0xFFFFFFFEull);
    CHECK(ExpandSequence(0xFFFFFFFFu, 3) == 0);
}

TEST_CASE("The receive window refuses old and repeated packets", "[NetCore][NetAcks]")
{
    NetReceiveWindow Window;
    CHECK(AcksOf(Window).Ack == 0);
    CHECK(AcksOf(Window).AckBits == 0);

    CHECK(Receive(Window, 1));
    CHECK_FALSE(Receive(Window, 1));
    CHECK(Receive(Window, 4));
    CHECK(Receive(Window, 2));
    CHECK_FALSE(Receive(Window, 2));
    CHECK(AcksOf(Window).Ack == 4);
    // 3 is missing
    CHECK(AcksOf(Window).AckBits == 0b110);

    CHECK(Receive(Window, 300));
    CHECK(AcksOf(Window).AckBits == 0);
    // 173 is the oldest that is taken. 172 also has the slot of 300
    CHECK_FALSE(Receive(Window, 172));
    CHECK(Receive(Window, 173));
    CHECK_FALSE(Receive(Window, 173));
    CHECK(Receive(Window, 299));
    CHECK(Receive(Window, 236));
    CHECK(AcksOf(Window).AckBits == (uint64{1} | uint64{1} << 63));

    SECTION("over the end of 16 bits")
    {
        for (uint64 Sequence = 301; Sequence < 200000; Sequence += 1 + Sequence % 3)
        {
            REQUIRE(Receive(Window, Sequence));
            REQUIRE_FALSE(Receive(Window, Sequence));
        }
    }

    SECTION("over the end of 32 bits")
    {
        REQUIRE(Receive(Window, 0x7FFF'FFFF));
        for (uint64 Sequence = 0xFFFF'FF00; Sequence < 0x1'0000'0100; Sequence += 1 + Sequence % 3)
        {
            REQUIRE(Receive(Window, Sequence));
            REQUIRE_FALSE(Receive(Window, Sequence));
        }
        CHECK(AcksOf(Window).Ack < 0x100);
    }

    SECTION("the delay of the newest one, and when an ack must go")
    {
        CHECK(Receive(Window, 301, 50 * Ms));
        CHECK(Receive(Window, 298, 60 * Ms));
        CHECK(AcksOf(Window, 62 * Ms).AckDelay == 1200);
        CHECK(AcksOf(Window, 10'000 * Ms).AckDelay == NetPacketHeader::MaxAckDelay);

        for (uint32 Count = 1; Count < NetReceiveWindow::MaxUnacked; ++Count)
        {
            Receive(Window, 301 + Count);
        }
        CHECK_FALSE(Window.MustAckNow());
        Receive(Window, 400);
        CHECK(Window.MustAckNow());
        AcksOf(Window);
        CHECK_FALSE(Window.MustAckNow());
    }
}

TEST_CASE("The send window says what became of each packet", "[NetCore][NetAcks]")
{
    NetSendWindow Window;
    NetSendWindow::Result Result;
    NetPacketHeader Header;

    SECTION("three newer acks make a loss, and a late ack changes nothing")
    {
        for (PacketId Id = 1; Id <= 5; ++Id)
        {
            CHECK(Window.Add(Id * 10, 100, 0) == Id);
        }
        Header.Ack = 3;
        Header.AckBits = 0b01;
        REQUIRE(Window.ReadAcks(Header, 0, Result));
        CHECK(Result.Delivered == std::vector<PacketId>{30, 20});
        CHECK(Result.Lost.empty());
        CHECK(Result.DeliveredBytes == 200);

        Result.Clear();
        Header.Ack = 4;
        Header.AckBits = 0b011;
        REQUIRE(Window.ReadAcks(Header, 0, Result));
        CHECK(Result.Delivered == std::vector<PacketId>{40});
        CHECK(Result.Lost == std::vector<PacketId>{10});

        Result.Clear();
        Header.AckBits = 0b111;
        REQUIRE(Window.ReadAcks(Header, 0, Result));
        CHECK(Result.Delivered.empty());
        CHECK(Result.Lost.empty());

        Window.LoseAll(Result);
        CHECK(Result.Lost == std::vector<PacketId>{50});
        Window.LoseAll(Result);
        CHECK(Result.LostCount == 1);
        CHECK(Window.Add(60, 0, 0) == 6);
    }

    SECTION("a packet with no id is counted, and not reported")
    {
        Window.Add(0, 40, 0);
        Header.Ack = 1;
        REQUIRE(Window.ReadAcks(Header, 0, Result));
        CHECK(Result.Delivered.empty());
        CHECK(Result.DeliveredCount == 1);
    }

    SECTION("an ack of something that was not sent is refused")
    {
        Header.Ack = 1;
        CHECK_FALSE(Window.ReadAcks(Header, 0, Result));
        Window.Add(1, 0, 0);
        Window.Add(2, 0, 0);
        Header.Ack = 3;
        CHECK_FALSE(Window.ReadAcks(Header, 0, Result));
        Header.Ack = 40000;
        CHECK_FALSE(Window.ReadAcks(Header, 0, Result));
        // The packet 0 is in the bits
        Header.Ack = 2;
        Header.AckBits = 0b11;
        CHECK_FALSE(Window.ReadAcks(Header, 0, Result));
        Header.Ack = 0;
        Header.AckBits = 1;
        CHECK_FALSE(Window.ReadAcks(Header, 0, Result));
        CHECK(Result.DeliveredCount == 0);
        Header.AckBits = 0;
        CHECK(Window.ReadAcks(Header, 0, Result));
        CHECK(Result.DeliveredCount == 0);
    }

    SECTION("the round trip time")
    {
        Window.Add(1, 0, 100 * Ms);
        Window.Add(2, 0, 110 * Ms);
        Window.Add(3, 0, 120 * Ms);
        Header.Ack = 1;
        Header.AckDelay = 500;
        REQUIRE(Window.ReadAcks(Header, 145 * Ms, Result));
        CHECK(Result.RoundTripNs == 40 * Ms);
        // The same ack again gives none, and neither does one with the largest delay
        Result.Clear();
        REQUIRE(Window.ReadAcks(Header, 150 * Ms, Result));
        CHECK_FALSE(Result.RoundTripNs.has_value());
        Header.Ack = 2;
        Header.AckDelay = NetPacketHeader::MaxAckDelay;
        REQUIRE(Window.ReadAcks(Header, 800 * Ms, Result));
        CHECK_FALSE(Result.RoundTripNs.has_value());
        // A delay that is longer than the round trip is a lie
        Header.Ack = 3;
        Header.AckDelay = 50000;
        REQUIRE(Window.ReadAcks(Header, 200 * Ms, Result));
        CHECK(Result.RoundTripNs == 0);
    }
}

TEST_CASE("Each packet is reported exactly once", "[NetCore][NetAcks]")
{
    // Both ways lose, repeat and reorder packets, over the end of the 16 bits
    SimRandom Random(9, SimRandom::StreamOf("NetAcksTests"));
    NetSendWindow Sender;
    NetReceiveWindow Receiver;
    NetSendWindow::Result Result;
    std::multimap<int64, uint64> Going;
    std::multimap<int64, NetPacketHeader> Coming;
    std::set<uint64> Arrived;
    std::map<PacketId, bool> Reported;
    constexpr int64 Count = 100000;
    uint32 Twice = 0;
    uint32 FalseDelivery = 0;

    for (int64 Now = 1; Now <= Count + 1000; ++Now)
    {
        if (Now <= Count)
        {
            REQUIRE_FALSE(Sender.IsFull());
            const uint64 Sequence = Sender.Add(static_cast<PacketId>(Now), 10, Now);
            const int32 Copies = Random.RangeInclusive(1, 10) <= 3 ? 0 : Random.RangeInclusive(1, 10) == 1 ? 2 : 1;
            for (int32 Copy = 0; Copy < Copies; ++Copy)
            {
                Going.emplace(Now + Random.RangeInclusive(5, 12), Sequence);
            }
        }
        for (; !Going.empty() && Going.begin()->first <= Now; Going.erase(Going.begin()))
        {
            const std::optional<uint64> Full = Receiver.Check(static_cast<uint32>(Going.begin()->second));
            if (Full.has_value())
            {
                REQUIRE(*Full == Going.begin()->second);
                REQUIRE(Arrived.insert(*Full).second);
                Receiver.Record(*Full, Now);
            }
        }
        if (Now % 3 == 0 && Random.RangeInclusive(1, 10) > 3)
        {
            Coming.emplace(Now + Random.RangeInclusive(5, 12), AcksOf(Receiver, Now));
        }
        for (; !Coming.empty() && Coming.begin()->first <= Now; Coming.erase(Coming.begin()))
        {
            Result.Clear();
            REQUIRE(Sender.ReadAcks(Coming.begin()->second, Now, Result));
            for (const PacketId Id : Result.Delivered)
            {
                Twice += !Reported.emplace(Id, true).second;
                FalseDelivery += !Arrived.contains(Id);
            }
            for (const PacketId Id : Result.Lost)
            {
                Twice += !Reported.emplace(Id, false).second;
            }
        }
    }
    Result.Clear();
    Sender.LoseAll(Result);
    for (const PacketId Id : Result.Lost)
    {
        Twice += !Reported.emplace(Id, false).second;
    }
    CHECK(Twice == 0);
    CHECK(FalseDelivery == 0);
    CHECK(Reported.size() == static_cast<std::size_t>(Count));
    CHECK(std::ranges::count_if(Reported, [](const auto& t_Item) { return t_Item.second; }) > Count / 2);
}

TEST_CASE("The ping follows its samples", "[NetCore][NetAcks]")
{
    NetPing Ping;
    CHECK_FALSE(Ping.HasSample());
    CHECK(Ping.LowestNs() == 0);
    Ping.Add(80 * Ms, 0);
    CHECK(Ping.PingNs() == 80 * Ms);
    CHECK(Ping.JitterNs() == 0);
    Ping.Add(160 * Ms, 100 * Ms);
    CHECK(Ping.PingNs() == 90 * Ms);
    CHECK(Ping.JitterNs() == 20 * Ms);
    CHECK(Ping.LowestNs() == 80 * Ms);
    // A queue that fills slowly is not jitter, also when the ping is far behind it
    NetPing Queue;
    for (int64 Count = 0; Count < 100; ++Count)
    {
        Queue.Add((40 + 4 * Count) * Ms, Count * 30 * Ms);
    }
    CHECK(Queue.JitterNs() < 5 * Ms);

    // The low one is forgotten after 10 to 15 s
    for (int64 Second = 1; Second <= 9; ++Second)
    {
        Ping.Add(100 * Ms, Second * 1000 * Ms);
    }
    CHECK(Ping.LowestNs() == 80 * Ms);
    Ping.Add(100 * Ms, 15'000 * Ms);
    CHECK(Ping.LowestNs() == 100 * Ms);
    Ping.Add(300 * Ms, 60'000 * Ms);
    CHECK(Ping.LowestNs() == 300 * Ms);
}

TEST_CASE("The ack bits name each of the last packets that arrived", "[NetCore][NetAcks]")
{
    std::mt19937 Random(3);
    uint32 Wrong = 0;
    for (uint32 Round = 0; Round < 200; ++Round)
    {
        NetReceiveWindow Window;
        std::set<uint64> Arrived;
        uint64 Next = 1;
        if (Round % 4 == 0)
        {
            // The 32 bits of the packet go round soon
            Next = (uint64{1} << 32) - 100;
            Window.Record(Next, 0);
            Arrived.insert(Next);
            ++Next;
        }
        for (uint32 Step = 0; Step < 300; ++Step)
        {
            // Mostly the next one. Sometimes a gap, around the 64 that an ack has, or a late one
            const uint32 Kind = Random() % 16;
            uint64 Sequence = Next;
            if (Kind == 0)
            {
                Sequence += Random() % 140;
            }
            else if (Kind < 5)
            {
                Sequence -= Math::Min<uint64>(Next - 1, Random() % 80);
            }
            if (Window.Check(static_cast<uint32>(Sequence)) != Sequence)
            {
                continue;
            }
            Window.Record(Sequence, 0);
            Arrived.insert(Sequence);
            Next = Math::Max(Next, Sequence + 1);

            NetPacketHeader Header;
            Window.FillAcks(Header, 0);
            uint64 Expected = 0;
            for (uint64 Bit = 0; Bit < 64 && Bit + 1 < *Arrived.rbegin(); ++Bit)
            {
                Expected |= uint64{Arrived.contains(*Arrived.rbegin() - 1 - Bit)} << Bit;
            }
            Wrong += Header.AckBits != Expected || Header.Ack != static_cast<uint32>(*Arrived.rbegin()) ? 1 : 0;
        }
    }
    CHECK(Wrong == 0);
}
