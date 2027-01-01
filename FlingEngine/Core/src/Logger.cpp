#include "FlingPaths.h"
#include "Logger.h"
#include "spdlog/pattern_formatter.h"
#include "spdlog/sinks/base_sink.h"
#include "spdlog/sinks/null_sink.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <mutex>

namespace Fling
{
    Logger& Logger::Get()
    {
        static Logger Instance;
        return Instance;
    }

    namespace
    {
        /** The %* pattern flag: the log message, escaped for a JSON string. */
        class JsonEscapedMessageFlag : public spdlog::custom_flag_formatter
        {
        public:
            void format(const spdlog::details::log_msg& t_Msg, const std::tm&, spdlog::memory_buf_t& t_Dest) override
            {
                for (const char c : t_Msg.payload)
                {
                    switch (c)
                    {
                    case '"':
                        Append(t_Dest, "\\\"");
                        break;
                    case '\\':
                        Append(t_Dest, "\\\\");
                        break;
                    case '\n':
                        Append(t_Dest, "\\n");
                        break;
                    case '\r':
                        Append(t_Dest, "\\r");
                        break;
                    case '\t':
                        Append(t_Dest, "\\t");
                        break;
                    default:
                        if (static_cast<unsigned char>(c) < 0x20)
                        {
                            char Escaped[8] = {};
                            std::snprintf(Escaped, sizeof(Escaped), "\\u%04x", static_cast<unsigned int>(c));
                            Append(t_Dest, Escaped);
                        }
                        else
                        {
                            t_Dest.push_back(c);
                        }
                        break;
                    }
                }
            }

            std::unique_ptr<custom_flag_formatter> clone() const override
            {
                return std::make_unique<JsonEscapedMessageFlag>();
            }

        private:
            static void Append(spdlog::memory_buf_t& t_Dest, const StringView t_Str)
            {
                for (const char C : t_Str)
                {
                    t_Dest.push_back(C);
                }
            }
        };
    } // namespace

#if WITH_DEV_TOOLS
    namespace
    {
        /** Keeps the last lines, for a tool that asks for them later. */
        class RecentLinesSink final : public spdlog::sinks::base_sink<std::mutex>
        {
        public:
            std::vector<RecentLogLine> Get(const uint64 t_After)
            {
                const std::lock_guard<std::mutex> Lock(mutex_);
                std::vector<RecentLogLine> Lines;
                for (const RecentLogLine& Line : m_Lines)
                {
                    if (Line.Number > t_After)
                    {
                        Lines.push_back(Line);
                    }
                }
                return Lines;
            }

        protected:
            void sink_it_(const spdlog::details::log_msg& t_Msg) override
            {
                // Some lines have a whole report in them
                constexpr size_t MaxLineBytes = 1000;
                const StringView Text(t_Msg.payload.data(), t_Msg.payload.size());
                size_t Size = std::min(Text.size(), MaxLineBytes);
                // Not in the middle of a letter: the bytes after the first one of a UTF-8 letter are 10xxxxxx
                while (Size > 0 && Size < Text.size() && (static_cast<unsigned char>(Text[Size]) & 0xC0) == 0x80)
                {
                    --Size;
                }
                m_Lines.push_back(RecentLogLine{++m_Count, t_Msg.level, String(Text.substr(0, Size))});
                if (m_Lines.size() > Logger::MaxRecentLines)
                {
                    m_Lines.pop_front();
                }
            }

            void flush_() override {}

        private:
            std::deque<RecentLogLine> m_Lines;
            uint64 m_Count = 0;
        };

        const std::shared_ptr<RecentLinesSink>& RecentLines()
        {
            static const std::shared_ptr<RecentLinesSink> s_Sink = std::make_shared<RecentLinesSink>();
            return s_Sink;
        }
    } // namespace

    std::vector<RecentLogLine> Logger::GetRecentLines(const uint64 t_After)
    {
        return RecentLines()->Get(t_After);
    }
#endif

    // Static definitions
    std::shared_ptr<spdlog::logger> Logger::m_Console = nullptr;
    std::shared_ptr<spdlog::logger> Logger::m_FileLog = nullptr;
    LogFormat Logger::m_Format = LogFormat::Text;

    void Logger::Init()
    {
        // Create the logs directory if needed
        if (!FlingPaths::DirExists(FlingPaths::EngineLogDir()))
        {
            FlingPaths::MakeDir(FlingPaths::EngineLogDir());
        }

#ifdef _WIN32
        // The console reads bytes in its code page. Log text is UTF-8, so set the code
        // page to UTF-8, or text that is not ASCII shows as the wrong characters.
        SetConsoleOutputCP(CP_UTF8);
#endif

        // Create the SPD log console
        if (!m_Console)
        {
            m_Console = spdlog::stdout_color_mt("LOG");
#if WITH_DEV_TOOLS
            m_Console->sinks().push_back(RecentLines());
#endif
        }

        // Create an async file logger for errors/warnings
        if (!m_FileLog)
        {
            const char* FileName = m_Format == LogFormat::Json ? "/fling_log.jsonl" : "/fling_log.txt";
            m_FileLog = spdlog::create_async<spdlog::sinks::basic_file_sink_mt>("async_file_logger",
                                                                                FlingPaths::EngineLogDir() + FileName);
        }

        if (m_Format == LogFormat::Json)
        {
            auto Formatter = std::make_unique<spdlog::pattern_formatter>();
            Formatter->add_flag<JsonEscapedMessageFlag>('*').set_pattern(
                R"({"time":"%Y-%m-%dT%H:%M:%S.%e","level":"%l","thread":%t,"msg":"%*"})");
            spdlog::set_formatter(std::move(Formatter));
        }
        else
        {
            spdlog::set_pattern("[%H:%M:%S] [%^%L%$] [thread %t] %v");
        }

        F_LOG_TRACE("Logger initalized!");
    }

    void Logger::Shutdown()
    {
        // spdlog::shutdown writes the queued lines of the async file log before it
        // stops the log thread
        spdlog::shutdown();
        m_Console = nullptr;
        m_FileLog = nullptr;
    }

    namespace
    {
        /**
         * A logger that drops every message. Code that logs before Logger::Init (or
         * after Shutdown), such as a test that does not set up logging, gets this one
         * instead of a null pointer.
         */
        const std::shared_ptr<spdlog::logger>& NullLogger()
        {
            static const std::shared_ptr<spdlog::logger> s_Null =
                std::make_shared<spdlog::logger>("null", std::make_shared<spdlog::sinks::null_sink_mt>());
            return s_Null;
        }
    } // namespace

    std::shared_ptr<spdlog::logger> Logger::GetCurrentConsole()
    {
        return m_Console ? m_Console : NullLogger();
    }

    std::shared_ptr<spdlog::logger> Logger::GetCurrentLogFile()
    {
        return m_FileLog ? m_FileLog : NullLogger();
    }

} // namespace Fling
