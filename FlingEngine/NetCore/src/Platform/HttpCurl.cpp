#include "Platform.h"

#if FLING_LINUX

#include "DynamicLibrary.h"
#include "HttpBackend.h"

#include <algorithm>
#include <array>
#include <deque>
#include <signal.h>
#include <sys/socket.h>
#include <vector>

namespace Fling
{
    namespace
    {
        // The parts of libcurl that we use. Its binary interface does not change, so its headers are not needed to
        // build. The names are those of curl.h and multi.h.
        constexpr int CURLE_OK = 0;
        constexpr int CURLE_COULDNT_RESOLVE_PROXY = 5;
        constexpr int CURLE_COULDNT_RESOLVE_HOST = 6;
        constexpr int CURLE_COULDNT_CONNECT = 7;
        constexpr int CURLE_OPERATION_TIMEDOUT = 28;
        constexpr int CURLE_PEER_FAILED_VERIFICATION = 60;
        constexpr int CURLE_SSL_CACERT_BADFILE = 77;
        constexpr int CURLE_SSL_ISSUER_ERROR = 83;

        constexpr long CURL_GLOBAL_DEFAULT = 3;
        constexpr int CURLMSG_DONE = 1;
        constexpr int CURLINFO_PRIVATE = 0x100000 + 21;
        constexpr std::size_t CURL_ERROR_SIZE = 256;

        constexpr int CURLOPT_NOBODY = 44;
        constexpr int CURLOPT_POST = 47;
        constexpr int CURLOPT_FOLLOWLOCATION = 52;
        constexpr int CURLOPT_SSL_VERIFYPEER = 64;
        constexpr int CURLOPT_SSL_VERIFYHOST = 81;
        constexpr int CURLOPT_FRESH_CONNECT = 74;
        constexpr int CURLOPT_FORBID_REUSE = 75;
        constexpr int CURLOPT_HTTP_VERSION = 84;
        constexpr int CURLOPT_NOSIGNAL = 99;
        constexpr int CURLOPT_CONNECTTIMEOUT_MS = 156;
        constexpr int CURLOPT_PROTOCOLS = 181;
        constexpr int CURLOPT_PATH_AS_IS = 234;
        constexpr int CURLOPT_SUPPRESS_CONNECT_HEADERS = 265;
        constexpr int CURLOPT_SSLVERSION = 32;
        constexpr int CURLOPT_WRITEDATA = 10001;
        constexpr int CURLOPT_URL = 10002;
        constexpr int CURLOPT_PROXY = 10004;
        constexpr int CURLOPT_ERRORBUFFER = 10010;
        constexpr int CURLOPT_POSTFIELDS = 10015;
        constexpr int CURLOPT_HTTPHEADER = 10023;
        constexpr int CURLOPT_HEADERDATA = 10029;
        constexpr int CURLOPT_CUSTOMREQUEST = 10036;
        constexpr int CURLOPT_PRIVATE = 10103;
        constexpr int CURLOPT_OPENSOCKETDATA = 10164;
        constexpr int CURLOPT_WRITEFUNCTION = 20011;
        constexpr int CURLOPT_HEADERFUNCTION = 20079;
        constexpr int CURLOPT_OPENSOCKETFUNCTION = 20163;
        constexpr int CURLOPT_POSTFIELDSIZE_LARGE = 30120;

        constexpr long CURLPROTO_HTTP = 1;
        constexpr long CURLPROTO_HTTPS = 2;
        constexpr long CURL_HTTP_VERSION_1_1 = 2;
        constexpr long CURL_SSLVERSION_TLSv1_2 = 6;

        struct CURLMsg
        {
            int Message;
            void* Easy;
            union
            {
                void* Whatever;
                int Result;
            } Data;
        };

        constexpr int CURL_SOCKET_BAD = -1;

        /** So many cancelled requests can wait for their name lookup at the same time. */
        constexpr std::ptrdiff_t MaxAbandoned = 64;

        /** The start of curl_sockaddr. An address of any size follows. */
        struct CurlSockaddr
        {
            int Family;
            int Type;
            int Protocol;
        };

