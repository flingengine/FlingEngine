#pragma once

#if WITH_HOT_RELOAD

#include "FlingTypes.h"
#include "Game.h"
#include "Strings/String.h"

#include <filesystem>
#include <memory>

namespace Fling
{
    class World;

    /**
     * Hot reload (Docs/hot-reload.md): loads the game library next to the executable
     * (Sandbox.exe: SandboxGame.dll) after each new build of it, and gives the new game to the
     * world. Main thread only.
     *
     * Each load is of a copy with a new name, because the system gives back the library it has
     * when the path is the same, and Windows locks a loaded file, so the next build could not
     * write it. A loaded library stays loaded until the process ends.
     */
    class GameReloader
    {
    public:
        GameReloader();

        /**
         * The game of the library, if the library was built after the executable. It then has
         * newer game code, from a build of the library alone. Null otherwise.
         */
        std::shared_ptr<Game> LoadIfNewerThanExecutable();

        /** Once a frame, before World::Update: reload the game if there is a new build of the library. */
        void Poll(World& t_World, int64 t_NowNs);

        /** Load the library now and reload the game, new build or not (--hot-reload-at). False if it is refused. */
        bool Reload(World& t_World);

    private:
        /** A new game from a copy of the library. Null, with the reason, if it cannot run in this executable. */
        std::shared_ptr<Game> Load(String& t_OutError);

        /** The time of the last build of the library. The lowest time if there is none. */
        std::filesystem::file_time_type LastBuildTime() const;

        /** How often Poll looks at the file. */
        static constexpr int64 PollIntervalNs = 100'000'000;

        std::filesystem::path m_Library;

        /** The build writes it after the library (fling_add_game_code), so the library is complete. */
        std::filesystem::path m_ReadyFile;

        /** Where the copies go. */
        std::filesystem::path m_CopyDir;

        /** The build that runs now, or was refused. */
        std::filesystem::file_time_type m_SeenBuild;

        int64 m_NextPollNs = 0;
        uint32 m_LoadCount = 0;
    };
} // namespace Fling

#endif // WITH_HOT_RELOAD
