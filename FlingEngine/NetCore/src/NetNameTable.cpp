#include "MathUtils.h"
#include "NetNameTable.h"

#include <utility>

namespace Fling
{
    // A name is: 1 and an id | 0, the hash, and then 1 and an id for it, or 0. The id 0 is None on both sides from the
    // start.

    NetNameSender::NetNameSender() : m_Ids{{Name(), uint16{0}}}, m_Confirmed{true}
    {
    }

    void NetNameSender::Write(BitWriter& t_Out, const Name t_Name)
    {
        auto Found = m_Ids.find(t_Name);
        if (Found == m_Ids.end() && m_Confirmed.size() < MaxNetNames)
        {
            Found = m_Ids.emplace(t_Name, static_cast<uint16>(m_Confirmed.size())).first;
            m_Confirmed.push_back(false);
        }
        const bool HasId = Found != m_Ids.end();
        const bool IsKnown = HasId && m_Confirmed[Found->second];
        t_Out.Bits(IsKnown, 1);
        if (!IsKnown)
        {
            t_Out.Bits(t_Name.GetHash(), 64);
            t_Out.Bits(HasId, 1);
        }
        if (HasId)
        {
            t_Out.Bits(Found->second, NetNameIdBits);
            if (!IsKnown && !t_Out.HasOverflowed())
            {
                m_Sent.push_back(Found->second);
            }
        }
    }

    std::vector<uint16> NetNameSender::TakeSent()
    {
        return std::exchange(m_Sent, {});
    }

    void NetNameSender::Confirm(const std::span<const uint16> t_Ids)
    {
        for (const uint16 Id : t_Ids)
        {
            if (Id < m_Confirmed.size())
            {
                m_Confirmed[Id] = true;
            }
        }
    }

    void NetNameSender::RewindSent(const std::size_t t_Count)
    {
        m_Sent.resize(Math::Min(t_Count, m_Sent.size()));
    }

    NetNameReceiver::NetNameReceiver() : m_Names(1)
    {
    }

    Name NetNameReceiver::Read(BitReader& t_In)
    {
        if (t_In.Bits(1) != 0)
        {
            const std::size_t Id = t_In.Bits(NetNameIdBits);
            if (Id >= m_Names.size() || (Id != 0 && m_Names[Id].IsNone()))
            {
                t_In.Fail();
                return Name();
            }
            return m_Names[Id];
        }

        const Name Result = Name::FromHash(t_In.Bits(64));
        const bool HasId = t_In.Bits(1) != 0;
        const std::size_t Id = HasId ? t_In.Bits(NetNameIdBits) : 0;
        // None is always sent as the id 0
        if (t_In.HasFailed() || Result.IsNone() || (HasId && Id == 0))
        {
            t_In.Fail();
            return Name();
        }
        if (HasId)
        {
            // An id has 12 bits, so this is never more than MaxNetNames
            if (Id >= m_Names.size())
            {
                m_Names.resize(Id + 1);
            }
            if (!m_Names[Id].IsNone() && m_Names[Id] != Result)
            {
                t_In.Fail();
                return Name();
            }
            m_Names[Id] = Result;
        }
        return Result;
    }
} // namespace Fling
