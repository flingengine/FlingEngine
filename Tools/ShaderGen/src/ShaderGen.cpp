#include "ShaderReflect.h"
#include "SurfaceSource.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

/**
 * FlingShaderGen --name <program> --program <out.program> [--header <out.h>] --stage <file> <path.spv> ...
 *
 *   --name     The path of the program without a stage, for example Deferred/deferred
 *   --stage    A compiled stage: its name relative to the compiled shader folder, then where it is now
 *   --program  Where to write the .program file, which the engine checks when it loads the program
 *   --header   Where to write the C++ header. The file is written only when its text changes
 *
 * For a surface (a .surface file, whose name ends with .surface) there are two steps, and the build compiles the
 * two texts between them:
 *
 *   --name <name> --surface <file.surface> --templates <folder> --assemble <out>    writes <out>.vert and <out>.frag
 *   --name <name> --surface <file.surface> --templates <folder> --program ... --stage ... [--header ...]
 *
 * It exits with 1 and writes nothing when the shaders break a rule (Skills/shaders.md).
 */

using namespace Fling;

namespace
{
    int Fail(const StringView t_Text)
    {
        // The form that Visual Studio and other tools show as an error
        std::fprintf(stderr, "FlingShaderGen: error: %.*s\n", static_cast<int>(t_Text.size()), t_Text.data());
        return 1;
    }

    bool WriteText(const StringView t_Path, const StringView t_Text, const bool t_OnlyWhenChanged)
    {
        String Old;
        String Ignored;
        if (t_OnlyWhenChanged && ReadTextFile(t_Path, Old, Ignored) && Old == t_Text)
        {
            return true;
        }
        const std::filesystem::path Path = PathFromUtf8(t_Path);
        std::error_code Error;
        std::filesystem::create_directories(Path.parent_path(), Error);
        std::ofstream File(Path, std::ios::binary | std::ios::trunc);
        File.write(t_Text.data(), static_cast<std::streamsize>(t_Text.size()));
        return static_cast<bool>(File.flush());
    }
} // namespace

int main(const int t_Count, char** t_Arguments)
{
    String Name;
    String HeaderPath;
    String ProgramPath;
    String SurfacePath;
    String TemplateDir;
    String AssemblePath;
    std::vector<String> Files;
    std::vector<String> Paths;
    for (int i = 1; i < t_Count; ++i)
    {
        const StringView Option = t_Arguments[i];
        const int Values = Option == "--stage" ? 2 : 1;
        if (i + Values >= t_Count)
        {
            return Fail(String(Option) + " needs " + std::to_string(Values) + " value(s)");
        }
        const String Value = t_Arguments[++i];
        if (Option == "--name")
        {
            Name = Value;
        }
        else if (Option == "--header")
        {
            HeaderPath = Value;
        }
        else if (Option == "--program")
        {
            ProgramPath = Value;
        }
        else if (Option == "--surface")
        {
            SurfacePath = Value;
        }
        else if (Option == "--templates")
        {
            TemplateDir = Value;
        }
        else if (Option == "--assemble")
        {
            AssemblePath = Value;
        }
        else if (Option == "--stage")
        {
            Files.push_back(Value);
            Paths.push_back(t_Arguments[++i]);
        }
        else
        {
            return Fail("unknown option " + String(Option));
        }
    }

    String Error;
    SurfaceSource Surface;
    if (!SurfacePath.empty() && !SurfaceSource::Load(SurfacePath, TemplateDir, Name, Surface, Error))
    {
        return Fail(Error);
    }
    if (!AssemblePath.empty())
    {
        if (!WriteText(AssemblePath + ".vert", Surface.VertexText, false) ||
            !WriteText(AssemblePath + ".frag", Surface.FragmentText, false))
        {
            return Fail("cannot write " + AssemblePath);
        }
        return 0;
    }
    if (Name.empty() || ProgramPath.empty() || Files.empty())
    {
        return Fail("it needs --name, --program and at least one --stage");
    }

    std::vector<std::vector<uint32>> Codes(Files.size());
    std::vector<ShaderReflect::StageCode> Stages;
    for (size_t i = 0; i < Files.size(); ++i)
    {
        if (!ReadShaderCode(Paths[i], Codes[i], Error))
        {
            return Fail(Error);
        }
        Stages.push_back({Files[i], Codes[i]});
    }

    ProgramFile File;
    if (!ShaderReflect::ReflectProgram(Name, Stages, File.Desc, Error) ||
        !(SurfacePath.empty() ? ShaderReflect::CheckEngineSets(File.Desc, Error)
                              : ShaderReflect::CheckSurfaceSets(File.Desc, Error)))
    {
        return Fail(Error);
    }
    // ReflectProgram may order the stages in another way than the command line
    for (const ShaderStageFile& Stage : File.Desc.Stages)
    {
        for (size_t i = 0; i < Files.size(); ++i)
        {
            if (Files[i] == Stage.File)
            {
                File.CodeHashes.push_back(ShaderCodeHash(Codes[i]));
            }
        }
    }

    if (!SurfacePath.empty())
    {
        File.SourceHash = Surface.Hash();
        File.MaxOffset = Surface.MaxOffset;
        File.HasEmissive = Surface.HasEmissive;
        File.IsTransparent = Surface.IsTransparent;
        File.IsCutout = Surface.AlphaCutoff >= 0.0f;
    }

    if (!HeaderPath.empty())
    {
        String Header;
        if (!ShaderReflect::GenerateHeader(File.Desc, Header, Error))
        {
            return Fail(Error);
        }
        if (!WriteText(HeaderPath, Header, true))
        {
            return Fail("cannot write " + HeaderPath);
        }
    }
    // Always written: the build compares its time with the times of the shaders
    if (!WriteText(ProgramPath, File.ToText(), false))
    {
        return Fail("cannot write " + ProgramPath);
    }
    return 0;
}
