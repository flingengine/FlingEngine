#include "NetSerializer.h"
#include "SimRandom.h"
#include "Strings/Hash.h"

#include <algorithm>
#include <array>
#include <bit>
#include <catch2/catch_all.hpp>
#include <initializer_list>
#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace Fling;

namespace
{
    enum class Color : uint8
    {
        Red,
        Green,
        Blue,
    };

    constexpr QuantizedRange PositionRange = *QuantizedRange::Make(-100.0f, 200.0f, 0.01f);
    constexpr QuantizedRange SpeedRange = *QuantizedRange::MakeSymmetric(20.0f, 0.05f);

    struct Item
    {
        uint16 Kind = 0;
        int32 Count = 0;

        bool operator==(const Item&) const = default;
    };

    /** Every call, for the pinned bytes and the fuzz test. */
    struct Everything
    {
        bool Flag = false;
        uint32 Raw = 0;
        int32 Small = -5;
        Color Paint = Color::Red;
        uint64 Large = 0;
        int64 Signed = 0;
        float Exact = 0.0f;
        float Height = 0.0f;
        glm::vec3 Speed = glm::vec3(0.0f);
        glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        Name Tag;
        String Text;
        std::vector<uint8> Blob;
        std::vector<Item> Items;
    };

    /** With a delta of its own: only Count. */
    struct Counter
    {
        int32 Count = 0;
        int32 NotSent = 0;
    };

    /** Contains itself. */
    struct Node
    {
        std::vector<Node> Children;
    };

    /** One call, in a buffer of its own. */
    struct Packet
    {
        std::vector<uint8> Buffer = std::vector<uint8>(4096);
        std::size_t BitCount = 0;
        bool WasBad = false;

        template <typename Function>
        explicit Packet(const Function& t_Write, NetNameSender* t_Names = nullptr)
        {
            BitWriter Bits(Buffer);
            NetWriter Writer(Bits, t_Names);
            t_Write(Writer);
            BitCount = Bits.BitCount();
            WasBad = Writer.HasFailed();
        }

        /** True when the read had no error and used all of the bits. */
        template <typename Function>
        bool Read(const Function& t_Read, NetNameReceiver* t_Names = nullptr) const
        {
            BitReader Bits(Buffer, BitCount);
            NetReader Reader(Bits, t_Names);
            t_Read(Reader);
            return !Reader.HasFailed() && Bits.BitsLeft() == 0;
        }
    };

    /** The packet of some raw bits, as another program could send it. */
    Packet RawPacket(const std::initializer_list<std::pair<uint64, uint32>> t_Items)
    {
        Packet Result([](NetWriter&) {});
        BitWriter Bits(Result.Buffer);
        for (const auto& [Value, Count] : t_Items)
        {
            Bits.Bits(Value, Count);
        }
        Result.BitCount = Bits.BitCount();
        return Result;
    }
} // namespace

namespace Fling
{
    template <>
    struct NetSerializer<Item>
    {
        template <typename Archive>
        static void Serialize(Archive& t_Ar, Item& t_Value)
        {
            t_Ar.Bits(t_Value.Kind, 10);
            t_Ar.VarInt(t_Value.Count);
        }
    };

    template <>
    struct NetSerializer<Everything>
    {
        template <typename Archive>
        static void Serialize(Archive& t_Ar, Everything& t_Value)
        {
            t_Ar.Bool(t_Value.Flag);
            t_Ar.Bits(t_Value.Raw, 21);
            t_Ar.Ranged(t_Value.Small, -5, 100);
            t_Ar.Enum(t_Value.Paint, Color::Blue);
            t_Ar.VarUint(t_Value.Large);
            t_Ar.VarInt(t_Value.Signed);
            t_Ar.Float(t_Value.Exact);
            t_Ar.Quantized(t_Value.Height, PositionRange);
            t_Ar.Vec3Quantized(t_Value.Speed, SpeedRange);
            t_Ar.QuatSmallest3(t_Value.Rotation);
            t_Ar.Name(t_Value.Tag);
            t_Ar.Text(t_Value.Text, 40);
            t_Ar.Bytes(t_Value.Blob, 30);
            t_Ar.Array(t_Value.Items, 12);
        }
    };

    template <>
    struct NetSerializer<Node>
    {
        template <typename Archive>
        static void Serialize(Archive& t_Ar, Node& t_Value)
        {
            t_Ar.Array(t_Value.Children, 1);
        }

        template <typename Archive>
        static void SerializeDelta(Archive& t_Ar, Node& t_Value, const Node&)
        {
            t_Ar.Array(t_Value.Children, 1, [](auto& t_Inner, Node& t_Child) { t_Inner.Delta(t_Child, Node()); });
        }
    };

    template <>
    struct NetSerializer<Counter>
    {
        template <typename Archive>
        static void Serialize(Archive& t_Ar, Counter& t_Value)
        {
            t_Ar.VarInt(t_Value.Count);
        }

        template <typename Archive>
        static void SerializeDelta(Archive& t_Ar, Counter& t_Value, const Counter& t_Baseline)
        {
            t_Ar.DeltaInt(t_Value.Count, t_Baseline.Count);
        }
    };
} // namespace Fling

