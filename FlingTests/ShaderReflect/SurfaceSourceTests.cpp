#include "ProgramCompiler.h"
#include "ReflectHelpers.h"
#include "SurfaceSource.h"

#include <filesystem>
#include <fstream>

using namespace Fling;
using namespace ReflectTest;

namespace
{
    const StringView VertexTemplate = "#version 450\n"
                                      "#extension GL_GOOGLE_cpp_style_line_directive : require\n"
                                      "struct VertexInput { float Time; }; struct VertexOutput { vec3 WorldOffset; };\n"
                                      "#pragma fling surface\n"
                                      "void main() {\n"
                                      "    VertexOutput o = VertexOutput(vec3(0));\n"
                                      "#if FLING_HAS_VERTEX\n"
                                      "    Vertex(VertexInput(0), o);\n"
                                      "#endif\n"
                                      "    gl_Position = vec4(o.WorldOffset * FLING_MAX_OFFSET, 1);\n"
                                      "}\n";
    const StringView FragmentTemplate =
        "#version 450\n"
        "#extension GL_GOOGLE_cpp_style_line_directive : require\n"
        "struct SurfaceInput { vec2 UV; }; struct SurfaceOutput { vec3 Albedo; };\n"
        "#pragma fling surface\n"
        "layout(location = 0) out vec4 c;\n"
        "void main() {\n"
        "    SurfaceOutput o; Surface(SurfaceInput(vec2(0)), o); c = vec4(o.Albedo, 1);\n"
        "}\n";

    struct Assembled
    {
        bool Ok = false;
        SurfaceSource Source;
        String Error;
    };

    Assembled Assemble(const StringView t_Text)
    {
        Assembled Out;
        Out.Ok = SurfaceSource::Assemble(
            "Materials/T.surface", t_Text, VertexTemplate, FragmentTemplate, Out.Source, Out.Error);
        return Out;
    }

    /** The errors of both stages of a surface. Empty: it compiles. */
    String CompileErrors(const StringView t_Text)
    {
        const Assembled A = Assemble(t_Text);
        INFO(A.Error);
        REQUIRE(A.Ok);
        std::vector<uint32> Code;
        String Vertex;
        String Fragment;
        MakeCompiler().CompileText(A.Source.VertexText, ShaderStage::Vertex, Code, Vertex);
        MakeCompiler().CompileText(A.Source.FragmentText, ShaderStage::Fragment, Code, Fragment);
        return Vertex + Fragment;
    }

    const StringView Moves = "#pragma fling max_offset 2.5 // far\n"
                             "// void Vertex(\n"
                             "float Wave(float t) { return sin(t); }\n"
                             "void Vertex(in VertexInput i, inout VertexOutput o)\n"
                             "{\n"
                             "    if (i.Time > 0) { o.WorldOffset.x = Wave(i.Time); }\n"
                             "}\n"
                             "void Surface(in SurfaceInput i, inout SurfaceOutput o)\n"
                             "{\n"
                             "    o.Albedo = vec3(dFdx(i.UV), 1);\n"
                             "}\n";
} // namespace

TEST_CASE("A surface goes into both templates", "[shaders][surface]")
{
    const Assembled A = Assemble(Moves);
    INFO(A.Error);
    REQUIRE(A.Ok);
    CHECK(A.Source.HasVertex);
    CHECK(A.Source.MaxOffset == 2.5f);
    // Each stage has only its own function: dFdx does not compile in a vertex shader
    CHECK_FALSE(Has(A.Source.VertexText, "dFdx"));
    CHECK_FALSE(Has(A.Source.FragmentText, "WorldOffset"));
    CHECK(Has(A.Source.FragmentText, "Wave"));
    CHECK(CompileErrors(Moves).empty());
    CHECK(CompileErrors("void Surface(in SurfaceInput i, inout SurfaceOutput o) { o.Albedo = vec3(1); }").empty());
}

