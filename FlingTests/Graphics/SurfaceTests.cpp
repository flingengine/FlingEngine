#include "FlingPaths.h"
#include "Material.h"
#include "MaterialParams.h"
#include "ProgramCompiler.h"
#include "ShaderProgram.h"
#include "Shaders/Materials/Default.h"
#include "SurfaceLibrary.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <filesystem>

// The parts of surfaces and materials that need no device

using namespace Fling;

namespace
{
    constexpr uint32 FloatSize = 4;

    bool Has(const StringView t_Text, const StringView t_Part)
    {
        return t_Text.find(t_Part) != StringView::npos;
    }

    template <typename T>
    T ReadAt(const std::vector<uint8>& t_Bytes, const size_t t_Offset)
    {
        REQUIRE(t_Offset + sizeof(T) <= t_Bytes.size());
        T Out;
        std::memcpy(&Out, t_Bytes.data() + t_Offset, sizeof(T));
        return Out;
    }

    ShaderMember Member(const char* t_Name, const ShaderType& t_Type, const uint32 t_Offset)
    {
        ShaderMember Out;
        Out.Name = t_Name;
        Out.Type = t_Type;
        Out.Offset = t_Offset;
        Out.Size = t_Type.Rows * FloatSize;
        return Out;
    }

    /** Every surface that the build compiled */
    std::vector<ProgramFile> BuiltSurfaces()
    {
        std::vector<ProgramFile> Out;
        const std::filesystem::path Dir = PathFromUtf8(FLING_TEST_SHADER_DIR);
        for (const auto& Entry : std::filesystem::recursive_directory_iterator(Dir))
        {
            String Name = PathToUtf8(std::filesystem::relative(Entry.path(), Dir));
            std::ranges::replace(Name, '\\', '/');
            if (!Name.ends_with(".surface.program"))
            {
                continue;
            }
            Name.resize(Name.size() - StringView(".program").size());
            ShaderProgram::StageCodes Codes;
            String Error;
            const bool bLoaded =
                ShaderProgram::LoadFiles(FLING_TEST_SHADER_DIR, Name, nullptr, Out.emplace_back(), Codes, Error);
            INFO(Error);
            REQUIRE(bLoaded);
        }
        return Out;
    }
} // namespace

TEST_CASE("Material parameters go to their place in the block by name", "[shaders][surface]")
{
    ShaderStruct Block;
    Block.Size = 160;
    Block.Members = {Member("color", {ScalarKind::Float, 3, 1}, 0), Member("amount", {}, 12)};
    Block.Members.push_back(Member("count", {ScalarKind::Int}, 16));
    Block.Members.push_back(Member("mask", {ScalarKind::Uint}, 20));
    ShaderMember List = Member("list", {}, 32);
    List.ArrayCount = 3;
    List.ArrayStride = 16;
    ShaderMember Matrix = Member("turn", {ScalarKind::Float, 3, 3}, 80);
    Matrix.MatrixStride = 16;
    Block.Members.push_back(List);
    Block.Members.push_back(Matrix);

    Material::Params Params = {{"color", {0.25, 0.5, 0.75}},
                               {"amount", {2.0}},
                               {"count", {-7.0}},
                               {"mask", {4294967295.0}},
                               {"list", {1.0, 2.0, 3.0}},
                               {"turn", {1, 2, 3, 4, 5, 6, 7, 8, 9}}};
    std::vector<String> Problems;

    SECTION("all types")
    {
        const std::vector<uint8> Bytes = MaterialParams::Pack(Block, Params, Problems);
        CHECK(Problems.empty());
        REQUIRE(Bytes.size() == 160);
        CHECK(ReadAt<float>(Bytes, 8) == 0.75f);
        CHECK(ReadAt<float>(Bytes, 12) == 2.0f);
        CHECK(ReadAt<int32>(Bytes, 16) == -7);
        CHECK(ReadAt<uint32>(Bytes, 20) == 4294967295u);
        CHECK(ReadAt<float>(Bytes, 48) == 2.0f);
        CHECK(ReadAt<float>(Bytes, 64) == 3.0f);
        // Column 1, row 2
        CHECK(ReadAt<float>(Bytes, 80 + 16 + 8) == 6.0f);
        // Padding is 0, so equal materials have equal bytes
        CHECK(ReadAt<float>(Bytes, 36) == 0.0f);
    }
    SECTION("a parameter moved, and one is new")
    {
        Block.Members[1].Offset = 24;
        Block.Members.push_back(Member("added", {}, 12));
        const std::vector<uint8> Bytes = MaterialParams::Pack(Block, Params, Problems);
        CHECK(ReadAt<float>(Bytes, 24) == 2.0f);
        CHECK(ReadAt<float>(Bytes, 12) == 0.0f);
        REQUIRE(Problems.size() == 1);
        CHECK(Has(Problems[0], "added (float) has no value"));
    }
    SECTION("a name that the surface does not have")
    {
        Params["extra"] = {1.0};
        MaterialParams::Pack(Block, Params, Problems);
        REQUIRE(Problems.size() == 1);
        CHECK(Has(Problems[0], "no parameter extra"));
    }
    SECTION("the wrong count")
    {
        Params["color"] = {1.0, 1.0};
        const std::vector<uint8> Bytes = MaterialParams::Pack(Block, Params, Problems);
        REQUIRE(Problems.size() == 1);
        CHECK(Has(Problems[0], "color (vec3) needs 3 number(s), not 2"));
        CHECK(ReadAt<float>(Bytes, 0) == 0.0f);
    }
    SECTION("numbers that the type cannot hold")
    {
        Params["count"] = {2147483648.0};
        Params["mask"] = {-1.0};
        Params["amount"] = {1.0e300};
        CHECK(ReadAt<int32>(MaterialParams::Pack(Block, Params, Problems), 16) == 0);
        CHECK(Problems.size() == 3);
        Problems.clear();
        Params["count"] = {1.5};
        MaterialParams::Pack(Block, Params, Problems);
        CHECK(Problems.size() == 3);
    }
}

