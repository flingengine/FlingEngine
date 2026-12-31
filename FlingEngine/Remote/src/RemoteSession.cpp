#include "FlingPaths.h"
#include "Json.h"
#include "Platform.h"
#include "Random.h"
#include "RemoteSession.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

#if !FLING_WINDOWS
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Fling
{
    String RemoteSession::MakeToken()
    {
        String Token;
        for (int i = 0; i < 4; ++i)
        {
            char Part[9];
            // Not the seeded generator: a token that --seed repeats is no secret
            std::snprintf(Part, sizeof(Part), "%08x", Random::MakeEntropySeed());
            Token += Part;
        }
        return Token;
    }

    String RemoteSession::DefaultFolder()
    {
        return FlingPaths::ProjectSavedDir() + "/Remote";
    }

    String RemoteSession::PathFor(const StringView t_Folder, const uint16 t_Port)
    {
        return String(t_Folder) + "/" + std::to_string(t_Port) + ".json";
    }

    bool RemoteSession::Save(const StringView t_Path, String& t_OutError) const
    {
        Json Doc = Json::Object();
        Doc.Set("port", static_cast<int>(Port));
        Doc.Set("token", Token);
        const String Text = Doc.Dump() + "\n";

        // An old file (of a run that crashed) can be open to others: never write the token into it
        std::error_code Ignored;
        std::filesystem::remove(PathFromUtf8(t_Path), Ignored);
#if FLING_WINDOWS
        return FlingPaths::SaveFile(t_Path, Text, t_OutError);
#else
        std::filesystem::create_directories(PathFromUtf8(t_Path).parent_path(), Ignored);
        // O_EXCL: a file or a link that appears at this moment is not ours
        const int File = open(String(t_Path).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (File < 0)
        {
            t_OutError = "cannot make " + String(t_Path) + ": " + std::strerror(errno);
            return false;
        }
        const bool bWritten = write(File, Text.data(), Text.size()) == static_cast<ssize_t>(Text.size());
        const bool bClosed = close(File) == 0;
        if (!bWritten || !bClosed)
        {
            t_OutError = "cannot write " + String(t_Path);
            return false;
        }
        return true;
#endif
    }

    bool RemoteSession::Load(const StringView t_Path, RemoteSession& t_Out, String& t_OutError)
    {
        std::error_code Error;
        if (!std::filesystem::is_regular_file(PathFromUtf8(t_Path), Error))
        {
            t_OutError = "there is no session file " + String(t_Path);
            return false;
        }
        Json Doc;
        if (!Doc.LoadFromFile(t_Path))
        {
            t_OutError = String(t_Path) + " is not a session file";
            return false;
        }
        const uint64 Port = Doc.GetUInt64("port");
        t_Out.Token = Doc.GetString("token");
        if (Port == 0 || Port > 65535 || t_Out.Token.empty())
        {
            t_OutError = String(t_Path) + " is not a session file";
            return false;
        }
        t_Out.Port = static_cast<uint16>(Port);
        return true;
    }

    std::vector<String> RemoteSession::FindFiles(const StringView t_Folder)
    {
        std::vector<String> Files;
        std::error_code Error;
        for (auto It = std::filesystem::directory_iterator(PathFromUtf8(t_Folder), Error);
             !Error && It != std::filesystem::directory_iterator();
             It.increment(Error))
        {
            if (It->path().extension() == ".json")
            {
                Files.push_back(PathToUtf8(It->path()));
            }
        }
        std::sort(Files.begin(), Files.end());
        return Files;
    }
} // namespace Fling
