#include "Platform.h"

#if FLING_WINDOWS

#include "HttpBackend.h"
#include "MathUtils.h"
#include "Threading/ThreadQueue.h"

// Not alphabetical: windows.h must come before winhttp.h
// clang-format off
#include <windows.h>
#include <winhttp.h>
// clang-format on

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <vector>

// Older SDKs do not have these
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#ifndef WINHTTP_OPTION_FAILED_CONNECTION_RETRIES
#define WINHTTP_OPTION_FAILED_CONNECTION_RETRIES 162
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

namespace Fling
{
    namespace
    {
        enum class Step : uint8
        {
            Sent,
            HasHeaders,
            HasSize,
            HasBody,
            Failed,
        };

        /** What WinHTTP tells on a thread of its own. */
        struct Event
        {
            uint64 Id = 0;
            Step What = Step::Failed;
            /** How many bytes for HasSize and HasBody, the error code for Failed. */
            DWORD Value = 0;
        };

        /** Shared with the callbacks, which can come after the backend is gone. */
        struct Events
        {
            ThreadQueue<Event> Queue;
            /** Requests that WinHTTP can still call back. */
            std::atomic<uint32> OpenCount{0};
        };

        /** WinHTTP uses the buffers until its last callback, so that one destroys this. */
        struct Shared
        {
            std::shared_ptr<Events> Target;
            uint64 Id = 0;
            std::vector<uint8> RequestBody;
            std::array<uint8, 16 * 1024> Buffer;
            /** What was wrong with the certificate, or with TLS. Its callback comes before the one of the error. */
            DWORD SecureFailure = 0;
        };

        void CALLBACK OnStatus(HINTERNET, const DWORD_PTR t_Context, const DWORD t_Status, void* t_Info, DWORD t_Size)
        {
            auto* const Item = reinterpret_cast<Shared*>(t_Context);
            if (Item == nullptr)
            {
                return;
            }
            switch (t_Status)
            {
            case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
                Item->Target->Queue.Push({Item->Id, Step::Sent, 0});
                break;
            case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
                Item->Target->Queue.Push({Item->Id, Step::HasHeaders, 0});
                break;
            case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
                Item->Target->Queue.Push({Item->Id, Step::HasSize, *static_cast<const DWORD*>(t_Info)});
                break;
            case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
                Item->Target->Queue.Push({Item->Id, Step::HasBody, t_Size});
                break;
            case WINHTTP_CALLBACK_STATUS_SECURE_FAILURE:
                Item->SecureFailure = *static_cast<const DWORD*>(t_Info);
                break;
            case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
                Item->Target->Queue.Push(
                    {Item->Id, Step::Failed, static_cast<const WINHTTP_ASYNC_RESULT*>(t_Info)->dwError});
                break;
            case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
            {
                const std::shared_ptr<Events> Target = Item->Target;
                delete Item;
                Target->OpenCount.fetch_sub(1, std::memory_order_acq_rel);
                break;
            }
            default:
                break;
            }
        }

        /** All text here is ASCII: HttpUrl and CheckHttpRequest allow nothing else. */
        std::wstring Widen(const StringView t_Text)
        {
            return {t_Text.begin(), t_Text.end()};
        }