        using CurlDataFn = std::size_t (*)(char*, std::size_t, std::size_t, void*);
        using CurlOpenSocketFn = int (*)(void*, int, CurlSockaddr*);

        struct CurlApi
        {
            DynamicLibrary Library;
            String Error;

            int (*GlobalInit)(long) = nullptr;
            void* (*EasyInit)() = nullptr;
            void (*EasyCleanup)(void*) = nullptr;
            int (*EasySetopt)(void*, int, ...) = nullptr;
            int (*EasyGetinfo)(void*, int, ...) = nullptr;
            const char* (*EasyStrerror)(int) = nullptr;
            void* (*SlistAppend)(void*, const char*) = nullptr;
            void (*SlistFreeAll)(void*) = nullptr;
            void* (*MultiInit)() = nullptr;
            int (*MultiCleanup)(void*) = nullptr;
            int (*MultiAddHandle)(void*, void*) = nullptr;
            int (*MultiRemoveHandle)(void*, void*) = nullptr;
            int (*MultiPerform)(void*, int*) = nullptr;
            int (*MultiPoll)(void*, void*, unsigned int, int, int*) = nullptr;
            CURLMsg* (*MultiInfoRead)(void*, int*) = nullptr;

            CurlApi();

            bool IsReady() const { return Error.empty(); }
        };

        CurlApi::CurlApi()
        {
            constexpr std::array<StringView, 2> Names{"libcurl.so.4", "libcurl-gnutls.so.4"};
            Library = DynamicLibrary::OpenFirst(Names, &Error);
            if (!Library)
            {
                Error = "libcurl is not installed: " + Error;
                return;
            }
            Error.clear();
            const auto Load = [this]<typename T>(T& t_Out, const StringView t_Name)
            {
                t_Out = Library.SymbolAs<T>(t_Name);
                if (t_Out == nullptr && Error.empty())
                {
                    Error = "libcurl is too old, it has no " + String(t_Name);
                }
            };
            Load(GlobalInit, "curl_global_init");
            Load(EasyInit, "curl_easy_init");
            Load(EasyCleanup, "curl_easy_cleanup");
            Load(EasySetopt, "curl_easy_setopt");
            Load(EasyGetinfo, "curl_easy_getinfo");
            Load(EasyStrerror, "curl_easy_strerror");
            Load(SlistAppend, "curl_slist_append");
            Load(SlistFreeAll, "curl_slist_free_all");
            Load(MultiInit, "curl_multi_init");
            Load(MultiCleanup, "curl_multi_cleanup");
            Load(MultiAddHandle, "curl_multi_add_handle");
            Load(MultiRemoveHandle, "curl_multi_remove_handle");
            Load(MultiPerform, "curl_multi_perform");
            Load(MultiPoll, "curl_multi_poll");
            Load(MultiInfoRead, "curl_multi_info_read");
            if (Error.empty() && GlobalInit(CURL_GLOBAL_DEFAULT) != CURLE_OK)
            {
                Error = "libcurl could not start";
            }
        }

        /** Loaded by the first request of the process, and never unloaded: the TLS library behind it cannot be. */
        const CurlApi& Curl()
        {
            static const CurlApi* const Api = new CurlApi();
            return *Api;
        }

        HttpError ErrorOf(const int t_Code)
        {
            switch (t_Code)
            {
            case CURLE_COULDNT_RESOLVE_PROXY:
            case CURLE_COULDNT_RESOLVE_HOST:
                return HttpError::CannotResolve;
            case CURLE_COULDNT_CONNECT:
                return HttpError::CannotConnect;
            case CURLE_OPERATION_TIMEDOUT:
                return HttpError::Timeout;
            case CURLE_PEER_FAILED_VERIFICATION:
            case CURLE_SSL_CACERT_BADFILE:
            case CURLE_SSL_ISSUER_ERROR:
                return HttpError::Certificate;
            default:
                return HttpError::Failed;
            }
        }

