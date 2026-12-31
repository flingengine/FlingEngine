#include "HostResolver.h"
#include "Platform/HostLookup.h"
#include "Threading/Thread.h"

#include <algorithm>
#include <utility>

namespace Fling
{
    HostResolver::HostResolver() : HostResolver(LookupFn(&LookupHost))
    {
    }

    HostResolver::HostResolver(LookupFn t_Lookup) : m_Lookup(std::move(t_Lookup))
    {
    }

    HostResolver::~HostResolver()
    {
        // Before the members that the threads use go away
        m_Pending.clear();
    }

    uint32 HostResolver::Resolve(const StringView t_Host, const uint16 t_Port)
    {
        if (++m_LastRequest == 0)
        {
            ++m_LastRequest;
        }
        const uint32 Request = m_LastRequest;

        StringView Literal = t_Host;
        if (Literal.size() >= 2 && Literal.front() == '[' && Literal.back() == ']')
        {
            Literal = Literal.substr(1, Literal.size() - 2);
        }
        if (const std::optional<IpAddress> Address = IpAddress::Parse(Literal))
        {
            m_Ready.push_back({Request, {NetEndpoint{*Address, t_Port}}, {}});
            return Request;
        }

        // A host name has at most 253 characters. The OS would see only the text before a zero
        if (t_Host.empty() || t_Host.size() > 253 || t_Host.find('\0') != StringView::npos)
        {
            m_Ready.push_back({Request, {}, "not a valid host name"});
            return Request;
        }

        std::shared_ptr<Thread> Worker = Thread::Create(
            {.Name = "Host Lookup"},
            [this, Request, t_Port, Host = String(t_Host)]()
            {
                HostResult Result;
                Result.Request = Request;
                for (const IpAddress& Address : m_Lookup(Host, Result.Error))
                {
                    const NetEndpoint Endpoint{Address, t_Port};
                    if (std::find(Result.Endpoints.begin(), Result.Endpoints.end(), Endpoint) == Result.Endpoints.end())
                    {
                        Result.Endpoints.push_back(Endpoint);
                    }
                }
                if (Result.Endpoints.empty() && Result.Error.empty())
                {
                    Result.Error = "the host has no address";
                }
                m_Finished.Push(std::move(Result));
            });
        if (Worker == nullptr)
        {
            m_Ready.push_back({Request, {}, "could not start a thread for the lookup"});
            return Request;
        }
        m_Pending.emplace(Request, Pending{std::move(Worker), false});
        return Request;
    }

    bool HostResolver::Poll(HostResult& t_OutResult)
    {
        m_Finished.Drain(
            [this](HostResult& t_Result)
            {
                const auto Found = m_Pending.find(t_Result.Request);
                const bool Cancelled = Found->second.Cancelled;
                // Joins the thread, which has nothing left to do
                m_Pending.erase(Found);
                if (!Cancelled)
                {
                    m_Ready.push_back(std::move(t_Result));
                }
            });
        if (m_Ready.empty())
        {
            return false;
        }
        t_OutResult = std::move(m_Ready.front());
        m_Ready.erase(m_Ready.begin());
        return true;
    }

    void HostResolver::Cancel(const uint32 t_Request)
    {
        std::erase_if(m_Ready, [t_Request](const HostResult& t_Result) { return t_Result.Request == t_Request; });
        if (const auto Found = m_Pending.find(t_Request); Found != m_Pending.end())
        {
            Found->second.Cancelled = true;
        }
    }
} // namespace Fling
