#include "ReflectHelpers.h"

#include <algorithm>
#include <fstream>

using namespace Fling;
using namespace ReflectTest;

namespace
{
    String ReadLines(const StringView t_Path)
    {
        String Text;
        String Error;
        const bool bRead = ReadTextFile(t_Path, Text, Error);
        INFO(Error);
        REQUIRE(bRead);
        // Git can check the file out with CRLF
        std::erase(Text, '\r');
        return Text;
    }
} // namespace

// When the header writer changes on purpose, read the new header (the test writes it to Logs/) and copy it
// over Golden/Golden.h. ShaderBindingChecks compiles Golden.h, so its static_asserts are checked too.
TEST_CASE("The generated header is the same on every platform", "[shaders]")
{
    const String Folder = String(FLING_TEST_GOLDEN_DIR) + "/";
    std::vector<uint32> Vertex;
    std::vector<uint32> Fragment;
    String Error;
    INFO(Error);
    REQUIRE(MakeCompiler().CompileFile(Folder + "Golden.vert", ShaderStage::Vertex, Vertex, Error));
    REQUIRE(MakeCompiler().CompileFile(Folder + "Golden.frag", ShaderStage::Fragment, Fragment, Error));
    const ShaderReflect::StageCode Stages[] = {{"Test/Golden.vert.spv", Vertex}, {"Test/Golden.frag.spv", Fragment}};
    ProgramDesc Desc;
    const bool bReflected = ShaderReflect::ReflectProgram("Test/Golden", Stages, Desc, Error);
    INFO(Error);
    REQUIRE(bReflected);
    String Header;
    const bool bMade = ShaderReflect::GenerateHeader(Desc, Header, Error);
    INFO(Error);
    REQUIRE(bMade);
    std::ofstream("Logs/Golden.h", std::ios::binary) << Header;
    CHECK(Header == ReadLines(Folder + "Golden.h"));

    // The .program file gives back the same description
    ProgramFile File;
    File.Desc = Desc;
    File.CodeHashes = {ShaderCodeHash(Vertex), ShaderCodeHash(Fragment)};
    File.SourceHash = 0xFEDCBA9876543210ull;
    File.MaxOffset = 1.25f;
    File.HasEmissive = true;
    ProgramFile Read;
    REQUIRE(ProgramFile::FromText(File.ToText(), Read, Error));
    CHECK(Read.Desc == Desc);
    CHECK(Read.CodeHashes == File.CodeHashes);
    CHECK(Read.SourceHash == File.SourceHash);
    CHECK(Read.MaxOffset == File.MaxOffset);
    CHECK(Read.HasEmissive);
}

TEST_CASE("A damaged program file is refused", "[shaders]")
{
    ProgramFile File;
    File.Desc.Name = "Test/T";
    File.Desc.Stages.push_back({ShaderStage::Compute, "Test/T.comp.spv"});
    File.CodeHashes = {1};
    const String Good = File.ToText();
    ProgramFile Out;
    String Error;
    REQUIRE(ProgramFile::FromText(Good, Out, Error));

    String Renamed = Good;
    Renamed.replace(Renamed.find("T.comp.spv"), 1, "U");
    CHECK_FALSE(ProgramFile::FromText(Renamed, Out, Error));
    CHECK(Has(Error, "do not match their own hash"));
    CHECK_FALSE(ProgramFile::FromText("", Out, Error));
    CHECK_FALSE(ProgramFile::FromText("{ not json", Out, Error));
    CHECK_FALSE(ProgramFile::FromText("[]", Out, Error));
    CHECK_FALSE(ProgramFile::FromText("{\"version\": 9999}", Out, Error));
    CHECK_FALSE(ProgramFile::FromText(StringView(Good).substr(0, Good.size() / 2), Out, Error));
}
