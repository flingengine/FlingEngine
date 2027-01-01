#include "BulkStream.h"
#include "MessageStream.h"
#include "NetNameTable.h"
#include "NetPacket.h"
#include "NetSendBudget.h"
#include "NetSerializer.h"
#include "SimRandom.h"
#include "SipHash.h"

#include <algorithm>
#include <array>
#include <bit>
#include <catch2/catch_all.hpp>
#include <map>
#include <memory>
#include <numeric>
#include <vector>

using namespace Fling;

namespace
{
    constexpr int64 Ms = 1'000'000;

    /** The bytes of one Write, or nothing. */
    std::vector<uint8> WriteOnce(NetStream& t_Stream,
                                 const PacketId t_Packet,
                                 const int64 t_NowNs,
                                 std::size_t& t_OutBits,
                                 const std::size_t t_Space = MaxPacketDataBytes)
    {
        std::vector<uint8> Bytes(t_Space);
        BitWriter Out(Bytes);
        NetWriteInfo Info;
        Info.Packet = t_Packet;
        Info.NowNs = t_NowNs;
        Info.PingNs = 50 * Ms;
        t_Stream.Write(Out, Info);
        REQUIRE_FALSE(Out.HasOverflowed());
        t_OutBits = Out.BitCount();
        Bytes.resize(Out.Written().size());
        return Bytes;
    }

    bool ReadAll(NetStream& t_Stream,
                 const std::span<const uint8> t_Bytes,
                 const std::size_t t_Bits,
                 const uint64 t_Sequence = 1)
    {
        BitReader In(t_Bytes, t_Bits);
        return t_Stream.Read(In, t_Sequence) && !In.HasFailed() && In.BitsLeft() == 0;
    }

    /** One piece of a split message, as MessageStream writes it for one channel. */
    bool ReadPiece(MessageStream& t_Stream,
                   const uint16 t_Id,
                   const uint32 t_Count,
                   const uint32 t_Piece,
                   const uint32 t_LastSize = 1)
    {
        std::vector<uint8> Bytes(400);
        BitWriter Out(Bytes);
        Out.Bits(t_Id, 16);
        Out.Bits(1, 1);
        Out.Bits(t_Count - 1, 6);
        Out.Bits(t_Piece, 6);
        const bool IsLast = t_Piece + 1 == t_Count;
        if (IsLast)
        {
            Out.Bits(t_LastSize, 9);
        }
        for (uint32 Index = 0; Index < (IsLast ? t_LastSize : MessageStream::PieceBytes); ++Index)
        {
            Out.Bits(1, 8);
        }
        return ReadAll(t_Stream, Out.Written(), Out.BitCount());
    }

    /** One block of a BulkStream with the default limit, which needs 25 bits for a size. */
    bool
    ReadBlock(BulkStream& t_Stream, const uint16 t_Id, const uint32 t_Size, const uint32 t_Block, const uint32 t_Bytes)
    {
        std::vector<uint8> Bytes(600);
        BitWriter Out(Bytes);
        const uint32 Count = Math::Max<uint32>(1, (t_Size + BulkStream::BlockBytes - 1) / BulkStream::BlockBytes);
        Out.Bits(t_Id, 16);
        Out.Bits(t_Size, 25);
        Out.Bits(t_Block, static_cast<uint32>(std::bit_width(Count - 1)));
        for (uint32 Index = 0; Index < t_Bytes; ++Index)
        {
            Out.Bits(1, 8);
        }
        return ReadAll(t_Stream, Out.Written(), Out.BitCount());
    }
} // namespace

TEST_CASE("SipHash gives the numbers of its authors", "[NetCore][NetStream]")
{
    const SipKey Key = {0x0706050403020100ull, 0x0F0E0D0C0B0A0908ull};
    std::array<uint8, 15> Bytes;
    std::iota(Bytes.begin(), Bytes.end(), uint8{0});
    CHECK(SipHash(Key, {}) == 0x726FDB47DD0E0E31ull);
    CHECK(SipHash(Key, Bytes) == 0xA129CA6149BE45E5ull);
    CHECK(SipHash({0, 0}, Bytes) != SipHash(Key, Bytes));
}