namespace
{
    Everything MakeExample()
    {
        Everything Value;
        Value.Flag = true;
        Value.Raw = 0x12345;
        Value.Small = 77;
        Value.Paint = Color::Blue;
        Value.Large = 0xFEDCBA9876543210ull;
        Value.Signed = -123456789;
        Value.Exact = -0.1f;
        Value.Height = 123.456f;
        Value.Speed = glm::vec3(-20.0f, 0.0f, 7.31f);
        Value.Rotation = glm::quat(0.5f, -0.7f, 0.2f, 0.1f);
        Value.Tag = Name("NetSerializerTests.Tag");
        Value.Text = "Gr\xC3\xBC\xC3\x9F"
                     "e, \xF0\x9F\x8E\xB2";
        Value.Blob = {0, 255, 7};
        Value.Items = {{1023, -1}, {0, 0}, {5, 2147483647}, {6, -2147483647 - 1}};
        return Value;
    }

    template <typename T>
    T RoundTripInt(const T t_Value, const T t_Min, const T t_Max)
    {
        const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Ranged(t_Value, t_Min, t_Max); });
        CHECK_FALSE(Sent.WasBad);
        T Read{};
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Ranged(Read, t_Min, t_Max); }));
        return Read;
    }

    template <typename T>
    void CheckVar(const T t_Value, const std::size_t t_Bits)
    {
        CAPTURE(t_Value);
        const auto Call = [](auto& t_Ar, auto& t_Number)
        {
            if constexpr (std::is_signed_v<T>)
            {
                t_Ar.VarInt(t_Number);
            }
            else
            {
                t_Ar.VarUint(t_Number);
            }
        };
        const Packet Sent([&](NetWriter& t_Ar) { Call(t_Ar, t_Value); });
        CHECK(Sent.BitCount == t_Bits);
        T Read{};
        CHECK(Sent.Read([&](NetReader& t_Ar) { Call(t_Ar, Read); }));
        CHECK(Read == t_Value);
    }

    template <typename T>
    std::size_t CheckDelta(const T t_Value, const T t_Baseline, const NetDeltaSizes t_Sizes = {})
    {
        CAPTURE(t_Value, t_Baseline);
        const Packet Sent([&](NetWriter& t_Ar) { t_Ar.DeltaInt(t_Value, t_Baseline, t_Sizes); });
        CHECK_FALSE(Sent.WasBad);
        T Read{};
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.DeltaInt(Read, t_Baseline, t_Sizes); }));
        CHECK(Read == t_Value);
        return Sent.BitCount;
    }
} // namespace

TEST_CASE("Whole numbers at their limits", "[NetCore][NetSerializer]")
{
    SECTION("Bits")
    {
        const Packet Sent(
            [](NetWriter& t_Ar)
            {
                t_Ar.Bits(uint8{255}, 8);
                t_Ar.Bits(std::numeric_limits<uint64>::max(), 64);
                t_Ar.Bits(uint32{7}, 3);
                t_Ar.Bits(uint32{0}, 0);
            });
        CHECK_FALSE(Sent.WasBad);
        CHECK(Sent.BitCount == 75);
        uint8 A = 0;
        uint64 B = 0;
        uint32 C = 0;
        CHECK(Sent.Read(
            [&](NetReader& t_Ar)
            {
                t_Ar.Bits(A, 8);
                t_Ar.Bits(B, 64);
                t_Ar.Bits(C, 3);
            }));
        CHECK(A == 255);
        CHECK(B == std::numeric_limits<uint64>::max());
        CHECK(C == 7);

        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Bits(uint32{8}, 3); }).WasBad);
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Bits(uint8{1}, 9); }).WasBad);
        CHECK_FALSE(RawPacket({{1, 9}}).Read([&](NetReader& t_Ar) { t_Ar.Bits(A, 9); }));
    }

    SECTION("Ranged")
    {
        using Limits = std::numeric_limits<int64>;
        CHECK(RoundTripInt<int32>(-5, -5, 10) == -5);
        CHECK(RoundTripInt<int32>(10, -5, 10) == 10);
        CHECK(RoundTripInt<int32>(3, 3, 3) == 3);
        CHECK(RoundTripInt<int64>(Limits::min(), Limits::min(), Limits::max()) == Limits::min());
        CHECK(RoundTripInt<int64>(Limits::max(), Limits::min(), Limits::max()) == Limits::max());
        CHECK(RoundTripInt<uint64>(~uint64{0}, 0, ~uint64{0}) == ~uint64{0});
        CHECK(RoundTripInt<int8>(-128, -128, 127) == -128);

        // As few bits as the range needs
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Ranged(3, 3, 3); }).BitCount == 0);
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Ranged(0, 0, 7); }).BitCount == 3);
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Ranged(0, 0, 8); }).BitCount == 4);

        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Ranged(-6, -5, 10); }).WasBad);
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Ranged(11, -5, 10); }).WasBad);
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Ranged(1, 2, 0); }).WasBad);

        // 9 is not in 0 to 8. The value is still one of the range
        int32 Read = 99;
        CHECK_FALSE(RawPacket({{9, 4}}).Read([&](NetReader& t_Ar) { t_Ar.Ranged(Read, 100, 108); }));
        CHECK(Read == 100);
    }

    SECTION("Enum")
    {
        const Packet Sent([](NetWriter& t_Ar) { t_Ar.Enum(Color::Blue, Color::Blue); });
        CHECK(Sent.BitCount == 2);
        Color Read = Color::Red;
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Enum(Read, Color::Blue); }));
        CHECK(Read == Color::Blue);
        CHECK_FALSE(RawPacket({{3, 2}}).Read([&](NetReader& t_Ar) { t_Ar.Enum(Read, Color::Blue); }));
        CHECK(Read == Color::Red);
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Enum(static_cast<Color>(3), Color::Blue); }).WasBad);
    }

    SECTION("VarUint and VarInt")
    {
        CheckVar<uint32>(0, 8);
        CheckVar<uint32>(127, 8);
        CheckVar<uint32>(128, 16);
        CheckVar<uint32>(16383, 16);
        CheckVar<uint32>(16384, 24);
        CheckVar<uint32>(std::numeric_limits<uint32>::max(), 40);
        CheckVar<uint64>(std::numeric_limits<uint64>::max(), 80);
        CheckVar<uint8>(255, 16);
        CheckVar<int32>(-1, 8);
        CheckVar<int32>(-64, 8);
        CheckVar<int32>(63, 8);
        CheckVar<int32>(64, 16);
        CheckVar<int32>(std::numeric_limits<int32>::min(), 40);
        CheckVar<int32>(std::numeric_limits<int32>::max(), 40);
        CheckVar<int64>(std::numeric_limits<int64>::min(), 80);
        CheckVar<int64>(std::numeric_limits<int64>::max(), 80);
        CheckVar<int16>(std::numeric_limits<int16>::min(), 24);

        uint8 Narrow = 1;
        // 256 does not fit in 8 bits
        CHECK_FALSE(RawPacket({{0x80, 8}, {0x02, 8}}).Read([&](NetReader& t_Ar) { t_Ar.VarUint(Narrow); }));
        CHECK(Narrow == 0);
        // 0 in two groups
        CHECK_FALSE(RawPacket({{0x80, 8}, {0x00, 8}}).Read([&](NetReader& t_Ar) { t_Ar.VarUint(Narrow); }));
        // The tenth group has room for one bit, and there is no eleventh
        uint64 Wide = 1;
        const uint64 Nine = ~uint64{0};
        CHECK_FALSE(RawPacket({{Nine, 64}, {0xFF, 8}, {0x02, 8}}).Read([&](NetReader& t_Ar) { t_Ar.VarUint(Wide); }));
        CHECK_FALSE(RawPacket({{Nine, 64}, {0xFF, 8}, {0x81, 8}, {0x01, 8}})
                        .Read([&](NetReader& t_Ar) { t_Ar.VarUint(Wide); }));
        CHECK(Wide == 0);
    }
}

