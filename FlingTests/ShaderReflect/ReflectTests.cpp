#include "Misc/Process.h"
#include "ReflectHelpers.h"

#include <filesystem>
#include <fstream>

using namespace Fling;
using namespace ReflectTest;

namespace
{
    const StringView PlainVertex = "layout(location = 0) out vec2 uv; void main() { uv = vec2(0); }";
    const StringView PlainFragment =
        "layout(location = 0) in vec2 uv; layout(location = 0) out vec4 c; void main() { c = vec4(uv, 0, 1); }";
} // namespace

TEST_CASE("Reflection gives offsets, strides and the size of a uniform block", "[shaders]")
{
    const Result R = ReflectBlock("struct L { vec3 dir; float power; vec2 range; };\n"
                                  "layout(binding = 3) uniform Block { mat4 m; vec3 a; float b; vec4 c[2]; L l[3]; "
                                  "float last; } u;",
                                  "float x = u.b;");
    INFO(R.Error);
    REQUIRE(R.Ok);
    const ShaderBinding* Binding = R.Desc.FindBinding("u");
    REQUIRE(Binding != nullptr);
    CHECK(Binding->Kind == BindingKind::UniformBuffer);
    CHECK(Binding->Binding == 3);
    CHECK(Binding->Stages == StageBit(ShaderStage::Compute));
    const ShaderStruct* Block = R.Desc.FindStruct("Block");
    REQUIRE(Block != nullptr);
    REQUIRE(Block->Members.size() == 6);
    CHECK(Block->Members[1].Offset == 64);
    CHECK(Block->Members[2].Offset == 76);
    CHECK(Block->Members[3].Offset == 80);
    CHECK(Block->Members[3].ArrayCount == 2);
    CHECK(Block->Members[3].ArrayStride == 16);
    CHECK(Block->Members[4].StructName == "L");
    CHECK(Block->Members[4].ArrayStride == 32);
    CHECK(Block->Members[5].Offset == 208);
    // The shader needs 212 bytes. A std140 buffer is a multiple of 16
    CHECK(Block->Size == 224);
    CHECK(Binding->ElementSize == 224);
    REQUIRE(R.Desc.FindStruct("L") != nullptr);
    CHECK(R.Desc.FindStruct("L")->Size == 32);
}

TEST_CASE("A block with no variable name is known by its block name", "[shaders]")
{
    const Result R = ReflectBlock("layout(binding = 0) uniform Params { float a; };\n"
                                  "layout(std430, binding = 1) buffer Slots { uint slots[]; };",
                                  "slots[0] = uint(a);");
    REQUIRE(R.Ok);
    CHECK(R.Desc.FindBinding("Params") != nullptr);
    const ShaderBinding* Slots = R.Desc.FindBinding("Slots");
    REQUIRE(Slots != nullptr);
    CHECK(Slots->Element.Kind == ScalarKind::Uint);
    CHECK(Slots->ElementSize == 4);
    CHECK(Slots->StructName.empty());
}