TEST_CASE("The send budget follows the network", "[NetCore][NetStream]")
{
    NetSettings Settings;
    REQUIRE(Settings.Check().empty());
    int64 Now = 1000 * Ms;
    NetSendBudget Budget(Settings, Now);
    NetPing Ping;
    NetSendWindow::Result Acks;
    const uint32 Start = Budget.BytesPerSecond();
    CHECK(Start == Settings.StartBytesPerSecond);

    // One second, in steps that are not whole bytes
    int64 Earned = 0;
    for (uint32 Count = 0; Count < 3000; ++Count)
    {
        Now += 1'000'000'000 / 3000;
        Earned += Budget.Earn(Now);
    }
    CHECK(Earned >= Start - 12);
    CHECK(Earned <= Start);
    CHECK(Budget.Earn(Now) == 0);
    Now += 60'000 * Ms;
    CHECK(Budget.Earn(Now) == Start);

    const auto Step = [&](const uint32 t_Delivered, const uint32 t_Lost, const int64 t_PingMs, const uint32 t_Sent)
    {
        Now += 400 * Ms;
        Ping.Add(t_PingMs * Ms, Now);
        Acks.Clear();
        Acks.DeliveredCount = t_Delivered;
        Acks.LostCount = t_Lost;
        Budget.OnSent(t_Sent);
        Budget.OnAcks(Acks, Ping, Now);
        return Budget.BytesPerSecond();
    };
    Step(20, 0, 40, 1'000'000);
    uint32 Rate = Budget.BytesPerSecond();
    CHECK(Step(20, 0, 40, 1'000'000) == Rate + MaxPacketBytes);
    Rate = Budget.BytesPerSecond();
    // Not used, so it proves nothing
    CHECK(Step(20, 0, 40, 100) == Rate);
    // Bad luck with a few packets changes nothing. But it does not grow on them
    CHECK(Step(17, 3, 40, 1'000'000) == Rate + MaxPacketBytes);
    Rate = Budget.BytesPerSecond();
    // The 100 packets of before are full with the first of these. Then 100 packets with 10% loss, which some networks
    // have all the time
    for (uint32 Count = 0; Count < 6; ++Count)
    {
        Step(18, 2, 40, 1'000'000);
    }
    CHECK(Budget.BytesPerSecond() == Rate + 6 * MaxPacketBytes);
    // 15% is too much, which takes 100 packets to know. It does not grow on the way
    Rate = Budget.BytesPerSecond();
    for (uint32 Count = 0; Count < 4; ++Count)
    {
        CHECK(Step(17, 3, 40, 1'000'000) == Rate);
    }
    CHECK(Step(17, 3, 40, 1'000'000) == Rate - Rate / 3);
    Rate = Budget.BytesPerSecond();
    // It does not grow either until 20 packets say that it is better
    CHECK(Step(19, 0, 40, 1'000'000) == Rate);
    CHECK(Step(19, 0, 40, 1'000'000) == Rate + MaxPacketBytes);
    for (uint32 Count = 0; Count < 4; ++Count)
    {
        Step(20, 0, 40, 100);
    }
    Rate = Budget.BytesPerSecond();
    // Half of the packets lost shows at once, but not with 9 of them
    CHECK(Step(4, 5, 40, 100) == Rate);
    CHECK(Step(5, 6, 40, 100) == Rate - Rate / 3);
    Step(20, 0, 40, 100);
    Rate = Budget.BytesPerSecond();
    // A queue that fills
    for (int64 PingMs = 40; PingMs < 300; PingMs += 10)
    {
        Step(20, 0, PingMs, 100);
    }
    for (uint32 Count = 0; Count < 10; ++Count)
    {
        Step(20, 0, 300, 100);
    }
    CHECK(Budget.BytesPerSecond() < Rate);
    for (uint32 Count = 0; Count < 20; ++Count)
    {
        Step(0, 20, 300, 0);
    }
    CHECK(Budget.BytesPerSecond() == Settings.MinBytesPerSecond);
    for (uint32 Count = 0; Count < 500; ++Count)
    {
        Step(20, 0, 40, 1'000'000);
    }
    CHECK(Budget.BytesPerSecond() == Settings.MaxBytesPerSecond);
    Budget.Reset();
    CHECK(Budget.BytesPerSecond() == Start);
}