TEST_CASE("Floats, vectors and rotations", "[NetCore][NetSerializer]")
{
    using Limits = std::numeric_limits<float>;

    SECTION("Float is exact, and must be finite")
    {
        for (const float Value : {0.0f, -0.0f, 0.1f, Limits::max(), Limits::lowest(), Limits::denorm_min()})
        {
            const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Float(Value); });
            CHECK(Sent.BitCount == 32);
            float Read = 1.0f;
            CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Float(Read); }));
            CHECK(std::bit_cast<uint32>(Read) == std::bit_cast<uint32>(Value));
        }
        for (const float Bad : {Limits::infinity(), -Limits::infinity(), Limits::quiet_NaN()})
        {
            CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.Float(Bad); }).WasBad);
            float Read = 1.0f;
            CHECK_FALSE(RawPacket({{std::bit_cast<uint32>(Bad), 32}}).Read([&](NetReader& t_Ar) { t_Ar.Float(Read); }));
            CHECK(Read == 0.0f);
        }
    }

    SECTION("Quantized")
    {
        const Packet Sent([](NetWriter& t_Ar) { t_Ar.Vec3Quantized(glm::vec3(-500.0f, 0.0f, 20.0f), SpeedRange); });
        CHECK(Sent.BitCount == 30);
        glm::vec3 Read(1.0f);
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Vec3Quantized(Read, SpeedRange); }));
        CHECK(Read == glm::vec3(-20.0f, 0.0f, 20.0f));

        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Quantized(Limits::quiet_NaN(), SpeedRange); }).WasBad);
        // The largest code is 800, of 10 bits
        float Value = 1.0f;
        CHECK(RawPacket({{800, 10}}).Read([&](NetReader& t_Ar) { t_Ar.Quantized(Value, SpeedRange); }));
        CHECK_FALSE(RawPacket({{801, 10}}).Read([&](NetReader& t_Ar) { t_Ar.Quantized(Value, SpeedRange); }));
        CHECK(Value == -20.0f);
    }

    SECTION("QuatSmallest3")
    {
        const glm::quat Identity(1.0f, 0.0f, 0.0f, 0.0f);
        const Packet Sent([&](NetWriter& t_Ar) { t_Ar.QuatSmallest3(Identity); });
        CHECK(Sent.BitCount == 32);
        glm::quat Read(0.0f, 1.0f, 0.0f, 0.0f);
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.QuatSmallest3(Read); }));
        CHECK(Read == Identity);

        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.QuatSmallest3(glm::quat(0.0f, 0.0f, 0.0f, 0.0f)); }).WasBad);
        CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.QuatSmallest3(Identity, 40); }).WasBad);
        Read = glm::quat(0.0f, 1.0f, 0.0f, 0.0f);
        CHECK_FALSE(RawPacket({{0, 32}}).Read([&](NetReader& t_Ar) { t_Ar.QuatSmallest3(Read); }));
        CHECK(Read == Identity);
    }
}

