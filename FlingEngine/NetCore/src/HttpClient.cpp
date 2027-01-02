#include "HttpClient.h"
#include "HttpMessage.h"
#include "Misc/SimulationCheck.h"
#include "Platform/HttpBackend.h"
#include "PlatformTime.h"
#include "Threading/Thread.h"
#include "Threading/ThreadQueue.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <optional>
#include <set>
#include <utility>

namespace Fling
{
    namespace
    {
        /** How long a new request or a Cancel can wait while another request runs. */
        constexpr std::chrono::milliseconds RunTime{10};

        /** How often to look at the rest of cancelled requests, when nothing else runs. */
        constexpr std::chrono::milliseconds CleanUpTime{100};

        /** With no request, the thread sleeps until there is a command. */
        constexpr std::chrono::hours IdleTime{1};

        struct Answer
        {
            HttpHandle Handle = 0;
            HttpResponse Response;
        };

        struct Command
        {
            /** Nothing: cancel Handle. */
            std::optional<HttpJob> Job;
            HttpHandle Handle = 0;
            int64 DeadlineNs = 0;
        };
    } // namespace

    struct HttpClient::State
    {
        HttpHandle LastHandle = 0;

        /** The requests that Poll has to answer. */
        std::set<HttpHandle> Open;

        /** Answers that Poll has not given yet. */
        std::deque<Answer> Ready;

        ThreadQueue<Command> Commands;
        ThreadQueue<Answer> Answers;
        std::atomic<bool> IsStopping{false};
        std::shared_ptr<Thread> Worker;

        /** The worker thread. */
        void Run();
    };

    void HttpClient::State::Run()
    {
        struct Running
        {
            HttpHandle Handle = 0;
            int64 DeadlineNs = 0;
        };
        HttpBackend Backend;
        std::deque<Command> Waiting;
        std::vector<Running> Active;
        while (!IsStopping.load(std::memory_order_acquire))
        {
            if (Active.empty() && Waiting.empty() && !Backend.HasWork())
            {
                Commands.WaitForItems(IdleTime);
            }
            Commands.Drain(
                [&](Command& t_Command)
                {
                    if (t_Command.Job)
                    {
                        Waiting.push_back(std::move(t_Command));
                        return;
                    }
                    const HttpHandle Handle = t_Command.Handle;
                    std::erase_if(Waiting, [Handle](const Command& t_Item) { return t_Item.Handle == Handle; });
                    if (std::erase_if(Active, [Handle](const Running& t_Item) { return t_Item.Handle == Handle; }) > 0)
                    {
                        Backend.Cancel(Handle);
                    }
                });

            const int64 NowNs = PlatformTime::NowNanoseconds();
            const auto IsLate = [&](const auto& t_Item)
            {
                if (NowNs < t_Item.DeadlineNs)
                {
                    return false;
                }
                Answers.Push({t_Item.Handle, MakeHttpError(HttpError::Timeout, "the request took too long")});
                return true;
            };
            std::erase_if(Waiting, IsLate);
            std::erase_if(Active,
                          [&](const Running& t_Item)
                          {
                              if (!IsLate(t_Item))
                              {
                                  return false;
                              }
                              Backend.Cancel(t_Item.Handle);
                              return true;
                          });

            while (!Waiting.empty() && Active.size() < MaxRunning)
            {
                Command Next = std::move(Waiting.front());
                Waiting.pop_front();
                Active.push_back({Next.Handle, Next.DeadlineNs});
                Backend.Start(std::move(*Next.Job));
            }
            if (Active.empty())
            {
                // Only what is left of cancelled requests, which is not urgent
                if (Backend.HasWork())
                {
                    Backend.Run(std::chrono::milliseconds::zero());
                    Commands.WaitForItems(CleanUpTime);
                }
                continue;
            }

            Backend.Run(RunTime);
            Answer Done;
            while (Backend.Take(Done.Handle, Done.Response))
            {
                std::erase_if(Active, [&Done](const Running& t_Item) { return t_Item.Handle == Done.Handle; });
                Answers.Push(std::move(Done));
                Done = {};
            }
        }
    }

    HttpClient::HttpClient() : m_State(std::make_unique<State>())
    {
    }

    HttpClient::~HttpClient()
    {
        m_State->IsStopping.store(true, std::memory_order_release);
        m_State->Commands.Wake();
        // Joins the thread, before the members that it uses go away
        m_State->Worker.reset();
    }

    HttpHandle HttpClient::Send(HttpRequest t_Request)
    {
        FLING_SIMULATION_FORBID("HttpClient::Send");
        State& Self = *m_State;
        do
        {
            ++Self.LastHandle;
        } while (Self.LastHandle == 0 || Self.Open.contains(Self.LastHandle));
        const HttpHandle Handle = Self.LastHandle;
        Self.Open.insert(Handle);

        String Error = CheckHttpRequest(t_Request);
        std::optional<HttpUrl> Url;
        if (Error.empty())
        {
            Url = ParseHttpUrl(t_Request.Url, Error);
        }
        if (!Url)
        {
            Self.Ready.push_back({Handle, MakeHttpError(HttpError::BadRequest, Error)});
            return Handle;
        }

        if (Self.Worker == nullptr)
        {
            Self.Worker = Thread::Create({.Name = "HTTP"}, [&Self]() { Self.Run(); });
        }
        if (Self.Worker == nullptr)
        {
            Self.Ready.push_back({Handle, MakeHttpError(HttpError::NotAvailable, "could not start a thread")});
            return Handle;
        }
        Command Start;
        Start.Handle = Handle;
        Start.DeadlineNs = PlatformTime::NowNanoseconds() + std::chrono::nanoseconds(t_Request.Timeout).count();
        Start.Job = HttpJob{Handle, std::move(*Url), std::move(t_Request)};
        Self.Commands.Push(std::move(Start));
        return Handle;
    }

    void HttpClient::Cancel(const HttpHandle t_Handle)
    {
        State& Self = *m_State;
        if (Self.Open.erase(t_Handle) == 0)
        {
            return;
        }
        std::erase_if(Self.Ready, [t_Handle](const Answer& t_Item) { return t_Item.Handle == t_Handle; });
        Command Stop;
        Stop.Handle = t_Handle;
        Self.Commands.Push(std::move(Stop));
    }

    bool HttpClient::Poll(HttpHandle& t_OutHandle, HttpResponse& t_OutResponse)
    {
        FLING_SIMULATION_FORBID("HttpClient::Poll");
        State& Self = *m_State;
        Self.Answers.Drain(
            [&Self](Answer& t_Answer)
            {
                // Not when it was cancelled in between
                if (Self.Open.contains(t_Answer.Handle))
                {
                    Self.Ready.push_back(std::move(t_Answer));
                }
            });
        if (Self.Ready.empty())
        {
            return false;
        }
        t_OutHandle = Self.Ready.front().Handle;
        t_OutResponse = std::move(Self.Ready.front().Response);
        Self.Ready.pop_front();
        Self.Open.erase(t_OutHandle);
        return true;
    }
} // namespace Fling