TEST_CASE("A writer copies what another one wrote", "[NetCore][NetStream]")
{
    for (uint32 Before = 0; Before < 9; ++Before)
    {
        for (uint32 Count = 0; Count < 30; ++Count)
        {
            std::array<uint8, 8> PartBytes{};
            BitWriter Part(PartBytes);
            Part.Bits(0x2BADF00D, Count);
            std::array<uint8, 8> Bytes{};
            BitWriter Out(Bytes);
            Out.Bits(0x155, Before);
            Out.Append(Part);
            Out.Bits(5, 3);
            BitReader In(Out.Written(), Out.BitCount());
            CHECK(In.Bits(Before) == (0x155u & ((1u << Before) - 1)));
            CHECK(In.Bits(Count) == (0x2BADF00Du & ((1u << Count) - 1)));
            CHECK(In.Bits(3) == 5);
            CHECK(In.BitsLeft() == 0);
        }
    }
    std::array<uint8, 2> Small{};
    std::array<uint8, 2> Large{};
    BitWriter Out(std::span<uint8>(Small).first(1));
    BitWriter Part(Large);
    Part.Bits(0, 9);
    Out.Append(Part);
    CHECK(Out.HasOverflowed());
}

TEST_CASE("A message channel has limits", "[NetCore][NetStream]")
{
    MessageStream Sender({NetChannelMode::ReliableOrdered, NetChannelMode::Unreliable});
    const std::vector<uint8> Small(10);
    CHECK_FALSE(Sender.Send(2, Small));
    CHECK_FALSE(Sender.Send(0, std::vector<uint8>(MessageStream::MaxMessageBytes + 1)));

    SECTION("in messages")
    {
        for (uint32 Count = 0; Count < MessageStream::MaxWaiting; ++Count)
        {
            REQUIRE(Sender.Send(0, Small));
        }
        CHECK_FALSE(Sender.Send(0, Small));
        CHECK(Sender.WaitingCount(0) == MessageStream::MaxWaiting);
        // It drops the old ones
        for (uint32 Count = 0; Count < 2 * MessageStream::MaxWaiting; ++Count)
        {
            CHECK(Sender.Send(1, Small));
        }
    }

    SECTION("in bytes")
    {
        for (uint32 Count = 0; Count < MessageStream::MaxWaitingBytes / MessageStream::MaxMessageBytes; ++Count)
        {
            REQUIRE(Sender.Send(0, std::vector<uint8>(MessageStream::MaxMessageBytes)));
        }
        CHECK_FALSE(Sender.Send(0, Small));
    }

    SECTION("an empty message arrives too")
    {
        MessageStream Receiver({NetChannelMode::ReliableOrdered, NetChannelMode::Unreliable});
        REQUIRE(Sender.Send(0, {}));
        std::size_t Bits = 0;
        const std::vector<uint8> Bytes = WriteOnce(Sender, 1, 0, Bits);
        REQUIRE(ReadAll(Receiver, Bytes, Bits));
        NetMessage Message;
        REQUIRE(Receiver.Poll(Message));
        CHECK(Message.Bytes.empty());
        CHECK_FALSE(Receiver.Poll(Message));
        // The same packet again
        REQUIRE(ReadAll(Receiver, Bytes, Bits));
        CHECK_FALSE(Receiver.Poll(Message));
    }
}

TEST_CASE("A reliable message goes again when it must", "[NetCore][NetStream]")
{
    MessageStream Sender({NetChannelMode::ReliableOrdered});
    REQUIRE(Sender.Send(0, std::vector<uint8>(10)));
    std::size_t Bits = 0;
    WriteOnce(Sender, 1, 0, Bits);
    CHECK(Bits > 0);
    const int64 Resend = NetPiece::ResendNs(50 * Ms, 100 * Ms);
    WriteOnce(Sender, 2, Resend - 1, Bits);
    CHECK(Bits == 0);
    WriteOnce(Sender, 3, Resend, Bits);
    CHECK(Bits > 0);
    // Packet 3 has it too, so the loss of 1 changes nothing
    Sender.OnLost(1);
    WriteOnce(Sender, 4, Resend + 1, Bits);
    CHECK(Bits == 0);
    Sender.OnLost(3);
    WriteOnce(Sender, 5, Resend + 2, Bits);
    CHECK(Bits > 0);
    CHECK(Sender.WaitingCount(0) == 1);
    Sender.OnDelivered(5);
    CHECK(Sender.WaitingCount(0) == 0);
    WriteOnce(Sender, 6, 100 * Resend, Bits);
    CHECK(Bits == 0);
}

