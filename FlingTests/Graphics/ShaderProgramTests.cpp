#include "GraphicsPipeline.h"
#include "ShaderCompiler.h"
#include "ShaderProgram.h"
#include "ShaderReflect.h"
#include "Shaders/CubeMapReflections.h"
#include "Shaders/Deferred/deferred.h"
#include "Shaders/Ibl/brdf.h"
#include "Shaders/Ibl/prefilter.h"
#include "Shaders/imgui/ui.h"
#include "Shaders/Lighting/cluster.h"
#include "Shaders/Occlusion/cull.h"
#include "Shaders/Occlusion/hiz_downsample.h"
#include "Shaders/Particles/particle.h"
#include "Shaders/PBRDefault.h"
#include "Shaders/skybox/skybox.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

// The parts of ShaderProgram and GraphicsPipeline that need no device

using namespace Fling;

namespace
{
    bool Has(const StringView t_Text, const StringView t_Part)
    {
        return t_Text.find(t_Part) != StringView::npos;
    }

    struct Loaded
    {
        bool Ok = false;
        String Error;
        ProgramFile File;
        ShaderProgram::StageCodes Codes;
    };

    Loaded Load(const StringView t_Dir, const ProgramDesc& t_Desc)
    {
        Loaded Out;
        Out.Ok = ShaderProgram::LoadFiles(t_Dir, t_Desc.Name, &t_Desc, Out.File, Out.Codes, Out.Error);
        return Out;
    }

    /** A copy of the compiled files of the lighting program, which a test can damage */
    std::filesystem::path CopyShaders()
    {
        const std::filesystem::path Folder = "Logs/ShaderProgramTests";
        std::filesystem::remove_all(Folder);
        std::filesystem::create_directories(Folder / "Deferred");
        for (const char* Name : {"deferred.program", "deferred.vert.spv", "deferred.frag.spv"})
        {
            std::filesystem::copy_file(PathFromUtf8(FLING_TEST_SHADER_DIR) / "Deferred" / Name,
                                       Folder / "Deferred" / Name);
        }
        return Folder;
    }
} // namespace

TEST_CASE("Each generated header has the interface that reflection finds in its shaders", "[shaders]")
{
    const ProgramDesc* Descs[] = {&Shaders::CubeMapReflections::Desc(),
                                  &Shaders::Deferred::deferred::Desc(),
                                  &Shaders::Ibl::brdf::Desc(),
                                  &Shaders::Ibl::prefilter::Desc(),
                                  &Shaders::Lighting::cluster::Desc(),
                                  &Shaders::Occlusion::cull::Desc(),
                                  &Shaders::Occlusion::hiz_downsample::Desc(),
                                  &Shaders::Particles::particle::Desc(),
                                  &Shaders::PBRDefault::Desc(),
                                  &Shaders::imgui::ui::Desc(),
                                  &Shaders::skybox::skybox::Desc()};
    for (const ProgramDesc* Generated : Descs)
    {
        INFO(Generated->Name);
        const Loaded Files = Load(FLING_TEST_SHADER_DIR, *Generated);
        INFO(Files.Error);
        REQUIRE(Files.Ok);
        std::vector<ShaderReflect::StageCode> Stages;
        for (size_t i = 0; i < Files.Codes.size(); ++i)
        {
            Stages.push_back({Generated->Stages[i].File, Files.Codes[i]});
        }
        ProgramDesc Reflected;
        String Error;
        const bool bReflected = ShaderReflect::ReflectProgram(Generated->Name, Stages, Reflected, Error);
        INFO(Error);
        REQUIRE(bReflected);
        CHECK(Reflected == *Generated);
        CHECK(Files.File.Desc == *Generated);
    }
    CHECK(Shaders::Deferred::deferred::Desc().InterfaceHash() == Shaders::Deferred::deferred::InterfaceHash);
}

TEST_CASE("A running game compiles a shader to the same code as the build", "[shaders]")
{
    const Loaded Files = Load(FLING_TEST_SHADER_DIR, Shaders::Deferred::deferred::Desc());
    REQUIRE(Files.Ok);
    const ShaderCompiler Compiler(FLING_GLSLANG_VALIDATOR, {FLING_TEST_SHADER_SOURCE_DIR});
    std::vector<uint32> Code;
    String Error;
    const bool bCompiled = Compiler.CompileFile(
        String(FLING_TEST_SHADER_SOURCE_DIR) + "/Deferred/deferred.frag", ShaderStage::Fragment, Code, Error);
    INFO(Error);
    REQUIRE(bCompiled);
    CHECK(Code == Files.Codes[1]);
}

