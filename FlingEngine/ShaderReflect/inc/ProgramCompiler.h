#pragma once

#include "ShaderCompiler.h"
#include "ShaderInterface.h"
#include "ShaderReflectAPI.h"
#include "Strings/String.h"
#include "SurfaceSource.h"

namespace Fling
{
    /**
     * Compiles and reflects whole programs in a running development build, with the same steps as the build: the same
     * source gives the same .program file and code. Any thread, and more than one at a time.
     */
    class SHADERREFLECT_API ProgramCompiler
    {
    public:
        /**
         * @param t_Glslang    The path of glslangValidator
         * @param t_ShaderDir  The engine's shader sources (Assets/Shaders)
         * @param t_AssetDir   The assets folder, where the .surface files are
         */
        ProgramCompiler(StringView t_Glslang, StringView t_ShaderDir, StringView t_AssetDir)
            : m_Glslang(t_Glslang), m_ShaderDir(t_ShaderDir), m_AssetDir(t_AssetDir)
        {
        }

        const String& GetShaderDir() const { return m_ShaderDir; }
        const String& GetAssetDir() const { return m_AssetDir; }

        /** The source of a compiled stage of an engine program */
        String SourceOf(const ShaderStageFile& t_Stage) const;

        /** The source of a surface */
        String SurfacePath(const StringView t_Name) const { return m_AssetDir + "/" + String(t_Name); }

        /** Compile an engine program. Only the name and the stages of t_Desc are used. */
        bool CompileProgram(const ProgramDesc& t_Desc, CompiledProgram& t_Out, String& t_OutError) const;

        /** Read a surface and put it into the templates, but do not compile it */
        bool LoadSurface(StringView t_Name, SurfaceSource& t_Out, String& t_OutError) const;

        /** Compile a surface. t_Name is its path in the assets folder, for example "Materials/Rust.surface". */
        bool CompileSurface(StringView t_Name, CompiledProgram& t_Out, String& t_OutError) const;

    private:
        static bool Reflect(StringView t_Name,
                            const std::vector<ShaderStageFile>& t_Stages,
                            CompiledProgram& t_Out,
                            String& t_OutError);

        String m_Glslang;
        String m_ShaderDir;
        String m_AssetDir;
    };
} // namespace Fling