TEST_CASE("Text, bytes and arrays have a limit", "[NetCore][NetSerializer]")
{
    SECTION("Text")
    {
        for (const String& Value : {String(), String("abc"), String("12345678"), String("a\0b", 3)})
        {
            const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Text(Value, 8); });
            CHECK(Sent.BitCount == 4 + 8 * Value.size());
            String Read = "old";
            CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Text(Read, 8); }));
            CHECK(Read == Value);
        }
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.Text("123456789", 8); }).WasBad);

        // Longer than the limit, longer than the packet, and not UTF-8
        String Read = "old";
        const uint64 Bytes = 0x4141414141414141ull;
        CHECK_FALSE(RawPacket({{9, 4}, {Bytes, 64}, {Bytes, 8}}).Read([&](NetReader& t_Ar) { t_Ar.Text(Read, 8); }));
        CHECK(Read.empty());
        CHECK_FALSE(RawPacket({{8, 4}, {Bytes, 63}}).Read([&](NetReader& t_Ar) { t_Ar.Text(Read, 8); }));
        CHECK(Read.empty());
        CHECK_FALSE(RawPacket({{1, 4}, {0xFF, 8}}).Read([&](NetReader& t_Ar) { t_Ar.Text(Read, 8); }));
        CHECK(Read.empty());
    }

    SECTION("UTF-8")
    {
        for (const char* Good : {"\x7F",
                                 "\xC2\x80",
                                 "\xDF\xBF",
                                 "\xE0\xA0\x80",
                                 "\xED\x9F\xBF",
                                 "\xEE\x80\x80",
                                 "\xEF\xBF\xBF",
                                 "\xF0\x90\x80\x80",
                                 "\xF4\x8F\xBF\xBF"})
        {
            CHECK(NetDetail::IsValidUtf8(Good));
        }
        // A byte that only follows, longer than needed, a surrogate, above 0x10FFFF, cut short, and bytes of no text
        for (const char* Bad : {"\x80",
                                "\xBF",
                                "\xC0\x80",
                                "\xC1\xBF",
                                "\xE0\x9F\xBF",
                                "\xF0\x8F\xBF\xBF",
                                "\xED\xA0\x80",
                                "\xED\xBF\xBF",
                                "\xF4\x90\x80\x80",
                                "\xF7\xBF\xBF\xBF",
                                "\xC2",
                                "\xE0\xA0",
                                "\xF0\x90\x80",
                                "\xC2\x41",
                                "\xE0\xA0\x41",
                                "\xF8\x88\x80\x80\x80",
                                "\xFE",
                                "\xFF"})
        {
            CHECK_FALSE(NetDetail::IsValidUtf8(Bad));
        }
    }

    SECTION("Bytes")
    {
        const std::vector<uint8> Value = {1, 2, 3};
        const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Bytes(Value, 3); });
        CHECK(Sent.BitCount == 2 + 24);
        std::vector<uint8> Read = {9};
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Bytes(Read, 3); }));
        CHECK(Read == Value);
        CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.Bytes(Value, 2); }).WasBad);

        // A count of 4 billion takes no memory
        CHECK_FALSE(RawPacket({{0xFFFFFFFF, 32}, {0, 64}})
                        .Read([&](NetReader& t_Ar) { t_Ar.Bytes(Read, std::numeric_limits<uint32>::max()); }));
        CHECK(Read.empty());
        CHECK(Read.capacity() <= 3);
    }

    SECTION("Array")
    {
        const std::vector<Item> Value = {{1, 2}, {3, -4}};
        const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Array(Value, 2); });
        std::vector<Item> Read = {{9, 9}};
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Array(Read, 2); }));
        CHECK(Read == Value);
        CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.Array(Value, 1); }).WasBad);

        // With a function for the element
        const auto Element = [](auto& t_Ar, uint32& t_Number)
        {
            t_Ar.Bits(t_Number, 5);
        };
        const std::vector<uint32> Numbers = {31, 0, 7};
        const Packet SentNumbers([&](NetWriter& t_Ar) { t_Ar.Array(Numbers, 100, Element); });
        CHECK(SentNumbers.BitCount == 7 + 15);
        std::vector<uint32> ReadNumbers;
        CHECK(SentNumbers.Read([&](NetReader& t_Ar) { t_Ar.Array(ReadNumbers, 100, Element); }));
        CHECK(ReadNumbers == Numbers);

        // More elements than there are bits, and an end in the middle of an element
        uint32 Calls = 0;
        const auto Counted = [&](NetReader& t_Ar, uint32& t_Number)
        {
            ++Calls;
            t_Ar.Bits(t_Number, 5);
        };
        CHECK_FALSE(
            RawPacket({{1000, 10}, {0, 64}}).Read([&](NetReader& t_Ar) { t_Ar.Array(ReadNumbers, 1023, Counted); }));
        CHECK(Calls == 0);
        CHECK_FALSE(
            RawPacket({{60, 10}, {0, 64}}).Read([&](NetReader& t_Ar) { t_Ar.Array(ReadNumbers, 1023, Counted); }));
        CHECK(Calls == 13);
        CHECK(ReadNumbers.empty());

        // An element with no bits would make the count free
        const auto Empty = [](auto&, uint32&) {
        };
        CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.Array(Numbers, 100, Empty); }).WasBad);
        CHECK_FALSE(RawPacket({{3, 7}, {0, 64}}).Read([&](NetReader& t_Ar) { t_Ar.Array(ReadNumbers, 100, Empty); }));
    }
}