TEST_CASE("Compiled shaders that are missing, damaged or old are an error with the file name", "[shaders]")
{
    const ProgramDesc& Desc = Shaders::Deferred::deferred::Desc();
    const std::filesystem::path Folder = CopyShaders();
    const String Dir = PathToUtf8(Folder);
    const std::filesystem::path Fragment = Folder / "Deferred" / "deferred.frag.spv";
    REQUIRE(Load(Dir, Desc).Ok);

    SECTION("a .spv of another build")
    {
        // Not copy_options::overwrite_existing: the library of MinGW refuses a file that exists
        std::filesystem::remove(Fragment);
        std::filesystem::copy_file(PathFromUtf8(FLING_TEST_SHADER_DIR) / "skybox" / "skybox.frag.spv", Fragment);
        const Loaded Files = Load(Dir, Desc);
        CHECK_FALSE(Files.Ok);
        CHECK(Has(Files.Error, "deferred.frag.spv does not match"));
    }
    SECTION("a missing .spv")
    {
        std::filesystem::remove(Fragment);
        const Loaded Files = Load(Dir, Desc);
        CHECK_FALSE(Files.Ok);
        CHECK(Has(Files.Error, "cannot open"));
        CHECK(Has(Files.Error, "deferred.frag.spv"));
    }
    SECTION("an empty .spv, and one that was cut")
    {
        for (const uintmax_t Size : {uintmax_t{0}, uintmax_t{10}, uintmax_t{40}})
        {
            std::filesystem::resize_file(Fragment, Size);
            const Loaded Files = Load(Dir, Desc);
            CHECK_FALSE(Files.Ok);
            CHECK(Has(Files.Error, "deferred.frag.spv"));
            std::filesystem::remove(Fragment);
            std::filesystem::copy_file(PathFromUtf8(FLING_TEST_SHADER_DIR) / "Deferred" / "deferred.frag.spv",
                                       Fragment);
        }
    }
    SECTION("a missing .program")
    {
        std::filesystem::remove(Folder / "Deferred" / "deferred.program");
        const Loaded Files = Load(Dir, Desc);
        CHECK_FALSE(Files.Ok);
        CHECK(Has(Files.Error, "deferred.program"));
    }
    SECTION("shaders with another interface than the header")
    {
        ProgramDesc Changed = Desc;
        Changed.Structs[0].Members[0].Offset += 16;
        const Loaded Files = Load(Dir, Changed);
        CHECK_FALSE(Files.Ok);
        CHECK(Has(Files.Error, "another interface"));
        CHECK(Has(Files.Error, "deferred.program"));
    }
}

TEST_CASE("A program takes the vertex inputs that it reads, by location", "[shaders]")
{
    static constexpr VertexField Fields[] = {
        {0, VK_FORMAT_R32G32_SFLOAT, 0}, {1, VK_FORMAT_R32G32_SFLOAT, 8}, {2, VK_FORMAT_R8G8B8A8_UNORM, 16}};
    static constexpr VertexLayout Layout = {20, Fields};
    std::vector<VkVertexInputAttributeDescription> Inputs;
    String Error;

    REQUIRE(GraphicsPipeline::SelectInputs(Shaders::imgui::ui::Desc(), &Layout, Inputs, Error));
    REQUIRE(Inputs.size() == 3);
    CHECK(Inputs[2].location == 2);
    CHECK(Inputs[2].offset == 16);
    // The shader reads a vec4, and the memory has four bytes: only the layout knows
    CHECK(Inputs[2].format == VK_FORMAT_R8G8B8A8_UNORM);

    // No inputs: no vertex state, whatever the layout
    REQUIRE(GraphicsPipeline::SelectInputs(Shaders::skybox::skybox::Desc(), &Layout, Inputs, Error));
    CHECK(Inputs.empty());
    CHECK(GraphicsPipeline::SelectInputs(Shaders::skybox::skybox::Desc(), nullptr, Inputs, Error));

    static constexpr VertexLayout Short = {20, std::span(Fields).first(2)};
    CHECK_FALSE(GraphicsPipeline::SelectInputs(Shaders::imgui::ui::Desc(), &Short, Inputs, Error));
    CHECK(Has(Error, "inColor at location 2"));
    CHECK_FALSE(GraphicsPipeline::SelectInputs(Shaders::imgui::ui::Desc(), nullptr, Inputs, Error));
}