TEST_CASE("A material file names a surface, or uses the default one", "[shaders][surface]")
{
    Material Rust(AssetPath("Materials/Rust.mat"));
    CHECK(Rust.GetSurface() == "Materials/Rust.surface");
    REQUIRE(Rust.GetParams().contains("rustColor"));
    CHECK(Rust.GetParams().find("rustColor")->second.size() == 4);
    CHECK(Rust.GetTextures().contains("baseMap"));

    // Only a change makes work for the renderer, and a value does not need new bindings
    const uint32 Params = Rust.GetParamVersion();
    const uint32 Bindings = Rust.GetBindingVersion();
    const double Amount = Rust.GetParams().find("amount")->second[0];
    Rust.SetParam("amount", Amount);
    CHECK(Rust.GetParamVersion() == Params);
    Rust.SetParam("amount", Amount + 0.1);
    CHECK(Rust.GetParamVersion() != Params);
    CHECK(Rust.GetBindingVersion() == Bindings);
    Rust.SetTexture("baseMap", "Textures/white_1x1.png");
    CHECK(Rust.GetBindingVersion() != Bindings);

    // The file wins over what was set
    REQUIRE(Rust.Reload());
    CHECK(Rust.GetParams().find("amount")->second[0] == Amount);

    // A file older than surfaces has its textures at the top
    const Material Bronze(AssetPath("Materials/Bronze.mat"));
    CHECK(Bronze.GetSurface() == Material::DefaultSurface);
    CHECK(Bronze.GetTextures().size() == 4);
    CHECK(Bronze.GetTextures().contains("albedo"));
}

TEST_CASE("Every surface has the engine data of the default surface", "[shaders][surface]")
{
    const ProgramDesc& Default = Shaders::Materials::Default::Desc();
    CHECK(Default.Name == Material::DefaultSurface);
    const std::vector<ProgramFile> Surfaces = BuiltSurfaces();
    REQUIRE(Surfaces.size() >= 2);
    for (const ProgramFile& Each : Surfaces)
    {
        INFO(Each.Desc.Name);
        String Error;
        const bool bSame = SurfaceLibrary::CheckInterface(Default, Each.Desc, Error);
        INFO(Error);
        CHECK(bSame);
    }

    // Another engine block is refused: the descriptor sets of the meshes do not fit it
    ProgramDesc Changed = Default;
    Changed.Structs[0].Members[0].Offset += 4;
    String Error;
    CHECK_FALSE(SurfaceLibrary::CheckInterface(Default, Changed, Error));
    CHECK(Has(Error, "build the C++ code again"));
    Changed = Default;
    Changed.Bindings[0].Stages = 0;
    CHECK_FALSE(SurfaceLibrary::CheckInterface(Default, Changed, Error));
    Changed = Default;
    Changed.Outputs.pop_back();
    CHECK_FALSE(SurfaceLibrary::CheckInterface(Default, Changed, Error));
}

TEST_CASE("A running game compiles a surface to the same files as the build", "[shaders][surface]")
{
    const String Shaders = FLING_TEST_SHADER_SOURCE_DIR;
    const ProgramCompiler Compiler(FLING_GLSLANG_VALIDATOR, Shaders, Shaders + "/..");
    for (const ProgramFile& Built : BuiltSurfaces())
    {
        INFO(Built.Desc.Name);
        CompiledProgram Made;
        String Error;
        const bool bCompiled = Compiler.CompileSurface(Built.Desc.Name, Made, Error);
        INFO(Error);
        REQUIRE(bCompiled);
        CHECK(Made.File.ToText() == Built.ToText());
    }
}