        HttpResponse ErrorOf(const DWORD t_Code, const DWORD t_SecureFailure = 0)
        {
            HttpError Error = HttpError::Failed;
            switch (t_Code)
            {
            case ERROR_WINHTTP_NAME_NOT_RESOLVED:
                Error = HttpError::CannotResolve;
                break;
            case ERROR_WINHTTP_CANNOT_CONNECT:
                Error = HttpError::CannotConnect;
                break;
            case ERROR_WINHTTP_HEADER_SIZE_OVERFLOW:
            case ERROR_WINHTTP_CHUNKED_ENCODING_HEADER_SIZE_OVERFLOW:
                Error = HttpError::TooLarge;
                break;
            case ERROR_WINHTTP_TIMEOUT:
                Error = HttpError::Timeout;
                break;
            case ERROR_WINHTTP_SECURE_FAILURE:
                // The same code is used when the two sides have no version of TLS in common
                Error = t_SecureFailure == WINHTTP_CALLBACK_STATUS_FLAG_SECURITY_CHANNEL_ERROR ? HttpError::Failed
                                                                                               : HttpError::Certificate;
                break;
            case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
            case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
            case ERROR_WINHTTP_SECURE_INVALID_CA:
            case ERROR_WINHTTP_SECURE_INVALID_CERT:
            case ERROR_WINHTTP_SECURE_CERT_REVOKED:
            case ERROR_WINHTTP_SECURE_CERT_WRONG_USAGE:
                Error = HttpError::Certificate;
                break;
            default:
                break;
            }
            return MakeHttpError(Error, "WinHTTP error " + std::to_string(t_Code));
        }

        struct Transfer
        {
            Transfer(const HttpHandle t_Handle, const HttpRequest& t_Request)
                : Handle(t_Handle), Builder(t_Request.Method, t_Request.MaxResponseBytes)
            {
            }

            ~Transfer()
            {
                // The request first. Its last callback destroys Data
                if (Request != nullptr)
                {
                    WinHttpCloseHandle(Request);
                }
                if (Connection != nullptr)
                {
                    WinHttpCloseHandle(Connection);
                }
            }

            Transfer(const Transfer&) = delete;
            Transfer& operator=(const Transfer&) = delete;

            uint64 Id = 0;
            HttpHandle Handle = 0;
            HttpResponseBuilder Builder;
            HINTERNET Connection = nullptr;
            HINTERNET Request = nullptr;
            Shared* Data = nullptr;
        };

        /** WINHTTP_FAILED_CONNECTION_RETRIES, which older SDKs do not have. */
        struct FailedConnectionRetries
        {
            DWORD MaxRetries = 0;
            DWORD AllowedConditions = 0;
        };

        /** As long as the longest HttpRequest::Timeout. The default is 90 s. */
        constexpr DWORD MaxResponseWaitMs = 60 * 60 * 1000;

        bool SetOption(HINTERNET t_Handle, const DWORD t_Option, DWORD t_Value)
        {
            return WinHttpSetOption(t_Handle, t_Option, &t_Value, sizeof(t_Value)) != FALSE;
        }

        bool ReadHeaders(Transfer& t_Transfer)
        {
            DWORD Bytes = 0;
            WinHttpQueryHeaders(t_Transfer.Request,
                                WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                WINHTTP_HEADER_NAME_BY_INDEX,
                                WINHTTP_NO_OUTPUT_BUFFER,
                                &Bytes,
                                WINHTTP_NO_HEADER_INDEX);
            // Only as large as what WinHTTP holds already
            std::wstring Wide(Bytes / sizeof(wchar_t) + 1, L'\0');
            Bytes = static_cast<DWORD>(Wide.size() * sizeof(wchar_t));
            if (!WinHttpQueryHeaders(t_Transfer.Request,
                                     WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                     WINHTTP_HEADER_NAME_BY_INDEX,
                                     Wide.data(),
                                     &Bytes,
                                     WINHTTP_NO_HEADER_INDEX))
            {
                return false;
            }
            Wide.resize(Bytes / sizeof(wchar_t));
            String Text;
            Text.reserve(Wide.size());
            for (const wchar_t Char : Wide)
            {
                // The builder replaces all that is not ASCII
                Text += Char < 0x80 ? static_cast<char>(Char) : '\x7F';
            }
            return t_Transfer.Builder.AddHeaderLines(Text);
        }
    } // namespace

    struct HttpBackend::State
    {
        struct Result
        {
            HttpHandle Handle = 0;
            HttpResponse Response;
        };

