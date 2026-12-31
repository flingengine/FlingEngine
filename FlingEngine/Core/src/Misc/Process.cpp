#include "Misc/Process.h"
#include "Platform.h"

#include <cerrno>
#include <cstring>
#include <filesystem>

#if FLING_LINUX
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if FLING_WINDOWS
#include <shellapi.h>
#endif

namespace Fling
{
#if FLING_WINDOWS
    namespace
    {
        /** One argument in the form that the C runtime of the new process reads back unchanged */
        std::wstring Quoted(const StringView t_Text)
        {
            const std::wstring Text = PathFromUtf8(t_Text).wstring();
            std::wstring Out = L"\"";
            size_t Slashes = 0;
            for (const wchar_t C : Text)
            {
                if (C == L'\\')
                {
                    ++Slashes;
                    continue;
                }
                // Backslashes are special only before a quote
                Out.append(C == L'"' ? Slashes * 2 + 1 : Slashes, L'\\');
                Slashes = 0;
                Out += C;
            }
            Out.append(Slashes * 2, L'\\');
            return Out + L"\"";
        }
    } // namespace

    ProcessResult
    RunProcess(const StringView t_Program, const std::vector<String>& t_Arguments, const StringView t_WorkingDir)
    {
        ProcessResult Result;
        std::filesystem::path Program = PathFromUtf8(t_Program);
        std::wstring CommandLine = Quoted(PathToUtf8(Program.make_preferred()));
        for (const String& Argument : t_Arguments)
        {
            CommandLine += L" " + Quoted(Argument);
        }

        SECURITY_ATTRIBUTES Inherit = {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE Read = nullptr;
        HANDLE Write = nullptr;
        if (!CreatePipe(&Read, &Write, &Inherit, 0))
        {
            Result.Output = "cannot make a pipe (error " + std::to_string(GetLastError()) + ")";
            return Result;
        }
        SetHandleInformation(Read, HANDLE_FLAG_INHERIT, 0);
        HANDLE NoInput =
            CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &Inherit, OPEN_EXISTING, 0, nullptr);

        STARTUPINFOEXW Startup = {};
        Startup.StartupInfo.cb = sizeof(Startup);
        Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        Startup.StartupInfo.hStdInput = NoInput;
        Startup.StartupInfo.hStdOutput = Write;
        Startup.StartupInfo.hStdError = Write;

        // The child inherits these handles only. Without the list it also gets the pipes of the calls that other
        // threads make now, and their reads do not end before this child does
        HANDLE Inherited[] = {Write, NoInput};
        const size_t InheritedCount = NoInput != INVALID_HANDLE_VALUE ? 2 : 1;
        SIZE_T ListSize = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &ListSize);
        std::vector<uint8> ListStorage(ListSize);
        const auto List = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(ListStorage.data());
        const bool bList = InitializeProcThreadAttributeList(List, 1, 0, &ListSize) != 0;
        const bool bHandles = bList && UpdateProcThreadAttribute(List,
                                                                 0,
                                                                 PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                                 Inherited,
                                                                 InheritedCount * sizeof(HANDLE),
                                                                 nullptr,
                                                                 nullptr) != 0;
        Startup.lpAttributeList = List;

        PROCESS_INFORMATION Info = {};
        const std::wstring Folder = PathFromUtf8(t_WorkingDir).wstring();
        const BOOL bStarted = bHandles && CreateProcessW(nullptr,
                                                         CommandLine.data(),
                                                         nullptr,
                                                         nullptr,
                                                         TRUE,
                                                         CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                                                         nullptr,
                                                         Folder.empty() ? nullptr : Folder.c_str(),
                                                         &Startup.StartupInfo,
                                                         &Info);
        const DWORD Error = GetLastError();
        if (bList)
        {
            DeleteProcThreadAttributeList(List);
        }
        CloseHandle(Write);
        CloseHandle(NoInput);
        if (!bStarted)
        {
            CloseHandle(Read);
            Result.Output = "cannot start " + String(t_Program) + " (error " + std::to_string(Error) + ")";
            return Result;
        }

