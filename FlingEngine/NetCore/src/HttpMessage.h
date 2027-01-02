#pragma once

#include "HttpClient.h"

#include <optional>
#include <span>

namespace Fling
{
    /** The parts of a URL that passed all checks. */
    struct HttpUrl
    {
        bool IsSecure = true;

        /** It is this machine, so no proxy may be used. */
        bool IsLocal = false;

        /** An IPv6 address has its brackets. */
        String Host;
        uint16 Port = 443;

        /** The path and the query. It starts with a slash. */
        String Target;

        /** The URL again, made from the parts, so no library can read it in another way than we did. */
        String Text() const;
    };

    /** Nothing, and a text in t_OutError, when the URL breaks a rule of HttpRequest. */
    std::optional<HttpUrl> ParseHttpUrl(StringView t_Url, String& t_OutError);

    /** Checks all of a request but its URL. Gives the reason when it breaks a rule, or an empty text. */
    String CheckHttpRequest(const HttpRequest& t_Request);

    StringView HttpMethodName(HttpMethod t_Method);

    /** True when the two are equal, where upper and lower case ASCII letters are the same. */
    bool IsSameHttpName(StringView t_Left, StringView t_Right);

    /**
     * Builds the answer from what a library receives. All limits are here, so they are the same for each library.
     * After a call gave false, the request has failed and Finish tells why.
     */
    class HttpResponseBuilder
    {
    public:
        static constexpr uint32 MaxHeaderBytes = 64 * 1024;

        HttpResponseBuilder(HttpMethod t_Method, uint32 t_MaxBodyBytes);

        /**
         * One line of the headers, with or without its line end. After a "100 Continue" the real answer follows, with a
         * status line of its own.
         */
        bool AddHeaderLine(StringView t_Line);

        /** All lines of the headers. */
        bool AddHeaderLines(StringView t_Lines);

        bool AddBody(std::span<const uint8> t_Bytes);

        /** True after a call gave false. Then Finish has the reason, whatever the library says. */
        bool HasFailed() const { return m_Response.Error != HttpError::None; }

        /** The whole answer has arrived, as far as the library can tell. */
        HttpResponse Finish();

    private:
        bool Fail(HttpError t_Error, StringView t_Text);

        HttpResponse m_Response;
        HttpMethod m_Method;
        uint32 m_MaxBodyBytes;
        uint32 m_HeaderBytes = 0;
        /** What the next line can be. */
        enum class Part : uint8
        {
            Status,
            Header,
            /** The headers after the body. Not every library gives them, so they are ignored. */
            Trailer,
        };
        Part m_Next = Part::Status;
    };

    HttpResponse MakeHttpError(HttpError t_Error, StringView t_Text);
} // namespace Fling