TEST_CASE("A storage buffer is found in SPIR-V 1.0 and 1.3", "[shaders]")
{
    // 1.0 marks the struct BufferBlock, 1.3 has a StorageBuffer storage class
    const std::filesystem::path Folder = std::filesystem::path("Logs") / "ShaderReflectTests";
    std::filesystem::create_directories(Folder);
    const String Source = PathToUtf8(std::filesystem::absolute(Folder / "storage.comp"));
    {
        std::ofstream File(PathFromUtf8(Source));
        File << "#version 450\nstruct S { vec4 a; uint b; };\n"
                "layout(std430, binding = 2) buffer Data { S items[]; } data;\n"
                "layout(binding = 1, r32f) uniform writeonly image2D dst;\n"
                "layout(local_size_x = 8, local_size_y = 4) in;\n"
                "void main() { data.items[0].b = 1; imageStore(dst, ivec2(0), vec4(0)); }\n";
    }
    std::vector<ProgramDesc> Found;
    for (const char* Target : {"vulkan1.0", "vulkan1.1"})
    {
        const String Out = Source + "." + Target + ".spv";
        const ProcessResult Compiled =
            RunProcess(FLING_GLSLANG_VALIDATOR, {"-V", "--target-env", Target, "-o", Out, Source});
        INFO(Compiled.Output);
        REQUIRE(Compiled.Succeeded());
        std::vector<uint32> Code;
        String Error;
        REQUIRE(ReadShaderCode(Out, Code, Error));
        const ShaderReflect::StageCode Stage = {"storage.comp.spv", Code};
        ProgramDesc Desc;
        const bool bOk = ShaderReflect::ReflectProgram("storage", {&Stage, 1}, Desc, Error);
        INFO(Error);
        REQUIRE(bOk);
        const ShaderBinding* Data = Desc.FindBinding("data");
        REQUIRE(Data != nullptr);
        CHECK(Data->Kind == BindingKind::StorageBuffer);
        CHECK(Data->StructName == "S");
        CHECK(Data->ElementSize == 32);
        CHECK(Desc.FindBinding("dst")->Kind == BindingKind::StorageImage);
        CHECK(Desc.GroupSize[0] == 8);
        CHECK(Desc.GroupSize[1] == 4);
        Found.push_back(Desc);
    }
    CHECK(Found[0] == Found[1]);
    CHECK(Found[0].InterfaceHash() == Found[1].InterfaceHash());
}

TEST_CASE("The stages of a program are merged", "[shaders]")
{
    const StringView Shared = "layout(binding = 1) uniform U { vec4 tint; } u;\n"
                              "layout(push_constant) uniform P { vec2 scale; } p;\n";
    const Result R = Reflect(
        {{ShaderStage::Fragment,
          String(Shared) + "layout(binding = 0) uniform sampler2D t; layout(constant_id = 2) const uint N = 7;\n"
                           "layout(location = 0) in vec2 uv; layout(location = 0) out vec4 c;\n"
                           "void main() { c = texture(t, uv * p.scale) * u.tint * float(N); }"},
         {ShaderStage::Vertex,
          String(Shared) + "layout(location = 2) in vec3 position; layout(location = 0) out vec2 uv;\n"
                           "void main() { uv = p.scale; gl_Position = vec4(position, 1) * u.tint; }"}});
    INFO(R.Error);
    REQUIRE(R.Ok);
    // The vertex stage first, whatever the order they came in
    REQUIRE(R.Desc.Stages.size() == 2);
    CHECK(R.Desc.Stages[0].Stage == ShaderStage::Vertex);
    const uint32 Both = StageBit(ShaderStage::Vertex) | StageBit(ShaderStage::Fragment);
    REQUIRE(R.Desc.Bindings.size() == 2);
    CHECK(R.Desc.Bindings[0].Name == "t");
    CHECK(R.Desc.Bindings[0].Stages == StageBit(ShaderStage::Fragment));
    CHECK(R.Desc.Bindings[0].Shape == ImageShape::Image2D);
    CHECK(R.Desc.Bindings[1].Stages == Both);
    CHECK(R.Desc.Push.Stages == Both);
    CHECK(R.Desc.Push.Size == 8);
    REQUIRE(R.Desc.Inputs.size() == 1);
    CHECK(R.Desc.Inputs[0].Location == 2);
    CHECK(R.Desc.Inputs[0].Type == ShaderType{ScalarKind::Float, 3, 1});
    CHECK(R.Desc.Outputs.size() == 1);
    REQUIRE(R.Desc.Constants.size() == 1);
    CHECK(R.Desc.Constants[0].Id == 2);
    CHECK(R.Desc.Constants[0].DefaultBits == 7);
}

