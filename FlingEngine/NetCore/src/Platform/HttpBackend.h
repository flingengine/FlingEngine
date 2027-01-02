#pragma once

#include "HttpMessage.h"

#include <chrono>
#include <memory>

namespace Fling
{
    /** A request that passed all checks. */
    struct HttpJob
    {
        HttpHandle Handle = 0;
        HttpUrl Url;
        HttpRequest Request;
    };

    /**
     * The HTTP library of the OS. Each library is one .cpp file in this folder. HttpClient has the rules, the timeout
     * and the queue, so this only moves bytes.
     *
     * The worker thread of an HttpClient makes it, uses it and destroys it.
     */
    class HttpBackend
    {
    public:
        HttpBackend();
        ~HttpBackend();

        HttpBackend(const HttpBackend&) = delete;
        HttpBackend& operator=(const HttpBackend&) = delete;

        /** Starts a request. Take gives its answer, also when it cannot start. */
        void Start(HttpJob t_Job);

        /** Ends a request. Take does not give it any more. */
        void Cancel(HttpHandle t_Handle);

        /** Moves bytes. Sleeps until there is something to do, or the time is over. */
        void Run(std::chrono::milliseconds t_Timeout);

        /** True while Run has something to do. That can also be the rest of a request that was cancelled. */
        bool HasWork() const;

        /** Takes one request that is done. */
        bool Take(HttpHandle& t_OutHandle, HttpResponse& t_OutResponse);

    private:
        struct State;
        std::unique_ptr<State> m_State;
    };
} // namespace Fling
