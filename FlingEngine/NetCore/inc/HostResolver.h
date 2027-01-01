#pragma once

#include "FlingIntegers.h"
#include "IpAddress.h"
#include "NetCoreAPI.h"
#include "NetEndpoint.h"
#include "Strings/String.h"
#include "Threading/ThreadQueue.h"

#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace Fling
{
    class Thread;

    /** The answer to one HostResolver::Resolve. */
    struct HostResult
    {
        uint32 Request = 0;

        /** Where the host is, in the order to try. Empty when it was not found. */
        std::vector<NetEndpoint> Endpoints;

        /** Why Endpoints is empty. */
        String Error;
    };

    /**
     * Turns a host name into endpoints without a wait on the caller's thread. The call of the OS blocks for up to
     * several seconds, so each request has a short thread of its own, and Poll gives the answers.
     *
     * One thread uses a HostResolver.
     */
    class NETCORE_API HostResolver
    {
    public:
        /** Finds the addresses of a host, or gives a text in t_OutError. Runs on the thread of the request. */
        using LookupFn = std::function<std::vector<IpAddress>(StringView t_Host, String& t_OutError)>;

        /** Asks the OS. */
        HostResolver();

        /** Asks t_Lookup, so a test needs no network. */
        explicit HostResolver(LookupFn t_Lookup);

        /**
         * Waits for the threads that still run, because the OS cannot stop a lookup. That can be some seconds
         * when the name server does not answer.
         */
        ~HostResolver();

        HostResolver(const HostResolver&) = delete;
        HostResolver& operator=(const HostResolver&) = delete;

        /**
         * Starts to look up t_Host. An address ("1.2.3.4", "::1", "[::1]") needs no lookup and no thread.
         * Each other one has its own thread until the system answers, which can take many seconds, also after a Cancel.
         * So do not start one again and again while the last one runs.
         *
         * @return The number of the request, never 0. Its answer comes from Poll, also when it is an error.
         */
        uint32 Resolve(StringView t_Host, uint16 t_Port);

        /** Takes one answer. False when there is none now. */
        bool Poll(HostResult& t_OutResult);

        /** Drops the answer of a request. */
        void Cancel(uint32 t_Request);

    private:
        LookupFn m_Lookup;
        uint32 m_LastRequest = 0;

        /** The answers of the threads. */
        ThreadQueue<HostResult> m_Finished;

        /** Answers that Poll has not given yet. */
        std::vector<HostResult> m_Ready;

        /** A request whose thread has not been joined. */
        struct Pending
        {
            std::shared_ptr<Thread> Worker;
            bool Cancelled = false;
        };
        std::map<uint32, Pending> m_Pending;
    };
} // namespace Fling