TEST_CASE("A surface that can give light is found", "[shaders][surface]")
{
    const auto Gives = [](const StringView t_Line, const StringView t_Before = "")
    {
        const Assembled A = Assemble(String(t_Before) + "void Surface(in SurfaceInput i, inout SurfaceOutput o) { " +
                                     String(t_Line) + " }");
        INFO(A.Error);
        REQUIRE(A.Ok);
        return A.Source.HasEmissive;
    };
    CHECK(Gives("o.Emissive = vec3(1);"));
    CHECK(Gives("o . Emissive.r = 1.0;"));
    // The other file can have it
    CHECK(Gives("Shared(o);", "#include \"Shared.glsl\"\n"));
    CHECK_FALSE(Gives("o.Albedo = vec3(1);"));
    CHECK_FALSE(Gives("o.Albedo = vec3(1); // o.Emissive = vec3(1);\n"));
    CHECK_FALSE(Gives("float NotEmissive = 1.0; float Emissive2 = 1.0;"));
}

TEST_CASE("An error in a surface has the file and line of the surface", "[shaders][surface]")
{
    String Wrong(Moves);
    Wrong.replace(Wrong.find("vec3(dFdx"), 4, "oops");
    CHECK(Has(CompileErrors(Wrong), "Materials/T.surface:10:"));
    String WrongVertex(Moves);
    WrongVertex.replace(WrongVertex.find("Wave(i.Time)"), 4, "Oops");
    const String Error = CompileErrors(WrongVertex);
    CHECK(Has(Error, "Materials/T.surface:6:"));
    CHECK_FALSE(Has(Error, "No code generated"));
    // The surface does not close a brace: the error comes later, in a file with a name
    CHECK(Has(CompileErrors("void Surface(in SurfaceInput i, inout SurfaceOutput o) { "), "Surface/Surface.frag"));
}

TEST_CASE("A surface with a wrong form is refused", "[shaders][surface]")
{
    const String Surface = "void Surface(in SurfaceInput i, inout SurfaceOutput o) {}\n";
    CHECK(Has(Assemble("").Error, "no function \"void Surface"));
    CHECK(Has(Assemble("// " + Surface).Error, "no function \"void Surface"));
    CHECK(Has(Assemble("void Surface(in SurfaceInput i, inout SurfaceOutput o);").Error, "no function"));
    CHECK(Has(Assemble("avoid Surface() {}").Error, "no function"));
    CHECK(Has(Assemble(Surface + "void Vertex(in VertexInput i, inout VertexOutput o) {}").Error, "must say how far"));
    CHECK(Has(Assemble("#pragma fling max_offset 1\n" + Surface).Error, "no function \"void Vertex"));
    for (const char* Pragma :
         {"max_offset", "max_offset x", "max_offset -1", "max_offset inf", "max_offset 1 2", "far 1"})
    {
        INFO(Pragma);
        CHECK(Has(Assemble("\n#pragma fling " + String(Pragma) + "\n" + Surface).Error, "Materials/T.surface:2:"));
    }
}

TEST_CASE("The engine templates take a surface with both functions", "[shaders][surface]")
{
    // The templates have comments that name the marker line
    const ProgramCompiler Compiler(FLING_GLSLANG_VALIDATOR, FLING_TEST_SHADER_SOURCE_DIR, "Logs/SurfaceSourceTests");
    std::filesystem::create_directories("Logs/SurfaceSourceTests");
    const auto Compile = [&](const StringView t_Text, String& t_OutError)
    {
        std::ofstream("Logs/SurfaceSourceTests/T.surface", std::ios::binary) << t_Text;
        CompiledProgram Out;
        return Compiler.CompileSurface("T.surface", Out, t_OutError) && Out.File.MaxOffset == 2.5f;
    };
    String Error;
    const bool bCompiled = Compile(Moves, Error);
    INFO(Error);
    CHECK(bCompiled);

    // Set 0 is the engine's
    CHECK_FALSE(
        Compile("layout(set = 0, binding = 7) uniform sampler2D mine;\n"
                "void Surface(in SurfaceInput i, inout SurfaceOutput o) { o.Albedo = texture(mine, i.UV).rgb; }",
                Error));
    CHECK(Has(Error, "mine"));
}

