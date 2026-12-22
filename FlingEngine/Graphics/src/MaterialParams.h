#pragma once

#include "FlingIntegers.h"
#include "Material.h"
#include "ShaderInterface.h"
#include "Strings/String.h"

#include <vector>

namespace Fling
{
    /**
     * Puts the parameters of a material, which are numbers with names, into the memory of the uniform block of its
     * surface. The layout comes from the ProgramDesc, so the author can add, move and remove parameters: a value goes
     * by its name to where the parameter is now. No GPU, so tests can use it.
     */
    namespace MaterialParams
    {
        /** The parameter block of a surface, or null when it has none */
        const ShaderStruct* FindBlock(const ProgramDesc& t_Surface);

        /**
         * The bytes of t_Block with the values of t_Params. A parameter with no value is 0.
         *
         * A list of numbers has one number for each component, by column for a matrix, and one element after the other
         * for an array.
         *
         * @param t_OutProblems  One line for each value that has no parameter, the wrong count, or a number that its
         *                       type cannot hold, and for each parameter with no value. Such a parameter is 0.
         */
        std::vector<uint8>
        Pack(const ShaderStruct& t_Block, const Material::Params& t_Params, std::vector<String>& t_OutProblems);
    } // namespace MaterialParams
} // namespace Fling
