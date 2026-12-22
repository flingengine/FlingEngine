#pragma once

#include "FlingIntegers.h"
#include "ShaderInterface.h"
#include "ShaderReflectAPI.h"
#include "Strings/String.h"

#include <span>
#include <vector>

namespace Fling
{
    /**
     * Reads the interface of a program from its compiled shaders. Every function that can fail returns false and puts
     * a message that names the shader, the block and the member in t_OutError.
     */
    namespace ShaderReflect
    {
        /** One compiled stage */
        struct StageCode
        {
            /** The compiled file, relative to the compiled shader folder. Used in messages and in ProgramDesc. */
            String File;
            std::span<const uint32> Code;
        };

        /**
         * Reflect the stages of one program and merge them: a vertex and a fragment shader, or one compute shader.
         * The stages must agree on each shared binding, and the vertex shader must write what the fragment shader
         * reads. The lists of the result are in a fixed order, so equal shaders give equal results everywhere.
         */
        SHADERREFLECT_API bool
        ReflectProgram(StringView t_Name, std::span<const StageCode> t_Stages, ProgramDesc& t_Out, String& t_OutError);

        /** Engine programs use only descriptor set 0 */
        SHADERREFLECT_API bool CheckEngineSets(const ProgramDesc& t_Desc, String& t_OutError);

        /**
         * A surface has the engine's set 0, and a set 1 of its own with at most one uniform block (its parameters)
         * and any number of 2D textures. It has no push constants.
         */
        SHADERREFLECT_API bool CheckSurfaceSets(const ProgramDesc& t_Desc, String& t_OutError);

        /**
         * The text of the C++ header of a program: its structs, its Bindings, its Constants and its ProgramDesc. It
         * covers descriptor set 0. Fails when a member has no C++ type with the layout of the shader (a mat3 or a
         * float[4] in a std140 block), and says what to use.
         */
        SHADERREFLECT_API bool GenerateHeader(const ProgramDesc& t_Desc, String& t_Out, String& t_OutError);
    } // namespace ShaderReflect
} // namespace Fling
