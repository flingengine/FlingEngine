#include "FlingTypes.h"

#if WITH_DEV_TOOLS
#include "AudioDevTool.h"
#include "DevTools/DevTools.h"
#include "Ecs/TypeRegistry.h"
#include "Game.h"
#include "Json.h"
#include "RunControls.h"
#include "World.h"

#include <catch2/catch_all.hpp>

using namespace Fling;

namespace
{
    class EmptyGame final : public Game
    {
    public:
        void Init(EntityStorage&) override {}
        void OnStartGame(EntityStorage&) override {}
        void OnStopGame(EntityStorage&) override {}
        void Shutdown(EntityStorage&) override {}
    };

    /** Runs "volume" with these params. Gives the error, or the volume of the answer as text. */
    String Volume(DevTools& t_Tools, const char* t_Params)
    {
        String Out = "no answer";
        t_Tools.Commands().Run("volume",
                               Json::Parse(t_Params),
                               DevReply([&Out](const bool t_Ok, DevError, const StringView t_Error, const Json& t_Json)
                                        { Out = t_Ok ? t_Json.DumpShort() : String(t_Error); }));
        return Out;
    }
} // namespace

TEST_CASE("The volume command does what the slider of the editor does", "[audio][remote]")
{
    World TestWorld(std::make_shared<EmptyGame>());
    std::unique_ptr<RunControls> Controls;
    const TypeRegistry Types;
    DevTools Tools(Types, []() {});
    Tools.CreateTools({[&Controls]()
                       {
                           return std::make_unique<AudioDevTool>([&Controls]() { return Controls.get(); });
                       }});
    CHECK_THAT(Volume(Tools, "{}"), Catch::Matchers::ContainsSubstring("did not start"));

    Controls = std::make_unique<RunControls>(RunSettings{}, TestWorld);
    CHECK_THAT(Volume(Tools, "{}"), Catch::Matchers::ContainsSubstring("1"));
    CHECK_THAT(Volume(Tools, R"({"master":0.25})"), Catch::Matchers::ContainsSubstring("0.25"));
    CHECK(Controls->MasterVolume() == 0.25f);

    for (const char* const Bad : {R"({"master":1.5})", R"({"master":-1})", R"({"master":"loud"})", R"({"master":[1]})"})
    {
        CAPTURE(Bad);
        CHECK_THAT(Volume(Tools, Bad), Catch::Matchers::ContainsSubstring("from 0 to 1"));
    }
    CHECK(Controls->MasterVolume() == 0.25f);
}
#endif // WITH_DEV_TOOLS