TEST_CASE("A type that contains itself has a largest depth", "[NetCore][NetSerializer]")
{
    const auto MakeNodes = [](const uint32 t_Depth)
    {
        Node Root;
        for (uint32 Depth = 1; Depth < t_Depth; ++Depth)
        {
            Node Parent;
            Parent.Children.push_back(std::move(Root));
            Root = std::move(Parent);
        }
        return Root;
    };
    const Node Deepest = MakeNodes(MaxNetDepth);
    const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Object(Deepest); });
    CHECK_FALSE(Sent.WasBad);
    Node Read;
    CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Object(Read); }));

    const Node TooDeep = MakeNodes(MaxNetDepth + 1);
    CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.Object(TooDeep); }).WasBad);

    // Each 1 bit is one more level
    const std::vector<uint8> Ones(64 * 1024, 0xFF);
    BitReader Bits(Ones);
    NetReader Reader(Bits);
    Reader.Object(Read);
    CHECK(Reader.HasFailed());

    // The same through Delta
    const Packet SentDelta([&](NetWriter& t_Ar) { t_Ar.Delta(Deepest, Node()); });
    CHECK_FALSE(SentDelta.WasBad);
    CHECK(SentDelta.Read([&](NetReader& t_Ar) { t_Ar.Delta(Read, Node()); }));
    CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.Delta(TooDeep, Node()); }).WasBad);
    BitReader DeltaBits(Ones);
    NetReader DeltaReader(DeltaBits);
    DeltaReader.Delta(Read, Node());
    CHECK(DeltaReader.HasFailed());

    // Next to each other, there is no limit
    const std::vector<Item> Many(3 * MaxNetDepth, Item{1, 2});
    const Item Same;
    const auto Call = [&Same](auto& t_Ar, auto& t_Items)
    {
        t_Ar.Array(t_Items, 1000);
        t_Ar.Array(t_Items, 1000, [&Same](auto& t_Inner, Item& t_Item) { t_Inner.Delta(t_Item, Same); });
    };
    const Packet SentMany([&](NetWriter& t_Ar) { Call(t_Ar, Many); });
    CHECK_FALSE(SentMany.WasBad);
    std::vector<Item> ReadMany;
    CHECK(SentMany.Read([&](NetReader& t_Ar) { Call(t_Ar, ReadMany); }));
    CHECK(ReadMany == Many);
}

TEST_CASE("Differences from a baseline", "[NetCore][NetSerializer]")
{
    SECTION("DeltaInt")
    {
        CHECK(CheckDelta<int32>(5, 5) == 5);
        CHECK(CheckDelta<int32>(12, 5) == 5);
        CHECK(CheckDelta<int32>(-3, 5) == 5);
        CHECK(CheckDelta<int32>(13, 5) == 12);
        CHECK(CheckDelta<int32>(-507, 5) == 12);
        CHECK(CheckDelta<int32>(-508, 5) == 34);
        // The difference goes around the end of the type
        CHECK(CheckDelta<int32>(std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max()) == 5);
        CHECK(CheckDelta<uint8>(0, 255) == 5);
        CHECK(CheckDelta<uint16>(65535, 0) == 5);
        CHECK(CheckDelta<int64>(std::numeric_limits<int64>::min(), 0) == 66);
        CHECK(CheckDelta<uint64>(uint64{1} << 63, 0) == 66);
        CHECK(CheckDelta<int32>(1, 1, {0, 0}) == 1);
        CHECK(CheckDelta<uint8>(200, 100, {0, 8}) == 10);
        CHECK(CheckDelta<uint8>(200, 100) == 10);

        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.DeltaInt(uint8{1}, 0, {9, 10}); }).WasBad);
        CHECK(Packet([](NetWriter& t_Ar) { t_Ar.DeltaInt(1, 0, {5, 4}); }).WasBad);
        int32 Read = 7;
        CHECK_FALSE(RawPacket({{1, 3}}).Read([&](NetReader& t_Ar) { t_Ar.DeltaInt(Read, 1000); }));
        CHECK(Read == 0);
    }

    SECTION("DeltaRanged")
    {
        const auto IsTaken = [](const int32 t_Value, const Packet& t_Packet)
        {
            int32 Read = 0;
            const bool Taken = t_Packet.Read([&](NetReader& t_Ar) { t_Ar.DeltaRanged(Read, 95, 10, 100); });
            CHECK(Read == t_Value);
            return Taken;
        };
        const auto Write = [](const int32 t_Value)
        {
            return Packet([t_Value](NetWriter& t_Ar) { t_Ar.DeltaRanged(t_Value, 95, 10, 100); });
        };
        CHECK(IsTaken(100, Write(100)));
        CHECK(IsTaken(10, Write(10)));
        CHECK(Write(101).WasBad);
        CHECK(Write(9).WasBad);
        // Allowed for DeltaInt: 95 + 6, and all of the bits
        CHECK_FALSE(IsTaken(10, Packet([](NetWriter& t_Ar) { t_Ar.DeltaInt(101, 95); })));
        CHECK_FALSE(IsTaken(10, Packet([](NetWriter& t_Ar) { t_Ar.DeltaInt(-2000000, 95); })));
    }

    SECTION("Changed sees a -0 in a vector")
    {
        const auto IsChanged = [](const auto& t_Value, const auto& t_Baseline)
        {
            bool Result = false;
            Packet([&](NetWriter& t_Ar) { Result = t_Ar.Changed(t_Value, t_Baseline); });
            return Result;
        };
        CHECK(IsChanged(glm::vec3(1.0f, 2.0f, -0.0f), glm::vec3(1.0f, 2.0f, 0.0f)));
        CHECK_FALSE(IsChanged(glm::vec3(1.0f, 2.0f, -0.0f), glm::vec3(1.0f, 2.0f, -0.0f)));
        CHECK(IsChanged(glm::vec2(1.0f, -0.0f), glm::vec2(1.0f, 0.0f)));
        CHECK(IsChanged(glm::vec4(1.0f, 2.0f, 3.0f, -0.0f), glm::vec4(1.0f, 2.0f, 3.0f, 0.0f)));
        CHECK(IsChanged(glm::quat(1.0f, 0.0f, 0.0f, -0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
        CHECK(IsChanged(-0.0, 0.0));
        CHECK(IsChanged(4, 5));
    }

    SECTION("Changed")
    {
        // 0 and -0 are equal, but not the same
        for (const auto& [Value, Baseline] : {std::pair(1.0f, 1.0f), std::pair(1.0f, 2.0f), std::pair(-0.0f, 0.0f)})
        {
            const auto Call = [&](auto& t_Ar, auto& t_Value)
            {
                if (t_Ar.Changed(t_Value, Baseline))
                {
                    t_Ar.Float(t_Value);
                }
            };
            const Packet Sent([&](NetWriter& t_Ar) { Call(t_Ar, Value); });
            const bool IsSame = std::bit_cast<uint32>(Value) == std::bit_cast<uint32>(Baseline);
            CHECK(Sent.BitCount == (IsSame ? 1u : 33u));
            float Read = 9.0f;
            CHECK(Sent.Read([&](NetReader& t_Ar) { Call(t_Ar, Read); }));
            CHECK(std::bit_cast<uint32>(Read) == std::bit_cast<uint32>(Value));
        }
    }

    SECTION("Delta uses SerializeDelta when the type has it")
    {
        const Counter Baseline{1000, 0};
        const Counter Value{1001, 0};
        const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Delta(Value, Baseline); });
        CHECK(Sent.BitCount == 5);
        Counter Read;
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Delta(Read, Baseline); }));
        CHECK(Read.Count == 1001);

        const Item Same{3, 4};
        const Item Other{3, 5};
        CHECK(Packet([&](NetWriter& t_Ar) { t_Ar.Delta(Same, Same); }).BitCount == 1);
        const Packet SentItem([&](NetWriter& t_Ar) { t_Ar.Delta(Other, Same); });
        CHECK(SentItem.BitCount == 1 + 18);
        Item ReadItem;
        CHECK(SentItem.Read([&](NetReader& t_Ar) { t_Ar.Delta(ReadItem, Same); }));
        CHECK(ReadItem == Other);
    }
}

