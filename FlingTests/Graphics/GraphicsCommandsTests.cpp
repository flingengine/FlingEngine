#include "FlingTypes.h"

#if WITH_DEV_TOOLS
#include "Json.h"
#include "RegisterGraphics.h"
#include "RemoteCommands.h"
#include "Screenshot.h"

#include <catch2/catch_all.hpp>

// The remote control commands of the renderer, in a process with no renderer. The frames themselves
// are tested by hand and by the --offscreen tests, which take their screenshots through the same call.

namespace
{
    using namespace Fling;

    struct Answer
    {
        bool Came = false;
        bool Ok = false;
        String Error;
    };

    RemoteReply Into(Answer& t_Out)
    {
        return RemoteReply([&t_Out](const bool t_Ok, int32, const StringView t_Error, const Json&)
                           { t_Out = Answer{true, t_Ok, String(t_Error)}; });
    }
} // namespace

TEST_CASE("The renderer's remote commands say when there is no renderer", "[remote]")
{
    RemoteCommands Commands;
    RegisterGraphicsCommands(Commands);

    Answer Camera;
    Commands.Run("camera", Json(), Into(Camera));
    REQUIRE(Camera.Came);
    REQUIRE_FALSE(Camera.Ok);
    REQUIRE_THAT(Camera.Error, Catch::Matchers::ContainsSubstring("--null-render"));

    Json Params = Json::Object();
    Params.Set("path", "shot.jpg");
    Answer WrongName;
    Commands.Run("screenshot", Params, Into(WrongName));
    REQUIRE(WrongName.Came);
    REQUIRE_THAT(WrongName.Error, Catch::Matchers::ContainsSubstring(".png"));
    REQUIRE_FALSE(Screenshot::HasPending());

    // The answer comes when a frame serves the request, or fails it
    Params.Set("path", "shot.png");
    Answer Shot;
    Commands.Run("screenshot", Params, Into(Shot));
    REQUIRE_FALSE(Shot.Came);
    Screenshot::FailPending("no renderer in this test");
    REQUIRE(Shot.Came);
    REQUIRE_FALSE(Shot.Ok);
    REQUIRE(Shot.Error == "no renderer in this test");
}
#endif // WITH_DEV_TOOLS
