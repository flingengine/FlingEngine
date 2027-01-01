#pragma once

#include "BuildConfig.h"
#include "CoreAPI.h"
#include "FlingTypes.h"
#include "LaunchOptions.h"
#include "Platform.h"
#include "Strings/String.h"

#define SPDLOG_TRACE_ON
#define SPDLOG_DEBUG_ON

#include "spdlog/async.h"
#include "spdlog/fmt/fmt.h"
#include "spdlog/fmt/ostr.h"
#include "spdlog/sinks/basic_file_sink.h"
#include "spdlog/sinks/stdout_color_sinks.h"
#include "spdlog/sinks/stdout_sinks.h"
#include "spdlog/spdlog.h"

#include <memory>
#include <vector>

namespace Fling
{
#if WITH_DEV_TOOLS
    /** One line of the log that Logger::GetRecentLines keeps. */
    struct RecentLogLine
    {
        /** 1 for the first line of the run, and 1 more for each line. */
        uint64 Number = 0;
        spdlog::level::level_enum Level = spdlog::level::info;
        String Text;
    };
#endif

    /**
     * Singleton class that allows logging to the console as well as async to a file.
     * 			Use the defines to actually log strings out.
     */
    class Logger
    {
    public:
        /** The one Logger. */
        CORE_API static Logger& Get();

        Logger(const Logger&) = delete;
        Logger& operator=(const Logger&) = delete;
        Logger(Logger&&) = delete;
        Logger& operator=(Logger&&) = delete;

        void Init();

        /**
         * Write all queued log lines and stop the log thread. Call this last in
         * shutdown. Init can start the logger again.
         */
        void Shutdown();

        /**
         * Set the format of the console and file logs. Call this before Init. Json
         * writes one JSON object per line, to fling_log.jsonl instead of fling_log.txt.
         */
        static void SetFormat(LogFormat t_Format) { m_Format = t_Format; }

        /**
         * Gets a reference to the current logging console
         * @return Shader ptr to the current console
         */
        static std::shared_ptr<spdlog::logger> GetCurrentConsole();

        /**
         * Get the current async log file that is being written to
         */
        static std::shared_ptr<spdlog::logger> GetCurrentLogFile();

#if WITH_DEV_TOOLS
        /** How many lines GetRecentLines can look back. */
        static constexpr size_t MaxRecentLines = 2000;

        /**
         * The last lines of the console log with a number above t_After, oldest first. Any thread. A very long
         * line is cut. Empty in a build that logs nothing.
         */
        static std::vector<RecentLogLine> GetRecentLines(uint64 t_After = 0);
#endif

    protected:
        /** Pointer to the current console that is being used for logging */
        static std::shared_ptr<spdlog::logger> m_Console;

        /** Pointer to the log file logger */
        static std::shared_ptr<spdlog::logger> m_FileLog;

        static LogFormat m_Format;

    private:
        Logger() = default;
    };

} // namespace Fling

// Each macro is one statement, so it is safe in an if with no braces.
#if FLING_DEBUG || defined(F_ENABLE_LOGGING)

#define F_LOG_TRACE(...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        Fling::Logger::GetCurrentConsole()->info(__VA_ARGS__);                                                         \
        Fling::Logger::GetCurrentLogFile()->info(__VA_ARGS__);                                                         \
    } while (false)
#define F_LOG_WARN(...)                                                                                                \
    do                                                                                                                 \
    {                                                                                                                  \
        Fling::Logger::GetCurrentConsole()->warn(__VA_ARGS__);                                                         \
        Fling::Logger::GetCurrentLogFile()->warn(__VA_ARGS__);                                                         \
    } while (false)
#define F_LOG_ERROR(...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        Fling::Logger::GetCurrentConsole()->error(__VA_ARGS__);                                                        \
        Fling::Logger::GetCurrentLogFile()->error(__VA_ARGS__);                                                        \
    } while (false)

/** Log a message to the error console AND throw a runtime exception. Only use for fatal asserts!
    Left in in release builds! */
#define F_LOG_FATAL(...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        Fling::Logger::GetCurrentConsole()->error(__VA_ARGS__);                                                        \
        throw std::runtime_error(__VA_ARGS__);                                                                         \
    } while (false)

#else

#define F_LOG_TRACE(...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
    } while (false)
#define F_LOG_WARN(...)                                                                                                \
    do                                                                                                                 \
    {                                                                                                                  \
    } while (false)
#define F_LOG_ERROR(...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
    } while (false)

/** Log a message to the error console AND throw a runtime exception. Only use for fatal asserts!
    Left in in release builds! */
#define F_LOG_FATAL(...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        Fling::Logger::GetCurrentConsole()->error(__VA_ARGS__);                                                        \
        throw std::runtime_error(__VA_ARGS__);                                                                         \
    } while (false)
#endif