TEST_CASE("Stages that do not agree are an error", "[shaders]")
{
    auto Fails = [](const StringView t_Vertex, const StringView t_Fragment, const StringView t_Expected)
    {
        const Result R = Reflect({{ShaderStage::Vertex, t_Vertex}, {ShaderStage::Fragment, t_Fragment}});
        INFO(R.Error);
        CHECK_FALSE(R.Ok);
        CHECK(Has(R.Error, "Test/T"));
        CHECK(Has(R.Error, t_Expected));
    };
    const String V(PlainVertex);
    const String F(PlainFragment);
    Fails("layout(binding = 0) uniform U { vec4 a; } u;" + V,
          "layout(binding = 0) uniform U { vec3 a; } u;" + F,
          "do not agree on set 0, binding 0");
    Fails("layout(binding = 0) uniform U { vec4 a; } u;" + V,
          "layout(binding = 0) uniform sampler2D u;" + F,
          "do not agree on set 0, binding 0");
    Fails("layout(binding = 0) uniform U { vec4 a; } u;" + V,
          "layout(binding = 1) uniform U { vec4 a; } u;" + F,
          "u has binding 0 in one stage and binding 1");
    Fails("layout(push_constant) uniform P { vec4 a; } p;" + V,
          "layout(push_constant) uniform P { vec2 a; } p;" + F,
          "different push constant blocks");
    Fails("layout(constant_id = 0) const int N = 1;" + V,
          "layout(constant_id = 0) const int N = 2;" + F,
          "do not agree on constant_id 0");
    Fails("void main() {}", F, "reads uv at location 0, which the vertex shader does not write");
    Fails("layout(location = 0) out vec3 uv; void main() { uv = vec3(0); }", F, "with different types");
}

TEST_CASE("Two bindings with one number are an error", "[shaders]")
{
    const Result R = ReflectBlock("layout(binding = 0) uniform B { vec4 a; } b; layout(binding = 0) uniform A { vec4 "
                                  "a; } a;");
    CHECK_FALSE(R.Ok);
    INFO(R.Error);
    CHECK(Has(R.Error, "a and b both use set 0, binding 0"));
}

TEST_CASE("A program needs a vertex and a fragment shader, or a compute shader", "[shaders]")
{
    CHECK(Has(Reflect({{ShaderStage::Vertex, PlainVertex}}).Error, "a program is a vertex and a fragment shader"));
    const Result Two = Reflect({{ShaderStage::Vertex, PlainVertex}, {ShaderStage::Vertex, PlainVertex}});
    CHECK(Has(Two.Error, "two vertex shaders"));
}

TEST_CASE("Data that is not SPIR-V is an error, not a crash", "[shaders]")
{
    for (const std::vector<uint32>& Code : {std::vector<uint32>{},
                                            std::vector<uint32>{1, 2, 3},
                                            std::vector<uint32>{0x07230203, 0x10000, 0, 5, 0, 0xFFFF0011}})
    {
        const ShaderReflect::StageCode Stage = {"bad.comp.spv", Code};
        ProgramDesc Desc;
        String Error;
        CHECK_FALSE(ShaderReflect::ReflectProgram("bad", {&Stage, 1}, Desc, Error));
        CHECK_FALSE(Error.empty());
    }
}

TEST_CASE("A member with another layout in C++ is refused with a fix", "[shaders]")
{
    const String Matrix = HeaderError("layout(binding = 0) uniform Block { mat3 normals; } u;");
    CHECK(Has(Matrix, "Test/T: block Block, member normals (mat3)"));
    CHECK(Has(Matrix, "Use mat4, or mat3x4"));
    const String Floats = HeaderError("layout(binding = 0) uniform Block { float weights[4]; } u;");
    CHECK(Has(Floats, "member weights (float[4])"));
    CHECK(Has(Floats, "Use an array of vec4"));
    CHECK(Has(HeaderError("layout(binding = 0) uniform Block { uint ids[4]; } u;"), "Use an array of uvec4"));
    CHECK(Has(HeaderError("layout(row_major, binding = 0) uniform Block { mat4 m; } u;"), "row_major"));
    CHECK(Has(HeaderError("layout(std430, binding = 0) buffer Block { uint count; uint items[]; } u;"),
              "must be the only member"));
    CHECK(Has(HeaderError("layout(std430, binding = 0) buffer Block { vec3 items[]; } u;"), "Use an array of vec4"));
    CHECK(Has(HeaderError("layout(binding = 0) uniform sampler2D maps[4];"), "array of textures"));
    // The same types are fine where the layouts are equal
    CHECK(HeaderError("layout(std430, binding = 0) buffer Block { float weights[4]; mat3x4 m; } u;").empty());
    // glslang stores a bool of a block as a uint, and C++ gets a uint32
    CHECK(HeaderError("layout(binding = 0) uniform Block { bool on; } u;").empty());
}