        char Bytes[4096];
        DWORD Count = 0;
        while (ReadFile(Read, Bytes, sizeof(Bytes), &Count, nullptr) && Count > 0)
        {
            Result.Output.append(Bytes, Count);
        }
        CloseHandle(Read);
        WaitForSingleObject(Info.hProcess, INFINITE);
        DWORD Code = 0;
        GetExitCodeProcess(Info.hProcess, &Code);
        CloseHandle(Info.hThread);
        CloseHandle(Info.hProcess);
        Result.Started = true;
        Result.ExitCode = static_cast<int32>(Code);
        return Result;
    }

    bool OpenFolder(const StringView t_Folder)
    {
        std::filesystem::path Folder = PathFromUtf8(t_Folder);
        std::error_code Ignored;
        if (!std::filesystem::is_directory(Folder, Ignored))
        {
            return false;
        }
        // Explorer reads backslashes only
        const HINSTANCE Result =
            ShellExecuteW(nullptr, L"open", Folder.make_preferred().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        // A value of 32 or less is an error code
        return reinterpret_cast<INT_PTR>(Result) > 32;
    }
#elif FLING_LINUX
    ProcessResult
    RunProcess(const StringView t_Program, const std::vector<String>& t_Arguments, const StringView t_WorkingDir)
    {
        ProcessResult Result;
        // Everything the child needs is made before the fork: only async signal safe calls are allowed after it
        const String Program(t_Program);
        const String Folder(t_WorkingDir);
        std::vector<char*> Arguments = {const_cast<char*>(Program.c_str())};
        for (const String& Argument : t_Arguments)
        {
            Arguments.push_back(const_cast<char*>(Argument.c_str()));
        }
        Arguments.push_back(nullptr);

        // Output carries what the program writes. Failure carries errno when it could not start: exec closes it
        int Output[2] = {-1, -1};
        int Failure[2] = {-1, -1};
        if (pipe2(Output, O_CLOEXEC) != 0)
        {
            Result.Output = String("cannot make a pipe: ") + std::strerror(errno);
            return Result;
        }
        if (pipe2(Failure, O_CLOEXEC) != 0)
        {
            Result.Output = String("cannot make a pipe: ") + std::strerror(errno);
            close(Output[0]);
            close(Output[1]);
            return Result;
        }

        const pid_t Child = fork();
        if (Child == 0)
        {
            const int NoInput = open("/dev/null", O_RDONLY);
            dup2(NoInput, STDIN_FILENO);
            dup2(Output[1], STDOUT_FILENO);
            dup2(Output[1], STDERR_FILENO);
            if (Folder.empty() || chdir(Folder.c_str()) == 0)
            {
                execvp(Arguments[0], Arguments.data());
            }
            const int Error = errno;
            const ssize_t Ignored = write(Failure[1], &Error, sizeof(Error));
            (void)Ignored;
            _exit(127);
        }
        const int ForkError = errno;
        close(Output[1]);
        close(Failure[1]);
        if (Child < 0)
        {
            Result.Output = String("cannot start a process: ") + std::strerror(ForkError);
            close(Output[0]);
            close(Failure[0]);
            return Result;
        }

        auto ReadSome = [](const int t_File, void* t_Bytes, const size_t t_Size)
        {
            ssize_t Count = 0;
            do
            {
                Count = read(t_File, t_Bytes, t_Size);
            } while (Count < 0 && errno == EINTR);
            return Count;
        };
        int StartError = 0;
        const bool bFailed = ReadSome(Failure[0], &StartError, sizeof(StartError)) == sizeof(StartError);
        close(Failure[0]);
        char Bytes[4096];
        ssize_t Count = 0;
        while ((Count = ReadSome(Output[0], Bytes, sizeof(Bytes))) > 0)
        {
            Result.Output.append(Bytes, static_cast<size_t>(Count));
        }
        close(Output[0]);

        int Status = 0;
        while (waitpid(Child, &Status, 0) < 0 && errno == EINTR)
        {
        }
        if (bFailed)
        {
            Result.Output = "cannot start " + Program + ": " + std::strerror(StartError);
            return Result;
        }
        Result.Started = true;
        Result.ExitCode = WIFEXITED(Status) ? WEXITSTATUS(Status) : 128 + WTERMSIG(Status);
        return Result;
    }

    bool OpenFolder(const StringView t_Folder)
    {
        std::error_code Ignored;
        if (!std::filesystem::is_directory(PathFromUtf8(t_Folder), Ignored))
        {
            return false;
        }
        // Everything the children need is made before the fork: only async signal safe calls are allowed after it
        const String Folder(t_Folder);

        // Failure carries a byte when xdg-open could not start: exec closes it
        int Failure[2] = {-1, -1};
        if (pipe2(Failure, O_CLOEXEC) != 0)
        {
            return false;
        }

        // Two forks: the first child ends at once, so xdg-open is not our child and nothing has to wait for it
        const pid_t Child = fork();
        if (Child == 0)
        {
            const pid_t Opener = fork();
            if (Opener == 0)
            {
                setsid();
                const int Null = open("/dev/null", O_RDWR);
                dup2(Null, STDIN_FILENO);
                dup2(Null, STDOUT_FILENO);
                dup2(Null, STDERR_FILENO);
                execlp("xdg-open", "xdg-open", Folder.c_str(), static_cast<char*>(nullptr));
            }
            if (Opener <= 0)
            {
                const char Byte = 1;
                const ssize_t Written = write(Failure[1], &Byte, 1);
                (void)Written;
            }
            _exit(0);
        }
        close(Failure[1]);
        if (Child < 0)
        {
            close(Failure[0]);
            return false;
        }
        char Byte = 0;
        ssize_t Count = 0;
        do
        {
            Count = read(Failure[0], &Byte, 1);
        } while (Count < 0 && errno == EINTR);
        close(Failure[0]);
        while (waitpid(Child, nullptr, 0) < 0 && errno == EINTR)
        {
        }
        return Count == 0;
    }
#endif
} // namespace Fling