TEST_CASE("A message goes on in a small space", "[NetCore][NetStream]")
{
    MessageStream Sender({NetChannelMode::ReliableOrdered});
    MessageStream Receiver({NetChannelMode::ReliableOrdered});
    std::vector<uint8> Bytes(MessageStream::MaxMessageBytes);
    std::iota(Bytes.begin(), Bytes.end(), uint8{0});
    REQUIRE(Sender.Send(0, Bytes));
    for (PacketId Packet = 1; Packet <= MessageStream::MaxPieces; ++Packet)
    {
        std::size_t Bits = 0;
        const std::vector<uint8> Part = WriteOnce(Sender, Packet, 0, Bits, MessageStream::PieceBytes + 8);
        REQUIRE(Bits > 0);
        REQUIRE(ReadAll(Receiver, Part, Bits));
    }
    NetMessage Message;
    REQUIRE(Receiver.Poll(Message));
    CHECK(Message.Bytes == Bytes);
}

TEST_CASE("A message stream refuses what no correct build sends", "[NetCore][NetStream]")
{
    MessageStream Receiver({NetChannelMode::ReliableOrdered});
    // Before the first message
    CHECK_FALSE(ReadPiece(Receiver, 0, 2, 0));
    CHECK_FALSE(ReadPiece(Receiver, 0xFFFF, 2, 0));
    // A split message with one piece, a piece after the last one, and sizes that no last piece has
    CHECK_FALSE(ReadPiece(Receiver, 1, 1, 0));
    CHECK_FALSE(ReadPiece(Receiver, 1, 2, 3));
    CHECK_FALSE(ReadPiece(Receiver, 1, 2, 1, 0));
    CHECK_FALSE(ReadPiece(Receiver, 1, 2, 1, 257));
    // Further ahead than the sender may go
    CHECK_FALSE(ReadPiece(Receiver, 1 + MessageStream::MaxWaiting, 2, 0));
    CHECK(ReadPiece(Receiver, MessageStream::MaxWaiting, 2, 0));
    // Another count for the same message
    CHECK_FALSE(ReadPiece(Receiver, MessageStream::MaxWaiting, 3, 0));
    // More bytes than the sender may have on the way: 2 pieces are taken, and 15 x 64
    for (uint16 Id = 2; Id < 17; ++Id)
    {
        CHECK(ReadPiece(Receiver, Id, 64, 0));
    }
    CHECK_FALSE(ReadPiece(Receiver, 17, 64, 0));
    CHECK(ReadPiece(Receiver, 17, 62, 0));
    CHECK_FALSE(ReadPiece(Receiver, 18, 2, 0));
}

TEST_CASE("A bulk stream refuses what no correct build sends", "[NetCore][NetStream]")
{
    BulkStream Receiver;
    CHECK_FALSE(ReadBlock(Receiver, 0, 10, 0, 10));
    CHECK_FALSE(ReadBlock(Receiver, 2, 10, 0, 10));
    CHECK_FALSE(ReadBlock(Receiver, 1, BulkStream::DefaultMaxBytes + 1, 0, 512));
    CHECK_FALSE(ReadBlock(Receiver, 1, 513, 1, 2));
    CHECK_FALSE(ReadBlock(Receiver, 1, 3 * 512, 3, 512));
    CHECK_FALSE(ReadBlock(Receiver, 1, BulkStream::DefaultMaxBytes, BulkStream::WindowBlocks, 512));

    BulkStream Other;
    std::vector<uint8> Payload;
    CHECK(ReadBlock(Other, 1, 513, 1, 1));
    CHECK(Other.ExpectedBytes() == 513);
    CHECK(Other.ReceivedBytes() == 0);
    // Another size for the same payload
    CHECK_FALSE(ReadBlock(Other, 1, 514, 0, 512));
    CHECK_FALSE(Other.Poll(Payload));
    CHECK(ReadBlock(Other, 1, 513, 0, 512));
    REQUIRE(Other.Poll(Payload));
    CHECK(Payload == std::vector<uint8>(513, 1));
    // It comes again, and then the next one, which is empty
    CHECK(ReadBlock(Other, 1, 513, 0, 512));
    CHECK_FALSE(Other.Poll(Payload));
    CHECK(ReadBlock(Other, 2, 0, 0, 0));
    REQUIRE(Other.Poll(Payload));
    CHECK(Payload.empty());

    BulkStream Sender(1000);
    CHECK_FALSE(Sender.Send(std::vector<uint8>(1001)));
    CHECK(Sender.Send(std::vector<uint8>(1000)));
}