        struct Transfer
        {
            explicit Transfer(HttpJob t_Job)
                : Job(std::move(t_Job)), Builder(Job.Request.Method, Job.Request.MaxResponseBytes)
            {
            }

            ~Transfer()
            {
                if (Easy != nullptr)
                {
                    Curl().EasyCleanup(Easy);
                }
                if (Headers != nullptr)
                {
                    Curl().SlistFreeAll(Headers);
                }
            }

            Transfer(const Transfer&) = delete;
            Transfer& operator=(const Transfer&) = delete;

            HttpJob Job;
            HttpResponseBuilder Builder;
            void* Easy = nullptr;
            void* Headers = nullptr;
            std::array<char, CURL_ERROR_SIZE> ErrorText{};

            /** The name lookup is over. */
            bool HasSocket = false;

            /** Cancelled during the name lookup. It ends by itself when that is over, and nothing is sent. */
            bool IsAbandoned = false;
        };

        /** A result that is not the size of the data ends the transfer. */
        std::size_t OnHeader(char* t_Data, const std::size_t t_Size, const std::size_t t_Count, void* t_Transfer)
        {
            const std::size_t Size = t_Size * t_Count;
            return static_cast<Transfer*>(t_Transfer)->Builder.AddHeaderLine({t_Data, Size}) ? Size : Size + 1;
        }

        std::size_t OnBody(char* t_Data, const std::size_t t_Size, const std::size_t t_Count, void* t_Transfer)
        {
            const std::size_t Size = t_Size * t_Count;
            const std::span Bytes(reinterpret_cast<const uint8*>(t_Data), Size);
            return static_cast<Transfer*>(t_Transfer)->Builder.AddBody(Bytes) ? Size : Size + 1;
        }

        /** libcurl calls this for each address that it tries. */
        int OnOpenSocket(void* t_Transfer, int, CurlSockaddr* t_Address)
        {
            auto* const Item = static_cast<Transfer*>(t_Transfer);
            Item->HasSocket = true;
            if (Item->IsAbandoned)
            {
                return CURL_SOCKET_BAD;
            }
            return socket(t_Address->Family, t_Address->Type | SOCK_CLOEXEC, t_Address->Protocol);
        }

