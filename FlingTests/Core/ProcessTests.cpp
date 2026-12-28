#include "Misc/Process.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>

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