TEST_CASE("A bulk stream sends a lost block again at once", "[NetCore][NetStream]")
{
    BulkStream Sender;
    BulkStream Receiver;
    std::vector<uint8> Payload(3000);
    std::iota(Payload.begin(), Payload.end(), uint8{0});
    REQUIRE(Sender.Send(Payload));
    std::array<std::vector<uint8>, 4> Packets;
    std::array<std::size_t, 4> Bits{};
    // Two blocks in each
    for (std::size_t Packet = 1; Packet <= 3; ++Packet)
    {
        Packets[Packet] = WriteOnce(Sender, Packet, 0, Bits[Packet]);
        REQUIRE(Bits[Packet] > 0);
    }
    std::size_t Rest = 0;
    WriteOnce(Sender, 4, 0, Rest);
    REQUIRE(Rest == 0);
    REQUIRE(ReadAll(Receiver, Packets[1], Bits[1]));
    REQUIRE(ReadAll(Receiver, Packets[3], Bits[3]));
    CHECK(Receiver.ReceivedBytes() == 1024);
    Sender.OnDelivered(1);
    Sender.OnDelivered(3);
    Sender.OnLost(2);
    const std::vector<uint8> Again = WriteOnce(Sender, 5, 0, Rest);
    CHECK(Rest == Bits[2]);
    CHECK(Again == Packets[2]);
    REQUIRE(ReadAll(Receiver, Again, Rest));
    std::vector<uint8> Arrived;
    REQUIRE(Receiver.Poll(Arrived));
    CHECK(Arrived == Payload);
    CHECK(Sender.WaitingCount() == 1);
    Sender.OnDelivered(5);
    CHECK(Sender.WaitingCount() == 0);
}

