#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "Strings/String.h"

#include <chrono>
#include <memory>
#include <vector>

namespace Fling
{
    enum class HttpMethod : uint8
    {
        Get,
        Head,
        Post,
        Put,
        Patch,
        Delete,
    };

    struct HttpHeader
    {
        String Name;
        String Value;
    };

    struct HttpRequest
    {
        HttpMethod Method = HttpMethod::Get;

        /**
         * "https://host:port/path?query", already escaped. "http" is only for this machine: localhost or a loopback
         * address. No user name, no password, no fragment, and no "." or ".." in the path, also not as "%2e". The
         * server gets the path and the query as they are here.
         */
        String Url;

        /** The library adds Host, Content-Length and Connection, so they are not allowed here. */
        std::vector<HttpHeader> Headers;

        /** Not for Get and Head. Without a Content-Type in Headers, none is sent. */
        std::vector<uint8> Body;

        /** For all of it, from Send to the last byte. It also runs while the request waits for its turn. */
        std::chrono::milliseconds Timeout{10'000};

        /** A larger body gives HttpError::TooLarge. */
        uint32 MaxResponseBytes = 1024 * 1024;
    };

    /** Why there is no answer. An answer such as 404 or 500 is not an error: see HttpResponse::Status. */
    enum class HttpError : uint8
    {
        None,
        /** This machine has no library for HTTP. */
        NotAvailable,
        /** The request breaks a rule of HttpRequest. Nothing was sent. */
        BadRequest,
        CannotResolve,
        CannotConnect,
        /** The server could not prove who it is. */
        Certificate,
        Timeout,
        /** The body is larger than MaxResponseBytes, or the headers are larger than 64 KiB. */
        TooLarge,
        /** The connection broke, or the answer makes no sense. The server may have done the request. */
        Failed,
    };

    struct HttpResponse
    {
        HttpError Error = HttpError::None;

        /** More about Error, for a log. */
        String ErrorText;

        /** With an error, this is 0 and the next two are empty. */
        int32 Status = 0;
        /** Bytes that are not printable ASCII are replaced by a "?". */
        std::vector<HttpHeader> Headers;

        /** As the server sent it: a Content-Encoding is not undone. */
        std::vector<uint8> Body;

        /** The value of the first header with this name (upper and lower case are the same), or null. */
        NETCORE_API const String* FindHeader(StringView t_Name) const;
    };

    /** One request of an HttpClient. Never 0. */
    using HttpHandle = uint32;

    /**
     * Sends HTTP requests to a backend: log in, player profiles, a server list. Never for gameplay. The requests run
     * on one worker thread, which starts with the first request, and Poll gives the answers.
     *
     * It uses a library of the OS, which checks the certificate of the server. Nothing can turn that off. It does not
     * follow a redirect: the caller gets the 3xx answer. It keeps no cookies. It never sends a request twice, so each
     * one has a connection of its own.
     *
     * One thread uses an HttpClient. Simulation code must not use it.
     */
    class NETCORE_API HttpClient
    {
    public:
        /** So many requests run at the same time. The others wait for their turn. */
        static constexpr uint32 MaxRunning = 16;

        HttpClient();

        /** Cancels all requests. It can wait for a name lookup that the OS cannot stop, as HostResolver does. */
        ~HttpClient();

        HttpClient(const HttpClient&) = delete;
        HttpClient& operator=(const HttpClient&) = delete;

        /** Starts a request. Its answer comes from Poll, also when it is an error. */
        HttpHandle Send(HttpRequest t_Request);

        /** Poll does not give the answer of this request any more. The server may still have done the request. */
        void Cancel(HttpHandle t_Handle);

        /** Takes one answer. False when there is none now. */
        bool Poll(HttpHandle& t_OutHandle, HttpResponse& t_OutResponse);

    private:
        struct State;
        std::unique_ptr<State> m_State;
    };
} // namespace Fling