        /** False when libcurl refuses an option. Then nothing may be sent: it could be the check of the certificate. */
        bool Prepare(Transfer& t_Transfer)
        {
            const CurlApi& Api = Curl();
            const HttpRequest& Request = t_Transfer.Job.Request;
            t_Transfer.Easy = Api.EasyInit();
            if (t_Transfer.Easy == nullptr)
            {
                return false;
            }

            bool IsOk = true;
            // libcurl reads each value as a long, a pointer or a 64-bit number, so the type must be exactly right
            const auto SetLong = [&](const int t_Option, const long t_Value)
            {
                IsOk = Api.EasySetopt(t_Transfer.Easy, t_Option, t_Value) == CURLE_OK && IsOk;
            };
            const auto SetPointer = [&](const int t_Option, const void* t_Value)
            {
                IsOk = Api.EasySetopt(t_Transfer.Easy, t_Option, t_Value) == CURLE_OK && IsOk;
            };
            const auto SetFunction = [&](const int t_Option, const CurlDataFn t_Value)
            {
                IsOk = Api.EasySetopt(t_Transfer.Easy, t_Option, t_Value) == CURLE_OK && IsOk;
            };
            const auto AddHeader = [&](const StringView t_Line)
            {
                void* const List = Api.SlistAppend(t_Transfer.Headers, String(t_Line).c_str());
                IsOk = IsOk && List != nullptr;
                t_Transfer.Headers = List != nullptr ? List : t_Transfer.Headers;
            };

            const String Url = t_Transfer.Job.Url.Text();
            SetPointer(CURLOPT_URL, Url.c_str());
            SetLong(CURLOPT_PROTOCOLS, t_Transfer.Job.Url.IsSecure ? CURLPROTO_HTTPS : CURLPROTO_HTTP);
            SetLong(CURLOPT_SSL_VERIFYPEER, 1);
            SetLong(CURLOPT_SSL_VERIFYHOST, 2);
            SetLong(CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
            SetLong(CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
            SetLong(CURLOPT_FOLLOWLOCATION, 0);
            SetLong(CURLOPT_PATH_AS_IS, 1);
            SetLong(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1);
            // libcurl sends a request again when a connection that it used before turns out to be closed. The server
            // can have done the request, so each one gets a connection of its own
            SetLong(CURLOPT_FRESH_CONNECT, 1);
            SetLong(CURLOPT_FORBID_REUSE, 1);
            // HttpClient ends a request that is too late. libcurl must not do it: it would wait for the name lookup
            // then, and all other requests with it. So this is longer than the longest HttpRequest::Timeout
            SetLong(CURLOPT_CONNECTTIMEOUT_MS, 2 * 60 * 60 * 1000);
            SetLong(CURLOPT_NOSIGNAL, 1);
            if (t_Transfer.Job.Url.IsLocal)
            {
                // Empty: no proxy, also when the environment has one
                SetPointer(CURLOPT_PROXY, "");
            }
            SetPointer(CURLOPT_ERRORBUFFER, t_Transfer.ErrorText.data());
            SetPointer(CURLOPT_PRIVATE, &t_Transfer);
            SetPointer(CURLOPT_HEADERDATA, &t_Transfer);
            SetPointer(CURLOPT_WRITEDATA, &t_Transfer);
            SetFunction(CURLOPT_HEADERFUNCTION, &OnHeader);
            SetFunction(CURLOPT_WRITEFUNCTION, &OnBody);
            SetPointer(CURLOPT_OPENSOCKETDATA, &t_Transfer);
            const CurlOpenSocketFn OpenSocket = &OnOpenSocket;
            IsOk = Api.EasySetopt(t_Transfer.Easy, CURLOPT_OPENSOCKETFUNCTION, OpenSocket) == CURLE_OK && IsOk;

            const String Method(HttpMethodName(Request.Method));
            if (Request.Method == HttpMethod::Head)
            {
                SetLong(CURLOPT_NOBODY, 1);
            }
            else if (Request.Method != HttpMethod::Get)
            {
                SetLong(CURLOPT_POST, 1);
                const int64 Size = static_cast<int64>(Request.Body.size());
                IsOk = Api.EasySetopt(t_Transfer.Easy, CURLOPT_POSTFIELDSIZE_LARGE, Size) == CURLE_OK && IsOk;
                // Not copied, so the job keeps it
                SetPointer(CURLOPT_POSTFIELDS,
                           Request.Body.empty() ? "" : static_cast<const void*>(Request.Body.data()));
                SetPointer(CURLOPT_CUSTOMREQUEST, Method.c_str());
            }

            bool HasAccept = false;
            bool HasContentType = false;
            for (const HttpHeader& Header : Request.Headers)
            {
                HasAccept = HasAccept || IsSameHttpName(Header.Name, "Accept");
                HasContentType = HasContentType || IsSameHttpName(Header.Name, "Content-Type");
                // "Name:" would remove the header, and "Name;" sends it with no value
                const bool HasValue = Header.Value.find_first_not_of(" \t") != String::npos;
                AddHeader(HasValue ? Header.Name + ": " + Header.Value : Header.Name + ";");
            }
            // libcurl adds these by itself. WinHTTP does not
            AddHeader("Expect:");
            if (!HasAccept)
            {
                AddHeader("Accept:");
            }
            if (!HasContentType)
            {
                AddHeader("Content-Type:");
            }
            SetPointer(CURLOPT_HTTPHEADER, t_Transfer.Headers);
            return IsOk;
        }
    } // namespace

    struct HttpBackend::State
    {
        struct Result
        {
            HttpHandle Handle = 0;
            HttpResponse Response;
        };

        void* Multi = nullptr;
        std::vector<std::unique_ptr<Transfer>> Transfers;
        std::deque<Result> Done;

        void Remove(const Transfer* t_Transfer)
        {
            const auto Found = std::ranges::find(Transfers, t_Transfer, &std::unique_ptr<Transfer>::get);
            Curl().MultiRemoveHandle(Multi, (*Found)->Easy);
            Transfers.erase(Found);
        }
    };

    HttpBackend::HttpBackend() : m_State(std::make_unique<State>())
    {
        // A TLS library can write to a closed connection, which would end the program. Blocked for this thread only
        sigset_t Signals;
        sigemptyset(&Signals);
        sigaddset(&Signals, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &Signals, nullptr);
    }

    HttpBackend::~HttpBackend()
    {
        while (!m_State->Transfers.empty())
        {
            m_State->Remove(m_State->Transfers.back().get());
        }
        if (m_State->Multi != nullptr)
        {
            Curl().MultiCleanup(m_State->Multi);
        }
    }

    void HttpBackend::Start(HttpJob t_Job)
    {
        const HttpHandle Handle = t_Job.Handle;
        if (!Curl().IsReady())
        {
            m_State->Done.push_back({Handle, MakeHttpError(HttpError::NotAvailable, Curl().Error)});
            return;
        }
        if (m_State->Multi == nullptr)
        {
            m_State->Multi = Curl().MultiInit();
        }
        auto Item = std::make_unique<Transfer>(std::move(t_Job));
        if (m_State->Multi == nullptr || !Prepare(*Item) || Curl().MultiAddHandle(m_State->Multi, Item->Easy) != 0)
        {
            m_State->Done.push_back({Handle, MakeHttpError(HttpError::Failed, "libcurl refused the request")});
            return;
        }
        m_State->Transfers.push_back(std::move(Item));
    }

    void HttpBackend::Cancel(const HttpHandle t_Handle)
    {
        std::erase_if(m_State->Done, [t_Handle](const State::Result& t_Item) { return t_Item.Handle == t_Handle; });
        const auto Found = std::ranges::find_if(
            m_State->Transfers, [t_Handle](const auto& t_Item) { return t_Item->Job.Handle == t_Handle; });
        if (Found == m_State->Transfers.end())
        {
            return;
        }
        // libcurl waits for the lookup when its transfer is removed, and all other requests would wait too. Each one
        // that is abandoned keeps a thread of libcurl, so there is a limit
        const auto Abandoned =
            std::ranges::count_if(m_State->Transfers, [](const auto& t_Item) { return t_Item->IsAbandoned; });
        if (!(*Found)->HasSocket && Abandoned < MaxAbandoned)
        {
            (*Found)->IsAbandoned = true;
            (*Found)->Job.Handle = 0;
            return;
        }
        m_State->Remove(Found->get());
    }

    void HttpBackend::Run(const std::chrono::milliseconds t_Timeout)
    {
        if (m_State->Transfers.empty())
        {
            return;
        }
        const CurlApi& Api = Curl();
        int Count = 0;
        Api.MultiPerform(m_State->Multi, &Count);
        if (Count == static_cast<int>(m_State->Transfers.size()))
        {
            Api.MultiPoll(m_State->Multi, nullptr, 0, static_cast<int>(t_Timeout.count()), nullptr);
            Api.MultiPerform(m_State->Multi, &Count);
        }

        while (const CURLMsg* const Message = Api.MultiInfoRead(m_State->Multi, &Count))
        {
            if (Message->Message != CURLMSG_DONE)
            {
                continue;
            }
            // Remove makes the message invalid
            const int Code = Message->Data.Result;
            Transfer* Item = nullptr;
            Api.EasyGetinfo(Message->Easy, CURLINFO_PRIVATE, &Item);
            const bool IsRefused = Item->Builder.HasFailed();
            HttpResponse Response = Item->Builder.Finish();
            if (Code != CURLE_OK && !IsRefused)
            {
                const bool HasText = Item->ErrorText[0] != '\0';
                Response = MakeHttpError(ErrorOf(Code), HasText ? Item->ErrorText.data() : Api.EasyStrerror(Code));
            }
            if (!Item->IsAbandoned)
            {
                m_State->Done.push_back({Item->Job.Handle, std::move(Response)});
            }
            m_State->Remove(Item);
        }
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

#endif // FLING_LINUX
