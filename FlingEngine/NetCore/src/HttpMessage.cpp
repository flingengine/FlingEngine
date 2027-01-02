#include "HttpMessage.h"
#include "IpAddress.h"
#include "MathUtils.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace Fling
{
    namespace
    {
        constexpr uint32 MaxUrlBytes = 8 * 1024;
        constexpr uint32 MaxRequestHeaders = 64;
        constexpr uint32 MaxRequestHeaderBytes = 16 * 1024;
        constexpr std::chrono::milliseconds MaxTimeout = std::chrono::hours(1);

        constexpr bool IsDigit(const char t_Char)
        {
            return t_Char >= '0' && t_Char <= '9';
        }

        constexpr char ToLower(const char t_Char)
        {
            return t_Char >= 'A' && t_Char <= 'Z' ? static_cast<char>(t_Char - 'A' + 'a') : t_Char;
        }

        constexpr bool IsLetterOrDigit(const char t_Char)
        {
            const char Lower = ToLower(t_Char);
            return IsDigit(t_Char) || (Lower >= 'a' && Lower <= 'z');
        }

        /** A character of a header name (a "token" in RFC 9110). */
        bool IsTokenChar(const char t_Char)
        {
            return IsLetterOrDigit(t_Char) || StringView("!#$%&'*+-.^_`|~").find(t_Char) != StringView::npos;
        }

        StringView Trim(StringView t_Text)
        {
            while (!t_Text.empty() && (t_Text.front() == ' ' || t_Text.front() == '\t'))
            {
                t_Text.remove_prefix(1);
            }
            while (!t_Text.empty() &&
                   (t_Text.back() == ' ' || t_Text.back() == '\t' || t_Text.back() == '\r' || t_Text.back() == '\n'))
            {
                t_Text.remove_suffix(1);
            }
            return t_Text;
        }

        /**
         * A "?" for each run of bytes that are not printable ASCII. HTTP does not say what such bytes mean, and WinHTTP
         * does not give them as they were.
         */
        String Printable(const StringView t_Text)
        {
            String Result;
            bool WasBad = false;
            for (const char Char : t_Text)
            {
                const bool IsBad = Char != '\t' && (Char < ' ' || Char > '~');
                if (!IsBad || !WasBad)
                {
                    Result += IsBad ? '?' : Char;
                }
                WasBad = IsBad;
            }
            return Result;
        }

        /** True when a part of the path is "." or "..", also when it is escaped. */
        bool HasDotSegment(const StringView t_Target)
        {
            StringView Path = t_Target.substr(0, t_Target.find('?'));
            while (!Path.empty())
            {
                Path.remove_prefix(1);
                StringView Segment = Path.substr(0, Path.find('/'));
                Path.remove_prefix(Segment.size());
                uint32 Dots = 0;
                while (!Segment.empty() && (Segment.front() == '.' || IsSameHttpName(Segment.substr(0, 3), "%2e")))
                {
                    Segment.remove_prefix(Segment.front() == '.' ? 1 : 3);
                    ++Dots;
                }
                if (Segment.empty() && (Dots == 1 || Dots == 2))
                {
                    return true;
                }
            }
            return false;
        }

        /** All of t_Text must be digits. */
        template <typename T>
        std::optional<T> ParseNumber(const StringView t_Text)
        {
            T Value = 0;
            const char* End = t_Text.data() + t_Text.size();
            const auto [Last, Error] = std::from_chars(t_Text.data(), End, Value);
            if (t_Text.empty() || !IsDigit(t_Text.front()) || Error != std::errc() || Last != End)
            {
                return std::nullopt;
            }
            return Value;
        }
    } // namespace

    bool IsSameHttpName(const StringView t_Left, const StringView t_Right)
    {
        return std::ranges::equal(t_Left, t_Right, {}, ToLower, ToLower);
    }

    const String* HttpResponse::FindHeader(const StringView t_Name) const
    {
        const auto Found = std::ranges::find_if(
            Headers, [t_Name](const HttpHeader& t_Header) { return IsSameHttpName(t_Header.Name, t_Name); });
        return Found != Headers.end() ? &Found->Value : nullptr;
    }

    String HttpUrl::Text() const
    {
        String Result(IsSecure ? "https://" : "http://");
        Result += Host;
        Result += ":";
        Result += std::to_string(Port);
        Result += Target;
        return Result;
    }

    std::optional<HttpUrl> ParseHttpUrl(const StringView t_Url, String& t_OutError)
    {
        const auto Refuse = [&t_OutError](const StringView t_Why) -> std::optional<HttpUrl>
        {
            t_OutError = String(t_Why);
            return std::nullopt;
        };
        if (t_Url.size() > MaxUrlBytes)
        {
            return Refuse("the URL is too long");
        }
        if (!std::ranges::all_of(t_Url,
                                 [](const char t_Char) { return t_Char > ' ' && t_Char <= '~' && t_Char != '\\'; }))
        {
            return Refuse("the URL has a character that must be escaped");
        }
        if (t_Url.find('#') != StringView::npos)
        {
            return Refuse("the URL has a fragment");
        }

        HttpUrl Url;
        const std::size_t SchemeEnd = t_Url.find("://");
        const StringView Scheme = t_Url.substr(0, SchemeEnd == StringView::npos ? 0 : SchemeEnd);
        if (IsSameHttpName(Scheme, "http"))
        {
            Url.IsSecure = false;
            Url.Port = 80;
        }
        else if (!IsSameHttpName(Scheme, "https"))
        {
            return Refuse("the URL does not start with https://");
        }

        const StringView Rest = t_Url.substr(SchemeEnd + 3);
        const std::size_t TargetStart = Math::Min(Rest.find_first_of("/?"), Rest.size());
        const StringView Authority = Rest.substr(0, TargetStart);
        const StringView Target = Rest.substr(TargetStart);
        if (Target.empty() || Target.front() != '/')
        {
            Url.Target = "/";
        }
        Url.Target += Target;
        // WinHTTP asks for another path then, and libcurl does not
        if (HasDotSegment(Url.Target))
        {
            return Refuse("the path of the URL has a \".\" or \"..\"");
        }

        StringView Host;
        StringView AfterHost;
        std::optional<IpAddress> Address;
        if (!Authority.empty() && Authority.front() == '[')
        {
            const std::size_t Close = Authority.find(']');
            if (Close == StringView::npos)
            {
                return Refuse("the host of the URL is not valid");
            }
            Host = Authority.substr(0, Close + 1);
            AfterHost = Authority.substr(Close + 1);
            const StringView Inside = Host.substr(1, Host.size() - 2);
            Address = IpAddress::Parse(Inside);
            if (!Address || Inside.find(':') == StringView::npos)
            {
                return Refuse("the host of the URL is not valid");
            }
        }
        else
        {
            const std::size_t Colon = Math::Min(Authority.find(':'), Authority.size());
            Host = Authority.substr(0, Colon);
            AfterHost = Authority.substr(Colon);
            const auto IsHostChar = [](const char t_Char)
            {
                return IsLetterOrDigit(t_Char) || t_Char == '-' || t_Char == '.' || t_Char == '_';
            };
            // This also refuses "user:password@host"
            if (Host.empty() || Host.size() > 253 || !std::ranges::all_of(Host, IsHostChar))
            {
                return Refuse("the host of the URL is not valid");
            }
            Address = IpAddress::Parse(Host);
        }
        Url.Host = String(Host);

        if (!AfterHost.empty())
        {
            const std::optional<uint16> Port =
                AfterHost.front() == ':' ? ParseNumber<uint16>(AfterHost.substr(1)) : std::nullopt;
            if (!Port || *Port == 0)
            {
                return Refuse("the port of the URL is not valid");
            }
            Url.Port = *Port;
        }

        Url.IsLocal = Address ? Address->IsLoopback() : IsSameHttpName(Host, "localhost");
        if (!Url.IsSecure && !Url.IsLocal)
        {
            return Refuse("http is only for this machine, use https");
        }
        return Url;
    }

    String CheckHttpRequest(const HttpRequest& t_Request)
    {
        if (t_Request.Method > HttpMethod::Delete)
        {
            return "the method is not valid";
        }
        if (t_Request.Timeout <= std::chrono::milliseconds::zero() || t_Request.Timeout > MaxTimeout)
        {
            return "the timeout is not between 1 ms and 1 hour";
        }
        if (!t_Request.Body.empty() && (t_Request.Method == HttpMethod::Get || t_Request.Method == HttpMethod::Head))
        {
            return "Get and Head have no body";
        }
        if (t_Request.Body.size() > 0x7FFF'FFFF)
        {
            return "the body is too large";
        }
        if (t_Request.Headers.size() > MaxRequestHeaders)
        {
            return "there are too many headers";
        }
        std::size_t Bytes = 0;
        for (const HttpHeader& Header : t_Request.Headers)
        {
            Bytes += Header.Name.size() + Header.Value.size();
            if (Header.Name.empty() || !std::ranges::all_of(Header.Name, IsTokenChar))
            {
                return "the name of a header is not valid";
            }
            // A line end would let the value add headers of its own
            if (!std::ranges::all_of(
                    Header.Value, [](const char t_Char) { return t_Char == '\t' || (t_Char >= ' ' && t_Char <= '~'); }))
            {
                return "the value of a header is not valid";
            }
            for (const StringView Own :
                 {"Host", "Content-Length", "Transfer-Encoding", "Connection", "Expect", "Upgrade", "TE", "Trailer"})
            {
                if (IsSameHttpName(Header.Name, Own))
                {
                    return "the library sets this header: " + String(Own);
                }
            }
        }
        return Bytes > MaxRequestHeaderBytes ? String("the headers are too large") : String();
    }

    StringView HttpMethodName(const HttpMethod t_Method)
    {
        switch (t_Method)
        {
        case HttpMethod::Get:
            return "GET";
        case HttpMethod::Head:
            return "HEAD";
        case HttpMethod::Post:
            return "POST";
        case HttpMethod::Put:
            return "PUT";
        case HttpMethod::Patch:
            return "PATCH";
        case HttpMethod::Delete:
            return "DELETE";
        }
        return "GET";
    }

    HttpResponse MakeHttpError(const HttpError t_Error, const StringView t_Text)
    {
        HttpResponse Response;
        Response.Error = t_Error;
        Response.ErrorText = String(t_Text);
        return Response;
    }

    HttpResponseBuilder::HttpResponseBuilder(const HttpMethod t_Method, const uint32 t_MaxBodyBytes)
        : m_Method(t_Method), m_MaxBodyBytes(t_MaxBodyBytes)
    {
    }

    bool HttpResponseBuilder::Fail(const HttpError t_Error, const StringView t_Text)
    {
        if (m_Response.Error == HttpError::None)
        {
            m_Response = MakeHttpError(t_Error, t_Text);
        }
        return false;
    }

    bool HttpResponseBuilder::AddHeaderLine(const StringView t_Line)
    {
        if (m_Response.Error != HttpError::None)
        {
            return false;
        }
        m_HeaderBytes += static_cast<uint32>(Math::Min<std::size_t>(t_Line.size(), MaxHeaderBytes + 1));
        if (m_HeaderBytes > MaxHeaderBytes)
        {
            return Fail(HttpError::TooLarge, "the headers of the answer are too large");
        }
        const StringView Line = Trim(t_Line);
        switch (m_Next)
        {
        case Part::Status:
        {
            const std::size_t Space = Math::Min(Line.find(' '), Line.size());
            const std::optional<int32> Status = ParseNumber<int32>(Trim(Line.substr(Space)).substr(0, 3));
            if (!Line.starts_with("HTTP/") || !Status || *Status < 100 || *Status > 599)
            {
                return Fail(HttpError::Failed, "the status line of the answer is not valid");
            }
            m_Response.Status = *Status;
            m_Response.Headers.clear();
            m_Next = Part::Header;
            return true;
        }
        case Part::Header:
        {
            if (Line.empty())
            {
                m_Next = m_Response.Status < 200 ? Part::Status : Part::Trailer;
                return true;
            }
            const std::size_t Colon = Line.find(':');
            if (t_Line.front() == ' ' || t_Line.front() == '\t' || Colon == StringView::npos || Colon == 0)
            {
                // Also a value that goes on in the next line. HTTP does not allow that any more
                return Fail(HttpError::Failed, "a header of the answer is not valid");
            }
            m_Response.Headers.push_back(
                {Printable(Trim(Line.substr(0, Colon))), Printable(Trim(Line.substr(Colon + 1)))});
            return true;
        }
        case Part::Trailer:
            return true;
        }
        return true;
    }

    bool HttpResponseBuilder::AddHeaderLines(StringView t_Lines)
    {
        while (!t_Lines.empty())
        {
            const std::size_t End = t_Lines.find('\n');
            const std::size_t Size = End == StringView::npos ? t_Lines.size() : End + 1;
            if (!AddHeaderLine(t_Lines.substr(0, Size)))
            {
                return false;
            }
            t_Lines.remove_prefix(Size);
        }
        return true;
    }

    bool HttpResponseBuilder::AddBody(const std::span<const uint8> t_Bytes)
    {
        if (m_Response.Error != HttpError::None)
        {
            return false;
        }
        if (t_Bytes.size() > m_MaxBodyBytes - m_Response.Body.size())
        {
            return Fail(HttpError::TooLarge, "the body of the answer is too large");
        }
        m_Response.Body.insert(m_Response.Body.end(), t_Bytes.begin(), t_Bytes.end());
        return true;
    }

    HttpResponse HttpResponseBuilder::Finish()
    {
        if (m_Response.Error == HttpError::None && m_Response.Status < 200)
        {
            Fail(HttpError::Failed, "the answer has no status");
        }
        // Not every library tells that the connection ended too early
        const bool CanHaveBody = m_Method != HttpMethod::Head && m_Response.Status != 204 && m_Response.Status != 304;
        const String* Length = m_Response.FindHeader("Content-Length");
        if (m_Response.Error == HttpError::None && CanHaveBody && Length != nullptr &&
            m_Response.FindHeader("Transfer-Encoding") == nullptr &&
            ParseNumber<uint64>(*Length) != static_cast<uint64>(m_Response.Body.size()))
        {
            Fail(HttpError::Failed, "the answer is not complete");
        }
        return std::move(m_Response);
    }
} // namespace Fling