TEST_CASE("Names get a short id once the other side knows them", "[NetCore][NetSerializer]")
{
    NetNameSender Sender;
    NetNameReceiver Receiver;
    const Name Jump("NetSerializerTests.Jump");
    const Name Fire("NetSerializerTests.Fire");
    const auto Write = [](const Name t_Name)
    {
        return [t_Name](NetWriter& t_Ar)
        {
            t_Ar.Name(t_Name);
        };
    };
    const auto ReadBack = [&](const Packet& t_Packet)
    {
        Name Read = Name("NetSerializerTests.Old");
        CHECK(t_Packet.Read([&](NetReader& t_Ar) { t_Ar.Name(Read); }, &Receiver));
        return Read;
    };

    SECTION("the hash until it is confirmed, then 13 bits")
    {
        const Packet First(Write(Jump), &Sender);
        const std::vector<uint16> FirstIds = Sender.TakeSent();
        CHECK(First.BitCount == 78);
        CHECK(FirstIds.size() == 1);
        CHECK(Sender.TakeSent().empty());
        // The first packet was lost, so the second still has the hash
        const Packet Second(Write(Jump), &Sender);
        const std::vector<uint16> SecondIds = Sender.TakeSent();
        CHECK(Second.BitCount == 78);
        CHECK(ReadBack(Second) == Jump);
        Sender.Confirm(SecondIds);
        Sender.Confirm(SecondIds);

        const Packet Third(Write(Jump), &Sender);
        CHECK(Third.BitCount == 13);
        CHECK(Sender.TakeSent().empty());
        CHECK(ReadBack(Third) == Jump);
        CHECK(ReadBack(Third) == Jump);
        // The first one comes late
        CHECK(ReadBack(First) == Jump);
        CHECK(Packet(Write(Fire), &Sender).BitCount == 78);
    }

    SECTION("None is known from the start")
    {
        const Packet Sent(Write(Name()), &Sender);
        CHECK(Sent.BitCount == 13);
        CHECK(ReadBack(Sent).IsNone());
    }

    SECTION("without a table, only the hash")
    {
        const Packet Sent(Write(Jump));
        CHECK(Sent.BitCount == 64);
        Name Read;
        CHECK(Sent.Read([&](NetReader& t_Ar) { t_Ar.Name(Read); }));
        CHECK(Read == Jump);
    }

    SECTION("a name that was taken out of the packet is not confirmed with it")
    {
        std::array<uint8, 100> Buffer{};
        BitWriter Bits(Buffer);
        NetWriter Writer(Bits, &Sender);
        Writer.Name(Jump);
        const NetWriter::Mark Mark = Writer.GetMark();
        Writer.Name(Fire);
        Writer.Float(std::numeric_limits<float>::quiet_NaN());
        CHECK(Writer.HasBadValue());
        Writer.Rewind(Mark);
        CHECK_FALSE(Writer.HasFailed());
        CHECK(Bits.BitCount() == 78);
        Sender.Confirm(Sender.TakeSent());
        CHECK(Packet(Write(Jump), &Sender).BitCount == 13);
        CHECK(Packet(Write(Fire), &Sender).BitCount == 78);
    }

    SECTION("a name that did not fit is not confirmed")
    {
        std::array<uint8, 9> Buffer{};
        BitWriter Bits(Buffer);
        NetWriter Writer(Bits, &Sender);
        Writer.Name(Jump);
        CHECK(Writer.HasFailed());
        CHECK_FALSE(Writer.HasBadValue());
        CHECK(Sender.TakeSent().empty());
    }

    SECTION("when all ids are used, the others are sent as their hash")
    {
        for (uint32 Index = 1; Index < MaxNetNames; ++Index)
        {
            const Name Many = Name::FromHash(1000 + Index);
            const Packet Sent(Write(Many), &Sender);
            REQUIRE(ReadBack(Sent) == Many);
        }
        Sender.Confirm(Sender.TakeSent());
        const Packet Sent(Write(Jump), &Sender);
        CHECK(Sent.BitCount == 66);
        CHECK(Sender.TakeSent().empty());
        CHECK(ReadBack(Sent) == Jump);
        const Packet Last(Write(Name::FromHash(1000 + MaxNetNames - 1)), &Sender);
        CHECK(Last.BitCount == 13);
        CHECK(ReadBack(Last) == Name::FromHash(1000 + MaxNetNames - 1));
    }

    SECTION("ids that make no sense are errors")
    {
        Name Read;
        const auto IsRefused = [&](const Packet& t_Packet)
        {
            Read = Jump;
            return !t_Packet.Read([&](NetReader& t_Ar) { t_Ar.Name(Read); }, &Receiver) && Read.IsNone();
        };
        // Never sent: past the end, and in a gap
        CHECK(IsRefused(RawPacket({{1, 1}, {5, 12}})));
        CHECK(ReadBack(RawPacket({{0, 1}, {77, 64}, {1, 1}, {5, 12}})) == Name::FromHash(77));
        CHECK(IsRefused(RawPacket({{1, 1}, {4, 12}})));
        CHECK(IsRefused(RawPacket({{1, 1}, {6, 12}})));
        // The same id for another name, the id of None, and None with its hash
        CHECK(IsRefused(RawPacket({{0, 1}, {78, 64}, {1, 1}, {5, 12}})));
        CHECK(IsRefused(RawPacket({{0, 1}, {78, 64}, {1, 1}, {0, 12}})));
        CHECK(IsRefused(RawPacket({{0, 1}, {0, 64}, {0, 1}})));
        CHECK(IsRefused(RawPacket({{0, 1}, {78, 63}})));
        CHECK(ReadBack(RawPacket({{1, 1}, {5, 12}})) == Name::FromHash(77));
    }
}

