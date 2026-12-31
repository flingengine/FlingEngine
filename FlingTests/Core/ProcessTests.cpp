#include "Misc/Process.h"
#include "Platform.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace Fling;

TEST_CASE("RunProcess gives the output and the exit code", "[process]")
{
    const ProcessResult Echo = RunProcess(FLING_TEST_CMAKE, {"-E", "echo", "two words", "a \"quote\"", "end\\"});
    INFO(Echo.Output);
    CHECK(Echo.Succeeded());
    CHECK(Echo.Output.starts_with("two words a \"quote\" end\\"));

    const ProcessResult Fails = RunProcess(FLING_TEST_CMAKE, {"-E", "false"});
    CHECK(Fails.Started);
    CHECK(Fails.ExitCode == 1);
    CHECK_FALSE(Fails.Succeeded());
}

TEST_CASE("RunProcess runs in the folder it is given", "[process]")
{
    std::filesystem::create_directories("Logs");
    const String Folder = PathToUtf8(std::filesystem::absolute("Logs"));
    const ProcessResult Result = RunProcess(FLING_TEST_CMAKE, {"-E", "touch", "process-test.txt"}, Folder);
    CHECK(Result.Succeeded());
    CHECK(std::filesystem::remove("Logs/process-test.txt"));
}

TEST_CASE("RunProcess says when a program does not start", "[process]")
{
    const ProcessResult Missing = RunProcess("no-such-program-at-all", {});
    CHECK_FALSE(Missing.Started);
    CHECK_FALSE(Missing.Succeeded());
    CHECK(Missing.Output.find("no-such-program-at-all") != String::npos);
}

TEST_CASE("OpenFolder refuses a folder that does not exist", "[process]")
{
    CHECK_FALSE(OpenFolder("no-such-folder-at-all"));
}

#if FLING_LINUX
TEST_CASE("OpenFolder gives the folder to xdg-open and does not wait", "[process]")
{
    // A stand-in for xdg-open, first on PATH, that stays open as a file manager does
    const std::filesystem::path Root = std::filesystem::absolute("Logs/open-folder-test");
    std::filesystem::remove_all(Root);
    std::filesystem::create_directories(Root / "two words");
    const std::filesystem::path Fake = Root / "xdg-open";
    std::ofstream(Fake) << "#!/bin/sh\nprintf %s \"$1\" > \"$(dirname \"$0\")/opened.tmp\"\n"
                           "mv \"$(dirname \"$0\")/opened.tmp\" \"$(dirname \"$0\")/opened\"\nsleep 3\n";
    std::filesystem::permissions(Fake, std::filesystem::perms::owner_all);
    const String OldPath = std::getenv("PATH");
    setenv("PATH", (Root.string() + ":" + OldPath).c_str(), 1);

    const String Folder = PathToUtf8(Root / "two words");
    const auto Start = std::chrono::steady_clock::now();
    const bool bOpened = OpenFolder(Folder);
    const auto Took = std::chrono::steady_clock::now() - Start;
    setenv("PATH", OldPath.c_str(), 1);
    CHECK(bOpened);
    CHECK(Took < std::chrono::seconds(2));

    while (!std::filesystem::exists(Root / "opened") &&
           std::chrono::steady_clock::now() - Start < std::chrono::seconds(10))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    String Opened;
    std::getline(std::ifstream(Root / "opened"), Opened);
    CHECK(Opened == Folder);
}
#endif

#if FLING_WINDOWS
TEST_CASE("A child of RunProcess gets only its own handles", "[process]")
{
    // A pipe that any child can inherit, as the pipe of another RunProcess call is for a moment
    SECURITY_ATTRIBUTES Inherit = {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE Read = nullptr;
    HANDLE Write = nullptr;
    REQUIRE(CreatePipe(&Read, &Write, &Inherit, 0));

    std::thread Sleeper([] { RunProcess(FLING_TEST_CMAKE, {"-E", "sleep", "5"}); });
    Sleep(2000);

    // With no other writer, the pipe is broken now
    CloseHandle(Write);
    DWORD Available = 0;
    const BOOL bPeeked = PeekNamedPipe(Read, nullptr, 0, nullptr, &Available, nullptr);
    const DWORD Error = GetLastError();
    CHECK_FALSE(bPeeked);
    CHECK(Error == ERROR_BROKEN_PIPE);

    Sleeper.join();
    CloseHandle(Read);
}
#endif
