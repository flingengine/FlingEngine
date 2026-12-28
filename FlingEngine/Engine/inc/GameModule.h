#pragma once

#include "FlingEngineStamp.h"
#include "FlingLibExports.h"
#include "FlingTypes.h"
#include "Game.h"

#include <memory>

// The contract between the engine and a game library that hot reload loads (Docs/hot-reload.md).
// Only the engine and the file that fling_add_game_code makes include this header, because the
// stamp changes with every engine header.

/** The engine headers and the build options that this code was compiled with. */
#define FLING_ENGINE_STAMP FLING_ENGINE_STAMP_HASH "-" FLING_ENGINE_STAMP_BUILD

namespace Fling
{
    /** What a game library tells the engine. The first two members never move. */
    struct GameModuleInfo
    {
        /** Raise it when this struct changes. */
        static constexpr uint32 CurrentVersion = 1;

        uint32 Version = CurrentVersion;

        /** FLING_ENGINE_STAMP of the library. It must be the same as the executable's. */
        const char* EngineStamp = FLING_ENGINE_STAMP;

        void (*MakeGame)(std::shared_ptr<Game>& t_Out) = nullptr;
    };

    /** The type of FlingGameModule, the one function that a game library exports. */
    using GetGameModuleFn = const GameModuleInfo* (*)();

    inline constexpr const char* GameModuleSymbol = "FlingGameModule";
} // namespace Fling

/** Defines the entry of a game library. GameType is the class that derives from Fling::Game. */
#define FLING_GAME_MODULE(GameType)                                                                                    \
    extern "C" FLING_LIB_EXPORT const Fling::GameModuleInfo* FlingGameModule()                                         \
    {                                                                                                                  \
        static const Fling::GameModuleInfo s_Info{.MakeGame = [](std::shared_ptr<Fling::Game>& t_Out)                  \
                                                  {                                                                    \
                                                      t_Out = std::make_shared<GameType>();                            \
                                                  }};                                                                  \
        return &s_Info;                                                                                                \
    }
