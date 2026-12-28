#include "ShaderReloader.h"

#if WITH_SHADER_RELOAD

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

using namespace Fling;

namespace
{
    constexpr const char* Good = "void Surface(in SurfaceInput i, inout SurfaceOutput o) { o.Albedo = vec3(0.5); }\n";
    constexpr const char* Bad = "void Surface(in SurfaceInput i, inout SurfaceOutput o) { o.Albedo = oops; }\n";

    /** The reloader can look at any moment, so it must never find the file part written. */
    void WriteText(const std::filesystem::path& t_Path, const StringView t_Text)
    {
        std::filesystem::path Part = t_Path;
        Part += ".part";
        std::ofstream(Part, std::ios::binary) << t_Text;
        std::filesystem::rename(Part, t_Path);
    }

    /** Take changes until one passes the test. There is no fixed time for a compile, so the limit is long. */
    bool WaitFor(ShaderReloader& t_Reloader, const std::function<bool(const ShaderReloader::Changes&)>& t_Test)
    {
        const auto End = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (std::chrono::steady_clock::now() < End)
        {
            if (t_Test(t_Reloader.Take()))
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
} // namespace

TEST_CASE("The shader reloader compiles a changed surface and reports a changed file", "[shaders][surface][threads]")
{
    const std::filesystem::path Assets = "Logs/ShaderReloaderTests";
    std::filesystem::remove_all(Assets);
    std::filesystem::create_directories(Assets / "Materials");
    WriteText(Assets / "Materials/A.surface", Good);
    WriteText(Assets / "Materials/A.mat", "{}");

    ShaderReloader Reloader(ProgramCompiler(FLING_GLSLANG_VALIDATOR, FLING_TEST_SHADER_SOURCE_DIR, PathToUtf8(Assets)),
                            std::chrono::milliseconds(10));
    Reloader.WatchSurface("Materials/A.surface");
    Reloader.WatchFile("Materials/A.mat");

    ShaderReloader::Result Last;
    const auto TakeSurface = [&](const ShaderReloader::Changes& t_Changes)
    {
        if (t_Changes.Programs.empty())
        {
            return false;
        }
        Last = t_Changes.Programs.back();
        return true;
    };

    // Asked for: no change is necessary
    Reloader.CompileNow("Materials/A.surface");
    REQUIRE(WaitFor(Reloader, TakeSurface));
    INFO(Last.Error);
    CHECK(Last.Name == "Materials/A.surface");
    CHECK(Last.Error.empty());
    CHECK(Last.Program.Codes.size() == 2);

    WriteText(Assets / "Materials/A.surface", String(Bad) + "// longer\n");
    REQUIRE(WaitFor(Reloader, TakeSurface));
    CHECK(Last.Error.find("Materials/A.surface:1:") != String::npos);

    WriteText(Assets / "Materials/A.surface", Good);
    REQUIRE(WaitFor(Reloader, TakeSurface));
    CHECK(Last.Error.empty());

    WriteText(Assets / "Materials/A.mat", "{ \"params\": {} }");
    CHECK(WaitFor(Reloader,
                  [](const ShaderReloader::Changes& t_Changes)
                  { return t_Changes.Files == std::vector<String>{"Materials/A.mat"}; }));
}

#endif
