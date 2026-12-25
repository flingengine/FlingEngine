#pragma once

#include "ShaderInterface.h"
#include "ShaderReflectAPI.h"
#include "Strings/String.h"

#include <vector>

namespace Fling
{
    /**
     * Compiles GLSL in a running development build. It runs glslangValidator as a separate process, with the same
     * options as the build (CMake/FlingShaders.cmake), so the same source gives the same code. A shipping build does
     * not have it. Any thread, and more than one at a time.
     */
    class SHADERREFLECT_API ShaderCompiler
    {
    public:
        /**
         * @param t_Program      The path of glslangValidator
         * @param t_IncludeDirs  Where #include looks, after the folder of the file itself
         */
        ShaderCompiler(StringView t_Program, std::vector<String> t_IncludeDirs)
            : m_Program(t_Program), m_IncludeDirs(std::move(t_IncludeDirs))
        {
        }

        /**
         * Compile a file.
         *
         * @return False, with the messages of the compiler (file, line and text) in t_OutError
         */
        bool CompileFile(StringView t_Path, ShaderStage t_Stage, std::vector<uint32>& t_Out, String& t_OutError) const;

        /** Compile a text that is in no file, for example a surface that is in its template. */
        bool CompileText(StringView t_Text, ShaderStage t_Stage, std::vector<uint32>& t_Out, String& t_OutError) const;

    private:
        bool Run(StringView t_Folder,
                 StringView t_Source,
                 ShaderStage t_Stage,
                 std::vector<uint32>& t_Out,
                 String& t_OutError) const;

        String m_Program;
        std::vector<String> m_IncludeDirs;
    };
} // namespace Fling