        /** With the proxy of the system, and with none, for this machine. Windows does not let a request of a session
         * with an automatic proxy turn that off. */
        HINTERNET ProxySession = nullptr;
        HINTERNET LocalSession = nullptr;
        std::shared_ptr<Events> Target = std::make_shared<Events>();
        uint64 LastId = 0;
        std::vector<std::unique_ptr<Transfer>> Transfers;
        std::deque<Result> Done;

        /** What OpenSession or Prepare did last. When it fails, the text of the error has it. */
        StringView Doing;

        /** The session for t_IsLocal, open. Null when that failed, with the reason from GetLastError. */
        HINTERNET OpenSession(bool t_IsLocal);
        bool Prepare(HINTERNET t_Session, Transfer& t_Transfer, HttpJob& t_Job);

        /** False when the request cannot go on, with the reason from GetLastError. */
        bool Advance(Transfer& t_Transfer, const Event& t_Event, bool& t_OutIsDone);
    };

    HINTERNET HttpBackend::State::OpenSession(const bool t_IsLocal)
    {
        HINTERNET& Session = t_IsLocal ? LocalSession : ProxySession;
        if (Session != nullptr)
        {
            return Session;
        }
        Doing = "open a session";
        const auto Open = [](const DWORD t_Access)
        {
            return WinHttpOpen(nullptr, t_Access, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
        };
        Session = Open(t_IsLocal ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY);
        if (Session == nullptr && !t_IsLocal)
        {
            // Before Windows 8.1
            Session = Open(WINHTTP_ACCESS_TYPE_DEFAULT_PROXY);
        }
        if (Session == nullptr)
        {
            return nullptr;
        }
        Doing = "set up the session";
        // Never send a request again. Only newer versions of Windows know this, and it must come before all requests
        FailedConnectionRetries NoRetries;
        WinHttpSetOption(Session, WINHTTP_OPTION_FAILED_CONNECTION_RETRIES, &NoRetries, sizeof(NoRetries));
        // No TLS 1.3 before Windows 11
        const bool HasTls = SetOption(Session,
                                      WINHTTP_OPTION_SECURE_PROTOCOLS,
                                      WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3) ||
                            SetOption(Session, WINHTTP_OPTION_SECURE_PROTOCOLS, WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2);
        // 0: no limit. HttpClient has one for the whole request
        if (!HasTls || !WinHttpSetTimeouts(Session, 0, 0, 0, 0) ||
            !SetOption(Session, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, MaxResponseWaitMs) ||
            WinHttpSetStatusCallback(Session,
                                     &OnStatus,
                                     WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES |
                                         WINHTTP_CALLBACK_FLAG_SECURE_FAILURE,
                                     0) == WINHTTP_INVALID_STATUS_CALLBACK)
        {
            const DWORD Code = GetLastError();
            WinHttpCloseHandle(Session);
            Session = nullptr;
            SetLastError(Code);
            return nullptr;
        }
        return Session;
    }

    bool HttpBackend::State::Prepare(HINTERNET t_Session, Transfer& t_Transfer, HttpJob& t_Job)
    {
        Doing = "WinHttpConnect";
        t_Transfer.Connection = WinHttpConnect(t_Session, Widen(t_Job.Url.Host).c_str(), t_Job.Url.Port, 0);
        if (t_Transfer.Connection == nullptr)
        {
            return false;
        }
        Doing = "WinHttpOpenRequest";
        // The URL is escaped already
        const DWORD Flags = WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY |
                            (t_Job.Url.IsSecure ? WINHTTP_FLAG_SECURE : 0);
        t_Transfer.Request = WinHttpOpenRequest(t_Transfer.Connection,
                                                Widen(HttpMethodName(t_Job.Request.Method)).c_str(),
                                                Widen(t_Job.Url.Target).c_str(),
                                                nullptr,
                                                WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                Flags);
        if (t_Transfer.Request == nullptr)
        {
            return false;
        }

        Doing = "set the context";
        auto Data = std::make_unique<Shared>();
        Data->Target = Target;
        Data->Id = t_Transfer.Id;
        Data->RequestBody = std::move(t_Job.Request.Body);
        DWORD_PTR Context = reinterpret_cast<DWORD_PTR>(Data.get());
        if (!WinHttpSetOption(t_Transfer.Request, WINHTTP_OPTION_CONTEXT_VALUE, &Context, sizeof(Context)))
        {
            return false;
        }
        // From here on the last callback of the request destroys it
        t_Transfer.Data = Data.release();
        Target->OpenCount.fetch_add(1, std::memory_order_acq_rel);

        // No redirects, no cookies, and no log in with the account of the user. Each request has a connection of its
        // own: on one that was used before, a request can be sent again when that connection turns out to be closed
        Doing = "set the redirect policy";
        if (!SetOption(t_Transfer.Request, WINHTTP_OPTION_REDIRECT_POLICY, WINHTTP_OPTION_REDIRECT_POLICY_NEVER))
        {
            return false;
        }
        Doing = "disable features";
        if (!SetOption(t_Transfer.Request,
                       WINHTTP_OPTION_DISABLE_FEATURE,
                       WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION |
                           WINHTTP_DISABLE_KEEP_ALIVE))
        {
            return false;
        }
        // So that the limit of the builder decides. If Windows refuses it, its own limit gives the same error
        SetOption(t_Transfer.Request, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, 2 * HttpResponseBuilder::MaxHeaderBytes);
        Doing = "set no client certificate";
        if (t_Job.Url.IsSecure &&
            !WinHttpSetOption(
                t_Transfer.Request, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, WINHTTP_NO_CLIENT_CERT_CONTEXT, 0))
        {
            return false;
        }
        Doing = "add a header";
        for (const HttpHeader& Header : t_Job.Request.Headers)
        {
            const std::wstring Line = Widen(Header.Name + ": " + Header.Value + "\r\n");
            if (!WinHttpAddRequestHeaders(
                    t_Transfer.Request, Line.c_str(), static_cast<DWORD>(Line.size()), WINHTTP_ADDREQ_FLAG_ADD))
            {
                return false;
            }
        }
        Doing = "WinHttpSendRequest";
        std::vector<uint8>& Body = t_Transfer.Data->RequestBody;
        const DWORD Size = static_cast<DWORD>(Body.size());
        return WinHttpSendRequest(t_Transfer.Request,
                                  WINHTTP_NO_ADDITIONAL_HEADERS,
                                  0,
                                  Body.empty() ? WINHTTP_NO_REQUEST_DATA : Body.data(),
                                  Size,
                                  Size,
                                  Context) != FALSE;
    }

    bool HttpBackend::State::Advance(Transfer& t_Transfer, const Event& t_Event, bool& t_OutIsDone)
    {
        t_OutIsDone = false;
        switch (t_Event.What)
        {
        case Step::Sent:
            return WinHttpReceiveResponse(t_Transfer.Request, nullptr) != FALSE;
        case Step::HasHeaders:
            if (!ReadHeaders(t_Transfer))
            {
                return false;
            }
            break;
        case Step::HasSize:
        {
            if (t_Event.Value == 0)
            {
                t_OutIsDone = true;
                return true;
            }
            std::array<uint8, 16 * 1024>& Buffer = t_Transfer.Data->Buffer;
            const DWORD Size = Math::Min(t_Event.Value, static_cast<DWORD>(Buffer.size()));
            return WinHttpReadData(t_Transfer.Request, Buffer.data(), Size, nullptr) != FALSE;
        }
        case Step::HasBody:
            if (!t_Transfer.Builder.AddBody(std::span<const uint8>(t_Transfer.Data->Buffer).first(t_Event.Value)))
            {
                return false;
            }
            break;
        case Step::Failed:
            SetLastError(t_Event.Value);
            return false;
        }
        // Not a read at once: one that wants more than has arrived blocks this thread in Wine
        return WinHttpQueryDataAvailable(t_Transfer.Request, nullptr) != FALSE;
    }

    HttpBackend::HttpBackend() : m_State(std::make_unique<State>())
    {
    }

    HttpBackend::~HttpBackend()
    {
        m_State->Transfers.clear();
        // The callbacks are code of this module, which can be unloaded after this
        for (uint32 Count = 0; Count < 500 && m_State->Target->OpenCount.load(std::memory_order_acquire) > 0; ++Count)
        {
            Sleep(10);
        }
        for (HINTERNET Session : {m_State->ProxySession, m_State->LocalSession})
        {
            if (Session != nullptr)
            {
                WinHttpCloseHandle(Session);
            }
        }
    }

    void HttpBackend::Start(HttpJob t_Job)
    {
        auto Item = std::make_unique<Transfer>(t_Job.Handle, t_Job.Request);
        Item->Id = ++m_State->LastId;
        HINTERNET Session = m_State->OpenSession(t_Job.Url.IsLocal);
        if (Session == nullptr)
        {
            HttpResponse Response = ErrorOf(GetLastError());
            Response.Error = HttpError::NotAvailable;
            Response.ErrorText += " from: " + String(m_State->Doing);
            m_State->Done.push_back({t_Job.Handle, std::move(Response)});
            return;
        }
        if (!m_State->Prepare(Session, *Item, t_Job))
        {
            HttpResponse Response = ErrorOf(GetLastError());
            Response.ErrorText += " from: " + String(m_State->Doing);
            m_State->Done.push_back({t_Job.Handle, std::move(Response)});
            return;
        }
        m_State->Transfers.push_back(std::move(Item));
    }

    void HttpBackend::Cancel(const HttpHandle t_Handle)
    {
        std::erase_if(m_State->Done, [t_Handle](const State::Result& t_Item) { return t_Item.Handle == t_Handle; });
        std::erase_if(m_State->Transfers, [t_Handle](const auto& t_Item) { return t_Item->Handle == t_Handle; });
    }

    void HttpBackend::Run(const std::chrono::milliseconds t_Timeout)
    {
        if (!m_State->Done.empty())
        {
            return;
        }
        m_State->Target->Queue.WaitForItems(t_Timeout);
        m_State->Target->Queue.Drain(
            [this](const Event& t_Event)
            {
                const auto Found = std::ranges::find_if(
                    m_State->Transfers, [&t_Event](const auto& t_Item) { return t_Item->Id == t_Event.Id; });
                if (Found == m_State->Transfers.end())
                {
                    return;
                }
                Transfer& Item = **Found;
                bool IsDone = false;
                const bool IsOk = m_State->Advance(Item, t_Event, IsDone);
                const DWORD Code = GetLastError();
                if (IsOk && !IsDone)
                {
                    return;
                }
                const bool IsRefused = Item.Builder.HasFailed();
                HttpResponse Response = Item.Builder.Finish();
                if (!IsOk && !IsRefused)
                {
                    Response = ErrorOf(Code, Item.Data->SecureFailure);
                }
                m_State->Done.push_back({Item.Handle, std::move(Response)});
                m_State->Transfers.erase(Found);
            });
    }

    bool HttpBackend::HasWork() const
    {
        return !m_State->Transfers.empty();
    }

    bool HttpBackend::Take(HttpHandle& t_OutHandle, HttpResponse& t_OutResponse)
    {
        if (m_State->Done.empty())
        {
            return false;
        }
        t_OutHandle = m_State->Done.front().Handle;
        t_OutResponse = std::move(m_State->Done.front().Response);
        m_State->Done.pop_front();
        return true;
    }
} // namespace Fling

#endif // FLING_WINDOWS