TEST_CASE("The hash of a surface follows its text, not the line ends", "[shaders][surface]")
{
    String Crlf;
    for (const char C : Moves)
    {
        Crlf += C == '\n' ? "\r\n" : String(1, C);
    }
    const Assembled Other = Assemble(Crlf);
    INFO(Other.Error);
    CHECK(Other.Source.Hash() == Assemble(Moves).Source.Hash());
    CHECK(Assemble(String(Moves) + " ").Source.Hash() != Other.Source.Hash());
}

TEST_CASE("A transparent surface and one with holes compile into their programs", "[shaders][surface]")
{
    const ProgramCompiler Compiler(FLING_GLSLANG_VALIDATOR, FLING_TEST_SHADER_SOURCE_DIR, "Logs/SurfaceSourceTests");
    std::filesystem::create_directories("Logs/SurfaceSourceTests");
    const String Body = "void Surface(in SurfaceInput i, inout SurfaceOutput o) { o.Alpha = i.UV.x; }\n";
    const auto Compile = [&](const StringView t_Pragma, CompiledProgram& t_Out, String& t_OutError)
    {
        std::ofstream("Logs/SurfaceSourceTests/P.surface", std::ios::binary) << t_Pragma << Body;
        return Compiler.CompileSurface("P.surface", t_Out, t_OutError);
    };

    String Error;
    CompiledProgram Opaque;
    REQUIRE(Compile("", Opaque, Error));
    CHECK_FALSE(Opaque.File.IsTransparent);
    CHECK_FALSE(Opaque.File.IsCutout);

    CompiledProgram Glass;
    REQUIRE(Compile("#pragma fling transparent\n", Glass, Error));
    CHECK(Glass.File.IsTransparent);
    CHECK(Glass.File.Desc.Outputs.size() == 1);

    CompiledProgram Holes;
    REQUIRE(Compile("#pragma fling alpha_cutoff 0.5\n", Holes, Error));
    CHECK(Holes.File.IsCutout);
    CHECK(Holes.File.Desc.Outputs == Opaque.File.Desc.Outputs);

    CompiledProgram Wrong;
    for (const char* Pragma : {"#pragma fling transparent\n#pragma fling alpha_cutoff 0.5\n",
                               "#pragma fling alpha_cutoff\n",
                               "#pragma fling alpha_cutoff 2\n",
                               "#pragma fling transparent yes\n"})
    {
        INFO(Pragma);
        CHECK_FALSE(Compile(Pragma, Wrong, Error));
    }
}

TEST_CASE("A comment directly after a comment is also a comment", "[shaders][surface]")
{
    const String Surface = "void Surface(in SurfaceInput i, inout SurfaceOutput o) {}\n";
    const Assembled Vertex = Assemble("/* off *//* void Vertex(in VertexInput i) {} */\n" + Surface);
    INFO(Vertex.Error);
    CHECK(Vertex.Ok);
    CHECK_FALSE(Vertex.Source.HasVertex);
    const Assembled Light = Assemble("/* a */// o.Emissive = vec3(1);\n" + Surface);
    CHECK_FALSE(Light.Source.HasEmissive);
}

TEST_CASE("A surface can start with a UTF-8 byte order mark", "[shaders][surface]")
{
    // Some Windows editors write one. GLSL does not take it in the middle of a file.
    const String Text = "\xEF\xBB\xBF" + String(Moves);
    const Assembled A = Assemble(Text);
    INFO(A.Error);
    REQUIRE(A.Ok);
    CHECK(A.Source.Hash() == Assemble(Moves).Source.Hash());
    CHECK(CompileErrors(Text).empty());
}
