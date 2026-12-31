#pragma once

#include "FlingTypes.h"
#include "Strings/String.h"

#include <vector>

namespace Fling
{
    /**
     * How a client finds a running game: its port and its token. The server writes it to
     * <folder>/<port>.json when it starts, and deletes the file when it stops. A game that
     * crashed leaves its file behind, with a port that nobody answers.
     */
    struct RemoteSession
    {
        uint16 Port = 0;

        /** The secret of this run. Whoever has it can control the game: never log it. */
        String Token;

        /** 128 random bits as text. */
        static String MakeToken();

        /** Saved/Remote in the project folder. */
        static String DefaultFolder();

        static String PathFor(StringView t_Folder, uint16 t_Port);

        /**
         * Write the file. On Linux and macOS only this user can read it. On Windows it has the
         * permissions of its folder.
         */
        bool Save(StringView t_Path, String& t_OutError) const;

        static bool Load(StringView t_Path, RemoteSession& t_Out, String& t_OutError);

        /** The session files in a folder, in name order. */
        static std::vector<String> FindFiles(StringView t_Folder);
    };
} // namespace Fling
