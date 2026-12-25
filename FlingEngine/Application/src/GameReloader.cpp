#include "GameReloader.h"

#if WITH_HOT_RELOAD

#include "DynamicLibrary.h"
#include "FlingPaths.h"
#include "GameModule.h"
#include "Logger.h"
#include "Platform.h"
#include "Profiler.h"
#include "Strings/String.h"
#include "World.h"

#include <chrono>
#include <cstring>
#include <system_error>
#include <utility>

#if FLING_WINDOWS
#include <process.h>
#else
#include <unistd.h>
#endif

namespace Fling
{
    namespace
    {
        /** Copies in the HotReload folder that are older than this are removed at the start of a run. */
        constexpr std::chrono::minutes CopyLifetime{1};

        int ProcessId()
        {
#if FLING_WINDOWS
            return _getpid();
#else
            return getpid();
#endif
        }

        /** The real time, also in a headless run, where the platform clock is a virtual one. */
        double MillisecondsSince(const std::chrono::steady_clock::time_point t_Start)
        {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_Start).count();
        }
    } // namespace

    GameReloader::GameReloader()
    {
        const std::filesystem::path Executable = PathFromUtf8(FlingPaths::ExecutablePath());
        m_Library = Executable.parent_path() / Executable.stem();
        m_Library += FLING_WINDOWS ? "Game.dll" : "Game.so";
        m_ReadyFile = m_Library;
        m_ReadyFile += ".ready";
        m_CopyDir = Executable.parent_path() / "HotReload";
        m_SeenBuild = LastBuildTime();

        // The copies of the runs before. One that another process uses is locked on Windows, and stays
        // usable on Linux, so an error does not matter. A new one can be a copy that another process
        // did not load yet, so it stays
        const auto Oldest = std::filesystem::file_time_type::clock::now() - CopyLifetime;
        std::error_code Ignored;
        std::filesystem::directory_iterator Old(m_CopyDir, Ignored);
        for (; !Ignored && Old != std::filesystem::directory_iterator(); Old.increment(Ignored))
        {
            std::error_code Locked;
            if (Old->last_write_time(Locked) < Oldest && !Locked)
            {
                std::filesystem::remove_all(Old->path(), Locked);
            }
        }
    }

    std::filesystem::file_time_type GameReloader::LastBuildTime() const
    {
        std::error_code Error;
        const std::filesystem::file_time_type Time = std::filesystem::last_write_time(m_ReadyFile, Error);
        return Error ? std::filesystem::file_time_type::min() : Time;
    }

    std::shared_ptr<Game> GameReloader::Load(String& t_OutError)
    {
        FLING_PROFILE_SCOPE("HotReload.Load");
        std::error_code Error;
        // A folder for each load: a library that is loaded again from the same path is not a new one
        const std::filesystem::path Folder = m_CopyDir / fmt::format("{}.{}", ProcessId(), ++m_LoadCount);
        // An old process can have had the same ID, and MinGW's copy_file cannot overwrite a file
        std::filesystem::remove_all(Folder, Error);
        std::filesystem::create_directories(Folder, Error);
        const std::filesystem::path Copy = Folder / m_Library.filename();
        std::filesystem::copy_file(m_Library, Copy, Error);
        if (Error)
        {
            t_OutError = fmt::format("Cannot copy {}: {}", PathToUtf8(m_Library), Error.message());
            return nullptr;
        }

        DynamicLibrary Library = DynamicLibrary::Open(PathToUtf8(Copy), &t_OutError);
        if (!Library)
        {
            return nullptr;
        }
        const auto GetModule = Library.SymbolAs<GetGameModuleFn>(GameModuleSymbol);
        const GameModuleInfo* Info = GetModule != nullptr ? GetModule() : nullptr;
        if (Info == nullptr || Info->Version != GameModuleInfo::CurrentVersion ||
            std::strcmp(Info->EngineStamp, FLING_ENGINE_STAMP) != 0)
        {
            t_OutError = "The engine headers or the build options are not the ones that this executable was built "
                         "with. Build everything, and restart.";
            return nullptr;
        }
        std::shared_ptr<Game> Made;
        Info->MakeGame(Made);
        // From here the storage, the schedule and the logs can point into the library
        Library.KeepLoaded();
        return Made;
    }

    std::shared_ptr<Game> GameReloader::LoadIfNewerThanExecutable()
    {
        std::error_code Error;
        const auto Built = std::filesystem::last_write_time(PathFromUtf8(FlingPaths::ExecutablePath()), Error);
        if (Error || LastBuildTime() <= Built)
        {
            return nullptr;
        }
        String Reason;
        std::shared_ptr<Game> Made = Load(Reason);
        if (Made)
        {
            F_LOG_TRACE("Hot reload: {} is newer than the executable, so its game code runs", PathToUtf8(m_Library));
        }
        else
        {
            F_LOG_WARN(
                "Hot reload: {} is newer than the executable, and cannot be used. {}", PathToUtf8(m_Library), Reason);
        }
        return Made;
    }

    void GameReloader::Poll(World& t_World, const int64 t_NowNs)
    {
        if (t_NowNs < m_NextPollNs)
        {
            return;
        }
        FLING_PROFILE_SCOPE("HotReload.Poll");
        m_NextPollNs = t_NowNs + PollIntervalNs;
        if (LastBuildTime() > m_SeenBuild)
        {
            Reload(t_World);
        }
    }

    bool GameReloader::Reload(World& t_World)
    {
        FLING_PROFILE_SCOPE("HotReload");
        const std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
        m_SeenBuild = LastBuildTime();
        String Report;
        std::shared_ptr<Game> Made = Load(Report);
        if (!Made)
        {
            t_World.SetHotReloadStatus("Refused: " + Report);
            F_LOG_ERROR("Hot reload refused. The game goes on with the old code. {}", Report);
            return false;
        }
        if (!t_World.ReloadGame(std::move(Made), Report))
        {
            return false;
        }
        F_LOG_TRACE("Hot reload took {:.1f} ms", MillisecondsSince(Start));
        return true;
    }
} // namespace Fling

#endif // WITH_HOT_RELOAD