TEST_CASE("The ids of messages and payloads go over the end of 16 bits", "[NetCore][NetStream]")
{
    MessageStream Sender(
        {NetChannelMode::ReliableOrdered, NetChannelMode::ReliableUnordered, NetChannelMode::Unreliable});
    MessageStream Receiver(
        {NetChannelMode::ReliableOrdered, NetChannelMode::ReliableUnordered, NetChannelMode::Unreliable});
    BulkStream BulkSender;
    BulkStream BulkReceiver;
    uint32 Wrong = 0;
    for (uint32 Number = 1; Number <= 140'000; ++Number)
    {
        const std::array<uint8, 3> Bytes = {
            static_cast<uint8>(Number), static_cast<uint8>(Number >> 8), static_cast<uint8>(Number >> 16)};
        for (uint32 Channel = 0; Channel < 3; ++Channel)
        {
            Wrong += Sender.Send(Channel, Bytes) ? 0 : 1;
        }
        Wrong += BulkSender.Send({Bytes.begin(), Bytes.end()}) ? 0 : 1;
        std::size_t Bits = 0;
        const std::vector<uint8> Part = WriteOnce(Sender, Number, Number, Bits, 64);
        Wrong += ReadAll(Receiver, Part, Bits, Number) ? 0 : 1;
        const std::vector<uint8> BulkPart = WriteOnce(BulkSender, Number, Number, Bits, 64);
        Wrong += ReadAll(BulkReceiver, BulkPart, Bits, Number) ? 0 : 1;
        Sender.OnDelivered(Number);
        BulkSender.OnDelivered(Number);
        NetMessage Message;
        for (uint32 Channel = 0; Channel < 3; ++Channel)
        {
            Wrong += Receiver.Poll(Message) && Message.Channel == Channel && std::ranges::equal(Message.Bytes, Bytes)
                         ? 0
                         : 1;
        }
        std::vector<uint8> Payload;
        Wrong += BulkReceiver.Poll(Payload) && std::ranges::equal(Payload, Bytes) ? 0 : 1;
    }
    CHECK(Wrong == 0);
}

TEST_CASE("An unreliable channel goes on after any number of lost messages", "[NetCore][NetStream]")
{
    MessageStream Sender({NetChannelMode::Unreliable});
    MessageStream Receiver({NetChannelMode::Unreliable});
    PacketId Packet = 0;
    for (const uint32 Lost : {0u, 1u, 32'760u, 33'000u, 40'000u, 65'000u, 70'000u, 200'000u})
    {
        std::size_t Bits = 0;
        for (uint32 Count = 0; Count < Lost; ++Count)
        {
            REQUIRE(Sender.Send(0, {}));
            WriteOnce(Sender, ++Packet, 0, Bits, 16);
        }
        const std::array<uint8, 1> Bytes = {static_cast<uint8>(Lost)};
        REQUIRE(Sender.Send(0, Bytes));
        const std::vector<uint8> Old = WriteOnce(Sender, ++Packet, 0, Bits, 16);
        const uint64 OldSequence = Packet;
        REQUIRE(Sender.Send(0, {}));
        const std::vector<uint8> New = WriteOnce(Sender, ++Packet, 0, Bits, 16);
        NetMessage Message;
        if (Lost % 2 == 0)
        {
            REQUIRE(ReadAll(Receiver, Old, Bits + 8, OldSequence));
            REQUIRE(Receiver.Poll(Message));
            CHECK(Message.Bytes.size() == 1);
        }
        REQUIRE(ReadAll(Receiver, New, Bits, Packet));
        REQUIRE(Receiver.Poll(Message));
        CHECK(Message.Bytes.empty());
        // An older one that comes now is dropped
        REQUIRE(ReadAll(Receiver, Old, Bits + 8, OldSequence));
        CHECK_FALSE(Receiver.Poll(Message));
    }
}

TEST_CASE("What nobody takes has a limit", "[NetCore][NetStream]")
{
    SECTION("messages")
    {
        MessageStream Receiver({NetChannelMode::ReliableOrdered});
        uint32 Count = 0;
        const auto ReadMessage = [&Receiver, &Count]()
        {
            ++Count;
            return ReadPiece(Receiver, static_cast<uint16>(Count), 2, 0) &&
                   ReadPiece(Receiver, static_cast<uint16>(Count), 2, 1, 256);
        };
        while (Count < 100'000 && ReadMessage())
        {
        }
        CHECK(Count > 20'000);
        CHECK(Count < MessageStream::MaxUnreadBytes / 512);
    }
    SECTION("payloads")
    {
        BulkStream Receiver;
        uint16 Id = 0;
        while (Id < 60'000 && ReadBlock(Receiver, static_cast<uint16>(Id + 1), 512, 0, 512))
        {
            ++Id;
        }
        CHECK(Id > BulkStream::DefaultMaxBytes / 600);
        CHECK(Id < BulkStream::DefaultMaxBytes / 500);
    }
    SECTION("payloads in the wrong direction")
    {
        const NetStreamDesc Desc = BulkStream::Describe("Bulk", BulkDirection::ToClient);
        const std::unique_ptr<NetStream> OnServer = Desc.Create(true);
        const std::unique_ptr<NetStream> OnClient = Desc.Create(false);
        CHECK(static_cast<BulkStream&>(*OnServer).Send({1}));
        CHECK_FALSE(static_cast<BulkStream&>(*OnClient).Send({1}));
        CHECK_FALSE(ReadBlock(static_cast<BulkStream&>(*OnServer), 1, 1, 0, 1));
        CHECK(ReadBlock(static_cast<BulkStream&>(*OnClient), 1, 1, 0, 1));
        CHECK(Desc.Schema != BulkStream::Describe("Bulk", BulkDirection::ToServer).Schema);
    }
}

TEST_CASE("Only the time in which a full channel may write counts", "[NetCore][NetStream]")
{
    MessageStream Sender({NetChannelMode::ReliableOrdered});
    while (Sender.Send(0, {}))
    {
    }
    std::array<uint8, 1000> Bytes;
    NetWriteInfo Info;
    Info.TimeoutNs = 10'000 * Ms;
    const auto Write = [&](const int64 t_StepMs)
    {
        BitWriter Out(Bytes);
        ++Info.Packet;
        Info.NowNs += t_StepMs * Ms;
        return Sender.Write(Out, Info);
    };
    // Five minutes with no budget
    for (uint32 Count = 0; Count < 5; ++Count)
    {
        CHECK(Write(60'000) != StreamWriteResult::Failed);
    }
    uint32 Steps = 0;
    while (Steps < 1000 && Write(33) != StreamWriteResult::Failed)
    {
        ++Steps;
    }
    CHECK(Steps > 250);
    CHECK(Steps < 303);
}

TEST_CASE("The streams survive random bits", "[NetCore][NetStream]")
{
    SimRandom Random(5, SimRandom::StreamOf("NetStreamTests.Fuzz"));
    uint32 Good = 0;
    for (uint32 Round = 0; Round < 300; ++Round)
    {
        MessageStream Messages(
            {NetChannelMode::ReliableOrdered, NetChannelMode::ReliableUnordered, NetChannelMode::Unreliable});
        BulkStream Bulk;
        for (uint32 Count = 0; Count < 100; ++Count)
        {
            std::vector<uint8> Bytes(static_cast<std::size_t>(Random.RangeInclusive(0, 1100)));
            for (uint8& Byte : Bytes)
            {
                Byte = static_cast<uint8>(Random.NextU64());
            }
            // Ids and sizes that are near to good ones
            if (Bytes.size() > 8 && Random.RangeInclusive(0, 1) == 0)
            {
                std::fill(Bytes.begin() + 1, Bytes.begin() + 6, uint8{0});
                Bytes[0] = static_cast<uint8>(Random.RangeInclusive(0, 31));
            }
            const std::size_t Bits = Bytes.size() * 8 - (Bytes.empty() ? 0 : static_cast<std::size_t>(Count % 8));
            Good += ReadAll(Messages, Bytes, Bits) ? 1 : 0;
            Good += ReadAll(Bulk, Bytes, Bits) ? 1 : 0;
            NetMessage Message;
            while (Messages.Poll(Message))
            {
                CHECK(Message.Bytes.size() <= MessageStream::MaxMessageBytes);
            }
        }
    }
    CHECK(Good > 0);
}

TEST_CASE("The name table works when packets are lost, repeated and reordered", "[NetCore][NetStream]")
{
    SimRandom Random(21, SimRandom::StreamOf("NetStreamTests.Names"));
    NetNameSender Sender;
    NetNameReceiver Receiver;
    struct Packet
    {
        std::vector<uint8> Bytes;
        std::size_t Bits = 0;
        std::vector<uint64> Names;
        std::vector<uint16> Ids;
    };
    std::multimap<int64, Packet> Going;
    std::multimap<int64, std::vector<uint16>> Acks;
    std::size_t SmallPackets = 0;
    for (int64 Now = 0; Now < 20000; ++Now)
    {
        Packet Item;
        Item.Bytes.resize(200);
        BitWriter Out(Item.Bytes);
        NetWriter Writer(Out, &Sender);
        for (int32 Count = Random.RangeInclusive(1, 4); Count > 0; --Count)
        {
            const uint64 Hash = static_cast<uint64>(Random.RangeInclusive(1, 300)) * 0x9E3779B97F4A7C15ull;
            const auto Mark = Writer.GetMark();
            Writer.Name(Name::FromHash(Hash));
            if (Random.RangeInclusive(0, 4) == 0)
            {
                // It did not fit
                Writer.Rewind(Mark);
                continue;
            }
            Item.Names.push_back(Hash);
        }
        Item.Bits = Out.BitCount();
        Item.Ids = Sender.TakeSent();
        SmallPackets += Item.Ids.empty() ? 1 : 0;
        for (int32 Copies = Random.RangeInclusive(0, 9) < 3 ? 0 : Random.RangeInclusive(1, 2); Copies > 0; --Copies)
        {
            Going.emplace(Now + Random.RangeInclusive(3, 15), Item);
        }
        for (; !Going.empty() && Going.begin()->first <= Now; Going.erase(Going.begin()))
        {
            const Packet& Arrived = Going.begin()->second;
            BitReader In(Arrived.Bytes, Arrived.Bits);
            NetReader Reader(In, &Receiver);
            for (const uint64 Hash : Arrived.Names)
            {
                Name Read;
                Reader.Name(Read);
                REQUIRE(Read.GetHash() == Hash);
            }
            REQUIRE_FALSE(Reader.HasFailed());
            REQUIRE(In.BitsLeft() == 0);
            if (Random.RangeInclusive(0, 9) >= 3)
            {
                Acks.emplace(Now + Random.RangeInclusive(3, 15), Arrived.Ids);
            }
        }
        for (; !Acks.empty() && Acks.begin()->first <= Now; Acks.erase(Acks.begin()))
        {
            Sender.Confirm(Acks.begin()->second);
        }
    }
    // Soon every name is an id only
    CHECK(SmallPackets > 15000);
}
