#include "FlingPaths.h"
#include "Logger.h"
#include "Strings/String.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace Fling
{

    int FlingPaths::MakeDir(const StringView t_Dir)
    {
        int Res = 0;
        const String Dir(t_Dir);

#if FLING_WINDOWS
        Res = _mkdir(Dir.c_str());
#else
        Res = mkdir(Dir.c_str(), 0755);
#endif

        return Res;
    }

    bool FlingPaths::DirExists(const StringView t_Dir)
    {
        struct stat info;

        const String Dir(t_Dir);
        int statRC = stat(Dir.c_str(), &info);
        if (statRC != 0)
        {
            if (errno == ENOENT)
            {
                return false;
            } // something along the path does not exist
            if (errno == ENOTDIR)
            {
                return false;
            } // something in path prefix is not a dir
            return false;
        }

        return (info.st_mode & S_IFDIR) ? 1 : 0;
    }

    void FlingPaths::GetCurrentWorkingDir(char* t_OutBuf, size_t t_BufSize)
    {
        // Normalize CWD to the directory that contains this executable.
        // Shipping builds use relative paths (Config/, Assets/, Logs/), so
        // loading must not depend on whichever directory the process was
        // launched from (IDE vs shell vs CI).
#if FLING_WINDOWS
        {
            GetModuleFileName(0, t_OutBuf, static_cast<DWORD>(t_BufSize));
            char* lastSlash = strrchr(t_OutBuf, '\\');
            if (lastSlash)
            {
                *lastSlash = 0; // End the string at the last slash character
                SetCurrentDirectory(t_OutBuf);
            }
        }
#elif FLING_LINUX
        {
            const ssize_t Len = readlink("/proc/self/exe", t_OutBuf, t_BufSize - 1);
            if (Len == -1)
            {
                F_LOG_FATAL("readlink(/proc/self/exe) error");
                return;
            }

            t_OutBuf[Len] = '\0';
            char* lastSlash = strrchr(t_OutBuf, '/');
            if (lastSlash)
            {
                *lastSlash = 0;
            }

            if (chdir(t_OutBuf) == -1)
            {
                F_LOG_FATAL("chdir() error");
                return;
            }

            F_LOG_TRACE("Current working dir: {}", t_OutBuf);
        }
#endif // FLING_LINUX
    }

    const String& FlingPaths::ExecutablePath()
    {
        static const String Path = []() -> String
        {
#if FLING_WINDOWS
            std::wstring Wide(32768, L'\0');
            const DWORD Length = GetModuleFileNameW(nullptr, Wide.data(), static_cast<DWORD>(Wide.size()));
            Wide.resize(Length);
            return PathToUtf8(std::filesystem::path(Wide));
#else
            std::error_code Error;
            return PathToUtf8(std::filesystem::read_symlink("/proc/self/exe", Error));
#endif
        }();
        return Path;
    }

    String FlingPaths::ResolveProjectPath(const StringView t_Path)
    {
        const String& Root = ProjectDir();
        if (t_Path.empty() || Root.empty())
        {
            return String(t_Path);
        }
        const std::filesystem::path Path = PathFromUtf8(t_Path);
        if (Path.is_absolute())
        {
            return String(t_Path);
        }
        return PathToUtf8(PathFromUtf8(Root) / Path);
    }

    bool FlingPaths::SaveFile(const StringView t_Path, const StringView t_Bytes, String& t_OutError)
    {
        const std::filesystem::path Path = PathFromUtf8(t_Path);
        if (Path.has_parent_path())
        {
            std::error_code Error;
            std::filesystem::create_directories(Path.parent_path(), Error);
            if (Error)
            {
                t_OutError = "cannot make the folder " + PathToUtf8(Path.parent_path()) + ": " + Error.message();
                return false;
            }
        }
        std::ofstream File(Path, std::ios::binary | std::ios::trunc);
        if (!File)
        {
            t_OutError = "cannot open " + String(t_Path) + " to write";
            return false;
        }
        File.write(t_Bytes.data(), static_cast<std::streamsize>(t_Bytes.size()));
        File.flush();
        if (!File)
        {
            t_OutError = "cannot write " + String(t_Path);
            return false;
        }
        return true;
    }
} // namespace Fling