TEST_CASE("The bytes are the same on every platform and compiler", "[NetCore][NetSerializer]")
{
    const Everything Value = MakeExample();
    const Packet Sent([&](NetWriter& t_Ar) { t_Ar.Object(Value); });
    REQUIRE_FALSE(Sent.WasBad);

    Everything Read;
    REQUIRE(Sent.Read([&](NetReader& t_Ar) { t_Ar.Object(Read); }));
    CHECK(Read.Flag == Value.Flag);
    CHECK(Read.Raw == Value.Raw);
    CHECK(Read.Small == Value.Small);
    CHECK(Read.Paint == Value.Paint);
    CHECK(Read.Large == Value.Large);
    CHECK(Read.Signed == Value.Signed);
    CHECK(Read.Exact == Value.Exact);
    CHECK(Read.Height == Catch::Approx(Value.Height).margin(0.0051));
    CHECK(Read.Speed.x == -20.0f);
    CHECK(Read.Speed.y == 0.0f);
    CHECK(Read.Tag == Value.Tag);
    CHECK(Read.Text == Value.Text);
    CHECK(Read.Blob == Value.Blob);
    CHECK(Read.Items == Value.Items);

    // Many quantized values too, so that a difference in one last bit shows
    std::vector<uint8> Buffer(256 * 1024);
    BitWriter Bits(Buffer);
    NetWriter Writer(Bits);
    Writer.Object(Value);
    SimRandom Random(5, SimRandom::StreamOf("NetSerializerTests.Pinned"));
    for (int32 Count = 0; Count < 10000; ++Count)
    {
        Writer.Quantized(Random.Range(-100.0f, 200.0f), PositionRange);
        const float X = Random.Range(-1.0f, 1.0f);
        const float Y = Random.Range(-1.0f, 1.0f);
        const float Z = Random.Range(-1.0f, 1.0f);
        const float W = Random.Range(-1.0f, 1.0f);
        Writer.QuatSmallest3(glm::quat(W, X, Y, Z), 12);
        Writer.VarInt(static_cast<int64>(Random.NextU64()) >> (Count % 64));
    }
    REQUIRE_FALSE(Writer.HasFailed());

    // If this changes, builds before and after it cannot talk to each other. Change it only together with the protocol
    const std::span<const uint8> Written = Bits.Written();
    CHECK(HashText({reinterpret_cast<const char*>(Written.data()), Written.size()}) == 0xFC49D3C4461AB01Dull);
    // What the reader makes of them must be the same too, to the last bit
    BitReader ReadBits(Written, Bits.BitCount());
    NetReader Reader(ReadBits);
    Reader.Object(Read);
    String Floats;
    const auto Add = [&Floats](const float t_Value)
    {
        Floats += std::to_string(std::bit_cast<uint32>(t_Value)) + " ";
    };
    for (int32 Count = 0; Count < 10000; ++Count)
    {
        float Height = 0.0f;
        glm::quat Rotation;
        int64 Number = 0;
        Reader.Quantized(Height, PositionRange);
        Reader.QuatSmallest3(Rotation, 12);
        Reader.VarInt(Number);
        for (const float Part : {Height, Rotation.x, Rotation.y, Rotation.z, Rotation.w})
        {
            Add(Part);
        }
    }
    CHECK_FALSE(Reader.HasFailed());
    CHECK(HashText(Floats) == 0x552E79BC7BA0F737ull);
}