TEST_CASE("Types and resources with no support are named in the error", "[shaders]")
{
    CHECK(Has(ReflectBlock("layout(binding = 0) uniform Block { double d; } u;").Error, "block Block, member d"));
    CHECK(Has(ReflectBlock("layout(binding = 0) uniform Block { vec4 a[2][3]; } u;").Error, "array of arrays"));
    CHECK(Has(ReflectBlock("layout(binding = 0) uniform texture2D t; layout(binding = 1) uniform sampler s;",
                           "vec4 c = textureLod(sampler2D(t, s), vec2(0), 0.0);")
                  .Error,
              "kind of resource that is not supported"));
}

TEST_CASE("Engine programs use set 0, and surfaces use set 1", "[shaders]")
{
    String Error;
    const Result SetOne = ReflectBlock("layout(set = 1, binding = 0) uniform Block { vec4 a; } u;");
    REQUIRE(SetOne.Ok);
    CHECK(SetOne.Desc.SetCount() == 2);
    CHECK_FALSE(ShaderReflect::CheckEngineSets(SetOne.Desc, Error));
    CHECK(Has(Error, "u is in descriptor set 1"));
    CHECK(ShaderReflect::CheckSurfaceSets(SetOne.Desc, Error));

    auto SurfaceError = [](const StringView t_Declarations)
    {
        const Result R = ReflectBlock(t_Declarations);
        REQUIRE(R.Ok);
        String Out;
        CHECK_FALSE(ShaderReflect::CheckSurfaceSets(R.Desc, Out));
        return Out;
    };
    CHECK(Has(SurfaceError("layout(set = 3, binding = 0) uniform sampler2D t;"), "A surface uses set 1"));
    // Set 2 has the lights of a transparent surface, under names of the engine
    CHECK(Has(SurfaceError("layout(set = 2, binding = 0) uniform sampler2D t;"), "a descriptor set of the engine"));
    CHECK(Has(SurfaceError("layout(set = 1, binding = 0) uniform A { vec4 a; }; layout(set = 1, binding = 1) uniform B "
                           "{ vec4 b; };"),
              "second uniform block"));
    CHECK(Has(SurfaceError("layout(set = 1, binding = 0) buffer A { vec4 a; };"), "one uniform block"));
    CHECK(Has(SurfaceError("layout(set = 1, binding = 0) uniform samplerCube t;"), "only sampler2D"));
    CHECK(Has(SurfaceError("struct S { vec4 a; }; layout(set = 1, binding = 0) uniform A { S s; };"), "parameter s"));
    CHECK(Has(SurfaceError("layout(push_constant) uniform A { vec4 a; } p;"), "push constants"));
}

TEST_CASE("The interface hash changes with the interface and not with the code", "[shaders]")
{
    const StringView Block = "layout(binding = 0) uniform B { vec4 a; float b; } u; layout(binding = 1) buffer O { "
                             "vec4 o; };";
    const Result First = ReflectBlock(Block, "o = u.a;");
    const Result OtherCode = ReflectBlock(Block, "o = u.a * u.b + 3.0;");
    const Result OtherName = ReflectBlock(
        "layout(binding = 0) uniform B { vec4 a; float c; } u; layout(binding = 1) buffer O { vec4 o; };", "o = u.a;");
    CHECK(First.Desc.InterfaceHash() == OtherCode.Desc.InterfaceHash());
    CHECK(First.Desc.InterfaceHash() != OtherName.Desc.InterfaceHash());
}

TEST_CASE("A member can have the name of a padding field", "[shaders]")
{
    const Result R = ReflectBlock("layout(binding = 0) uniform Block { float _pad0; vec3 a; float b; vec3 c; } u;");
    INFO(R.Error);
    REQUIRE(R.Ok);
    String Header;
    String Error;
    REQUIRE(ShaderReflect::GenerateHeader(R.Desc, Header, Error));
    CHECK(Has(Header, "float _pad0 = {};"));
    CHECK_FALSE(Has(Header, "uint32 _pad0["));
    CHECK(Has(Header, "uint32 _pad1[3] = {};"));
    CHECK(Has(Header, "uint32 _pad2["));
}
