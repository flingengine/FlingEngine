#include "IpAddress.h"
#include "spdlog/fmt/fmt.h"

#include <algorithm>

namespace Fling
{
    namespace
    {
        constexpr std::array<uint8, 12> V4Prefix = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};

        /** The value of a hex digit, or -1. */
        int32 HexDigit(const char t_Character)
        {
            if (t_Character >= '0' && t_Character <= '9')
            {
                return t_Character - '0';
            }
            if (t_Character >= 'a' && t_Character <= 'f')
            {
                return t_Character - 'a' + 10;
            }
            if (t_Character >= 'A' && t_Character <= 'F')
            {
                return t_Character - 'A' + 10;
            }
            return -1;
        }

        /** Exactly four decimal parts from 0 to 255. */
        bool ParseV4(const StringView t_Text, uint8* t_Out)
        {
            std::size_t Position = 0;
            for (int32 Part = 0; Part < 4; ++Part)
            {
                if (Part > 0)
                {
                    if (Position >= t_Text.size() || t_Text[Position] != '.')
                    {
                        return false;
                    }
                    ++Position;
                }

                const std::size_t Start = Position;
                uint32 Value = 0;
                while (Position < t_Text.size() && t_Text[Position] >= '0' && t_Text[Position] <= '9')
                {
                    Value = Value * 10 + static_cast<uint32>(t_Text[Position] - '0');
                    ++Position;
                    if (Value > 255)
                    {
                        return false;
                    }
                }
                const std::size_t Digits = Position - Start;
                if (Digits == 0 || (Digits > 1 && t_Text[Start] == '0'))
                {
                    return false;
                }
                t_Out[Part] = static_cast<uint8>(Value);
            }
            return Position == t_Text.size();
        }

        bool ParseV6(const StringView t_Text, std::array<uint8, 16>& t_Out)
        {
            std::array<uint8, 16> Read{};
            std::size_t Count = 0;             // Bytes read
            std::size_t Gap = Read.size() + 1; // Where "::" is, in bytes. Past the end: there is none
            const std::size_t NoGap = Gap;
            std::size_t Position = 0;

            if (t_Text.starts_with("::"))
            {
                Gap = 0;
                Position = 2;
            }

            while (Position < t_Text.size())
            {
                // The last 4 bytes can be an IPv4 address
                const StringView Rest = t_Text.substr(Position);
                if (Rest.find(':') == StringView::npos && Rest.find('.') != StringView::npos)
                {
                    if (Count + 4 > Read.size() || !ParseV4(Rest, &Read[Count]))
                    {
                        return false;
                    }
                    Count += 4;
                    break;
                }

                uint32 Group = 0;
                std::size_t Digits = 0;
                while (Position < t_Text.size() && HexDigit(t_Text[Position]) >= 0)
                {
                    if (++Digits > 4)
                    {
                        return false;
                    }
                    Group = Group * 16 + static_cast<uint32>(HexDigit(t_Text[Position]));
                    ++Position;
                }
                if (Digits == 0 || Count + 2 > Read.size())
                {
                    return false;
                }
                Read[Count] = static_cast<uint8>(Group >> 8);
                Read[Count + 1] = static_cast<uint8>(Group & 0xff);
                Count += 2;

                if (Position == t_Text.size())
                {
                    break;
                }
                if (t_Text[Position] != ':' || ++Position == t_Text.size())
                {
                    return false;
                }
                if (t_Text[Position] == ':')
                {
                    if (Gap != NoGap)
                    {
                        return false;
                    }
                    Gap = Count;
                    ++Position;
                }
            }

            if (Gap == NoGap)
            {
                if (Count != Read.size())
                {
                    return false;
                }
                t_Out = Read;
                return true;
            }

            // "::" stands for at least one group
            if (Count > Read.size() - 2)
            {
                return false;
            }
            t_Out.fill(0);
            std::copy_n(Read.begin(), Gap, t_Out.begin());
            std::copy_n(Read.begin() + Gap, Count - Gap, t_Out.end() - (Count - Gap));
            return true;
        }
    } // namespace

    std::optional<IpAddress> IpAddress::Parse(const StringView t_Text)
    {
        IpAddress Result;
        if (t_Text.find(':') == StringView::npos)
        {
            std::copy(V4Prefix.begin(), V4Prefix.end(), Result.Bytes.begin());
            return ParseV4(t_Text, &Result.Bytes[12]) ? std::optional(Result) : std::nullopt;
        }
        return ParseV6(t_Text, Result.Bytes) ? std::optional(Result) : std::nullopt;
    }

    IpAddress IpAddress::FromV4(const uint8 t_A, const uint8 t_B, const uint8 t_C, const uint8 t_D)
    {
        IpAddress Result;
        Result.Bytes = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, t_A, t_B, t_C, t_D};
        return Result;
    }

    IpAddress IpAddress::Loopback()
    {
        return FromV4(127, 0, 0, 1);
    }

    IpAddress IpAddress::Any()
    {
        return {};
    }

    bool IpAddress::IsV4() const
    {
        return std::equal(V4Prefix.begin(), V4Prefix.end(), Bytes.begin());
    }

    bool IpAddress::IsLoopback() const
    {
        if (IsV4())
        {
            return Bytes[12] == 127;
        }
        IpAddress V6Loopback;
        V6Loopback.Bytes[15] = 1;
        return *this == V6Loopback;
    }

    String IpAddress::ToString() const
    {
        if (IsV4())
        {
            return fmt::format("{}.{}.{}.{}", Bytes[12], Bytes[13], Bytes[14], Bytes[15]);
        }

        std::array<uint32, 8> Groups{};
        for (std::size_t Index = 0; Index < Groups.size(); ++Index)
        {
            Groups[Index] = static_cast<uint32>(Bytes[Index * 2]) << 8 | Bytes[Index * 2 + 1];
        }

        // The first of the longest runs of two or more zero groups becomes "::"
        std::size_t BestStart = Groups.size();
        std::size_t BestLength = 1;
        for (std::size_t Start = 0; Start < Groups.size(); ++Start)
        {
            std::size_t Length = 0;
            while (Start + Length < Groups.size() && Groups[Start + Length] == 0)
            {
                ++Length;
            }
            if (Length > BestLength)
            {
                BestStart = Start;
                BestLength = Length;
            }
        }

        String Text;
        for (std::size_t Index = 0; Index < Groups.size(); ++Index)
        {
            if (Index == BestStart)
            {
                Text += "::";
                Index += BestLength - 1;
                continue;
            }
            if (!Text.empty() && Text.back() != ':')
            {
                Text += ':';
            }
            Text += fmt::format("{:x}", Groups[Index]);
        }
        return Text;
    }
} // namespace Fling
