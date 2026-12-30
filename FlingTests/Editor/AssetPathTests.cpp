#include "EditorWidgets.h"
#include "FlingPaths.h"

#include <catch2/catch_all.hpp>
#include <filesystem>

using namespace Fling;

TEST_CASE("Editor: a picked file is stored relative to the Assets folder", "[editor]")
{
    const std::filesystem::path Assets = std::filesystem::absolute(PathFromUtf8(FlingPaths::EngineAssetsDir()));
    String Path;
    REQUIRE(ToAssetPath(Assets / "Models" / "cube.obj", Path));
    CHECK(Path == "Models/cube.obj");

    // The file dialog can go to any folder
    CHECK_FALSE(ToAssetPath(Assets.root_path() / "a.json", Path));
    CHECK_FALSE(ToAssetPath(Assets.parent_path() / "a_folder_next_to_the_assets_folder" / "level.json", Path));
    CHECK_FALSE(ToAssetPath(Assets, Path));
    CHECK(Path == "Models/cube.obj");
}
