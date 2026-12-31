#include "ProgramCompiler.h"
#include "ShaderReflect.h"

namespace Fling
{
    String ProgramCompiler::SourceOf(const ShaderStageFile& t_Stage) const
    {
        constexpr StringView Compiled = ".spv";
        StringView File = t_Stage.File;
        if (File.ends_with(Compiled))
        {
            File.remove_suffix(Compiled.size());
        }
        return m_ShaderDir + "/" + String(File);
    }

    bool ProgramCompiler::Reflect(const StringView t_Name,
                                  const std::vector<ShaderStageFile>& t_Stages,
                                  CompiledProgram& t_Out,
                                  String& t_OutError)
    {
        std::vector<ShaderReflect::StageCode> Stages;
        for (size_t i = 0; i < t_Stages.size(); ++i)
        {
            Stages.push_back({t_Stages[i].File, t_Out.Codes[i]});
            t_Out.File.CodeHashes.push_back(ShaderCodeHash(t_Out.Codes[i]));
        }
        return ShaderReflect::ReflectProgram(t_Name, Stages, t_Out.File.Desc, t_OutError);
    }

    bool ProgramCompiler::CompileProgram(const ProgramDesc& t_Desc, CompiledProgram& t_Out, String& t_OutError) const
    {
        t_Out = CompiledProgram{};
        const ShaderCompiler Compiler(m_Glslang, {m_ShaderDir});
        for (const ShaderStageFile& Stage : t_Desc.Stages)
        {
            if (!Compiler.CompileFile(SourceOf(Stage), Stage.Stage, t_Out.Codes.emplace_back(), t_OutError))
            {
                return false;
            }
        }
        return Reflect(t_Desc.Name, t_Desc.Stages, t_Out, t_OutError) &&
               ShaderReflect::CheckEngineSets(t_Out.File.Desc, t_OutError);
    }

    bool ProgramCompiler::LoadSurface(const StringView t_Name, SurfaceSource& t_Out, String& t_OutError) const
    {
        return SurfaceSource::Load(SurfacePath(t_Name), m_ShaderDir + "/Surface", t_Name, t_Out, t_OutError);
    }

    bool ProgramCompiler::CompileSurface(const StringView t_Name, CompiledProgram& t_Out, String& t_OutError) const
    {
        t_Out = CompiledProgram{};
        SurfaceSource Source;
        if (!LoadSurface(t_Name, Source, t_OutError))
        {
            return false;
        }
        const String Path = SurfacePath(t_Name);
        const ShaderCompiler Compiler(m_Glslang, {m_ShaderDir, Path.substr(0, Path.rfind('/'))});
        const std::vector<ShaderStageFile> Stages = {{ShaderStage::Vertex, String(t_Name) + ".vert.spv"},
                                                     {ShaderStage::Fragment, String(t_Name) + ".frag.spv"}};
        t_Out.Codes.resize(2);
        if (!Compiler.CompileText(Source.VertexText, ShaderStage::Vertex, t_Out.Codes[0], t_OutError) ||
            !Compiler.CompileText(Source.FragmentText, ShaderStage::Fragment, t_Out.Codes[1], t_OutError))
        {
            return false;
        }
        t_Out.File.SourceHash = Source.Hash();
        t_Out.File.MaxOffset = Source.MaxOffset;
        t_Out.File.HasEmissive = Source.HasEmissive;
        t_Out.File.IsTransparent = Source.IsTransparent;
        t_Out.File.IsCutout = Source.AlphaCutoff >= 0.0f;
        return Reflect(t_Name, Stages, t_Out, t_OutError) &&
               ShaderReflect::CheckSurfaceSets(t_Out.File.Desc, t_OutError);
    }
} // namespace Fling
