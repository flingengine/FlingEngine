#pragma once

#include "ShaderCompiler.h"
#include "ShaderReflect.h"

#include <catch2/catch_test_macros.hpp>
#include <initializer_list>
#include <utility>
#include <vector>

/** Compile and reflect GLSL that a test holds as text */
namespace ReflectTest
{
    using namespace Fling;

    inline ShaderCompiler MakeCompiler()
    {
        return ShaderCompiler(FLING_GLSLANG_VALIDATOR, {});
    }

    struct Result
    {
        bool Ok = false;
        ProgramDesc Desc;
        String Error;
    };

    /** The text of each stage has no #version line: this adds it */
    inline Result Reflect(const std::initializer_list<std::pair<ShaderStage, StringView>> t_Stages)
    {
        std::vector<std::vector<uint32>> Codes;
        std::vector<ShaderReflect::StageCode> Stages;
        Codes.reserve(t_Stages.size());
        for (const auto& [Stage, Text] : t_Stages)
        {
            Codes.emplace_back();
            String Error;
            const bool bCompiled =
                MakeCompiler().CompileText("#version 450\n" + String(Text), Stage, Codes.back(), Error);
            INFO(Error);
            REQUIRE(bCompiled);
            Stages.push_back({Stage == ShaderStage::Vertex     ? "T.vert.spv"
                              : Stage == ShaderStage::Fragment ? "T.frag.spv"
                                                               : "T.comp.spv",
                              Codes.back()});
        }
        Result Out;
        Out.Ok = ShaderReflect::ReflectProgram("Test/T", Stages, Out.Desc, Out.Error);
        return Out;
    }

    /** A compute shader with these declarations */
    inline Result ReflectBlock(const StringView t_Declarations, const StringView t_Body = "")
    {
        return Reflect(
            {{ShaderStage::Compute,
              String(t_Declarations) + "\nlayout(local_size_x = 1) in;\nvoid main() {" + String(t_Body) + "}\n"}});
    }

    /** The error of the header of a compute shader with these declarations. Empty: it has a header. */
    inline String HeaderError(const StringView t_Declarations)
    {
        const Result Program = ReflectBlock(t_Declarations);
        INFO(Program.Error);
        REQUIRE(Program.Ok);
        String Header;
        String Error;
        const bool bMade = ShaderReflect::GenerateHeader(Program.Desc, Header, Error);
        CHECK(bMade == Error.empty());
        return Error;
    }

    inline bool Has(const StringView t_Text, const StringView t_Part)
    {
        return t_Text.find(t_Part) != StringView::npos;
    }
} // namespace ReflectTest