namespace
{
    /**
     * Reads any bytes as a packet. When the reader takes them, writing the values again must give the same bits: so
     * there is one way to write a value, and the reader accepts no other.
     *
     * @return True when the reader took them
     */
    bool FuzzEverything(const std::span<const uint8> t_Data, const std::size_t t_BitCount)
    {
        BitReader Bits(t_Data, t_BitCount);
        NetReader Reader(Bits);
        Everything Value;
        Reader.Object(Value);

        // Also after an error, each value is one that its call allows
        const bool IsInLimits = Value.Raw < (1u << 21) && Value.Small >= -5 && Value.Small <= 100 &&
                                Value.Paint <= Color::Blue && NetDetail::IsFinite(Value.Exact) &&
                                Value.Height >= PositionRange.Min() && Value.Height <= PositionRange.Max() &&
                                Value.Text.size() <= 40 && NetDetail::IsValidUtf8(Value.Text) &&
                                Value.Blob.size() <= 30 && Value.Items.size() <= 12;
        if (!IsInLimits)
        {
            FAIL("a value is outside of its limits");
        }
        if (Reader.HasFailed())
        {
            return false;
        }

        const std::size_t Used = t_BitCount - Bits.BitsLeft();
        std::array<uint8, 1024> Buffer{};
        BitWriter Again(Buffer);
        NetWriter Writer(Again);
        Writer.Object(Value);
        if (Writer.HasFailed() || Again.BitCount() != Used)
        {
            FAIL("the values that were read cannot be written, or have another size");
        }
        BitReader First(t_Data, Used);
        BitReader Second(Buffer, Used);
        while (First.BitsLeft() > 0)
        {
            const uint32 Count = static_cast<uint32>(Math::Min<std::size_t>(First.BitsLeft(), 64));
            if (First.Bits(Count) != Second.Bits(Count))
            {
                FAIL("the values that were read are written as other bits");
            }
        }
        return true;
    }

    /** Names with a table, and differences: any call, in the order that the data asks for. */
    void FuzzCalls(const std::span<const uint8> t_Data)
    {
        BitReader Bits(t_Data);
        NetNameReceiver Names;
        NetReader Reader(Bits, &Names);
        int32 Number = 0;
        uint16 Short = 0;
        Name Tag;
        Counter Value;
        Item Thing;
        while (!Reader.HasFailed() && Bits.BitsLeft() > 0)
        {
            switch (Bits.Bits(3))
            {
            case 0:
                Reader.DeltaInt(Number, Number);
                break;
            case 1:
                Reader.DeltaInt(Short, Short, {2, 16});
                break;
            case 2:
                Reader.Delta(Value, Value);
                break;
            case 3:
                Reader.Delta(Thing, Thing);
                break;
            case 4:
                Reader.Object(Thing);
                break;
            default:
                Reader.Name(Tag);
                break;
            }
        }
    }

    void Fuzz(const uint64 t_Seed, const uint32 t_Count)
    {
        SimRandom Random(t_Seed, SimRandom::StreamOf("NetSerializerTests.Fuzz"));
        const Everything Example = MakeExample();
        const Packet Good([&](NetWriter& t_Ar) { t_Ar.Object(Example); });
        const std::size_t GoodBytes = (Good.BitCount + 7) / 8;
        REQUIRE(FuzzEverything(Good.Buffer, Good.BitCount));

        uint32 Taken = 0;
        uint32 Refused = 0;
        for (uint32 Count = 0; Count < t_Count; ++Count)
        {
            // A vector of the exact size, so that ASan sees a read past the end
            std::vector<uint8> Data;
            std::size_t BitCount = 0;
            if (Count % 2 == 0)
            {
                Data.resize(static_cast<std::size_t>(Random.RangeInclusive(0, 200)));
                for (uint8& Byte : Data)
                {
                    Byte = static_cast<uint8>(Random.NextU64());
                }
                BitCount = Data.size() * 8;
            }
            else
            {
                // A good packet with some bits changed, and sometimes cut short
                Data.assign(Good.Buffer.begin(), Good.Buffer.begin() + static_cast<std::ptrdiff_t>(GoodBytes));
                BitCount = Good.BitCount;
                for (int32 Change = Random.RangeInclusive(0, 3); Change > 0; --Change)
                {
                    const uint32 Bit = static_cast<uint32>(Random.RangeInclusive(0, static_cast<int32>(BitCount) - 1));
                    Data[Bit / 8] = static_cast<uint8>(Data[Bit / 8] ^ (1u << (Bit % 8)));
                }
                if (Random.RangeInclusive(0, 3) == 0)
                {
                    BitCount = static_cast<std::size_t>(Random.RangeInclusive(0, static_cast<int32>(BitCount)));
                    Data.resize((BitCount + 7) / 8);
                }
            }
            (FuzzEverything(Data, BitCount) ? Taken : Refused) += 1;
            FuzzCalls(Data);
        }
        // Both ways were really tested
        CHECK(Taken > t_Count / 50);
        CHECK(Refused > t_Count / 50);
    }
} // namespace

TEST_CASE("Any bytes can be read safely", "[NetCore][NetSerializer][Fuzz]")
{
    Fuzz(1, 40000);
}

// Hidden. Run it by its tag in a build with ASan and UBSan: NetCoreTests "[FuzzLong]"
TEST_CASE("Any bytes can be read safely, for longer", "[.][FuzzLong]")
{
    for (uint64 Seed = 2; Seed < 100; ++Seed)
    {
        Fuzz(Seed, 100000);
    }
}
