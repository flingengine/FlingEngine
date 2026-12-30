#include "FlingPaths.h"
#include "Model.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

using namespace Fling;

namespace
{
    /**
     * An OBJ file in the assets folder, removed at the end of the test. Loads with no device. The temp folder may
     * be on another drive than the assets (Windows), and then no asset path reaches it.
     */
    struct TempObj
    {
        String Name;
        std::filesystem::path File;

        TempObj(const StringView t_Name, const StringView t_Text)
            : Name(t_Name), File(PathFromUtf8(FlingPaths::EngineAssetsDir()) / PathFromUtf8(t_Name))
        {
            std::ofstream(File, std::ios::binary) << t_Text;
        }

        ~TempObj() { std::filesystem::remove(File); }

        Model Load() const { return Model{AssetPath(Name)}; }
    };
} // namespace

TEST_CASE("A model with no normals and no texture coordinates gets face normals", "[model]")
{
    const TempObj Obj("fling_bare.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    const Model Loaded = Obj.Load();

    REQUIRE(Loaded.GetVertexCount() == 3);
    for (const Vertex& Each : Loaded.GetVerts())
    {
        CHECK(Each.Normal == glm::vec3(0.0f, 0.0f, 1.0f));
        CHECK(Each.TexCoord == glm::vec2(0.0f, 0.0f));
    }
}

TEST_CASE("A model with a face index past the last vertex leaves out that triangle", "[model]")
{
    const TempObj Obj("fling_bad_index.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 99\nf 1 2 3\n");
    const Model Loaded = Obj.Load();

    CHECK(Loaded.GetVertexCount() == 3);
    CHECK(Loaded.GetIndexCount() == 3);
}
