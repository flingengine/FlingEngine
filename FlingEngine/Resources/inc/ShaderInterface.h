#pragma once

#include "FlingIntegers.h"
#include "ResourcesAPI.h"
#include "Strings/String.h"

#include <span>
#include <vector>

namespace Fling
{
    /**
     * The interface of a shader program as plain data: what it reads, what it writes and how its structs are laid out.
     *
     * It comes from one of three places, and nothing that uses it can tell which: a header that the build generated
     * (FlingShaderGen), a .program file beside the compiled shaders, or ShaderReflect in a running development build.
     * It has no Vulkan types, so tools and tests can use it with no device. See Skills/shaders.md.
     */

    /** One shader stage. The values are bits, so a set of stages is a uint32. */
    enum class ShaderStage : uint32
    {
        Vertex = 1,
        Fragment = 2,
        Compute = 4,
    };

    constexpr uint32 StageBit(const ShaderStage t_Stage)
    {
        return static_cast<uint32>(t_Stage);
    }

    enum class ScalarKind : uint32
    {
        Float,
        Int,
        Uint,
        /** Only a specialization constant is a bool: glslang stores a bool of a block as a uint */
        Bool,
        /** The member is a struct (ShaderMember::StructName) */
        Struct,
    };

    enum class BindingKind : uint32
    {
        UniformBuffer,
        StorageBuffer,
        /** A texture with its sampler (sampler2D, samplerCube) */
        SampledImage,
        StorageImage,
    };

    /** What a texture or image binding takes */
    enum class ImageShape : uint32
    {
        /** Not an image */
        None,
        /** sampler2D, image2D */
        Image2D,
        /** samplerCube */
        Cube,
        /** Any other: an array, a 3D or integer image, a shadow sampler */
        Other,
    };

    /** The type of a value: a scalar (1 x 1), a vector (Rows x 1) or a matrix (Rows x Columns). */
    struct ShaderType
    {
        ScalarKind Kind = ScalarKind::Float;
        uint32 Rows = 1;
        uint32 Columns = 1;

        bool operator==(const ShaderType&) const = default;
    };

    /** One member of a block or struct */
    struct ShaderMember
    {
        String Name;
        ShaderType Type;
        /** The struct of a member with ScalarKind::Struct */
        String StructName;
        uint32 Offset = 0;
        /** The size of one element, with no padding after it */
        uint32 Size = 0;
        /** The number of elements. 1 with ArrayStride 0 is not an array. */
        uint32 ArrayCount = 1;
        /** The bytes from one element to the next. 0: not an array. */
        uint32 ArrayStride = 0;
        /** The bytes from one column to the next of a matrix. 0: not a matrix. */
        uint32 MatrixStride = 0;
        /** A matrix stored by row, which no C++ type of the engine matches */
        bool RowMajor = false;

        bool operator==(const ShaderMember&) const = default;
    };

    struct ShaderStruct
    {
        String Name;
        /** The size with the padding at the end: the stride in an array, or the size of the buffer of a block */
        uint32 Size = 0;
        std::vector<ShaderMember> Members;

        bool operator==(const ShaderStruct&) const = default;
    };

    /** A resource that a program reads or writes */
    struct ShaderBinding
    {
        uint32 Set = 0;
        uint32 Binding = 0;
        BindingKind Kind = BindingKind::UniformBuffer;
        /** The variable, or the block when the variable has no name */
        String Name;
        /** ShaderStage bits */
        uint32 Stages = 0;
        /** The number of descriptors: more than 1 for an array of textures */
        uint32 Count = 1;
        /**
         * For a buffer: what it holds. A uniform buffer holds one. A storage buffer that is only an array with no
         * size holds any number of them.
         */
        ShaderType Element;
        String StructName;
        /** For a buffer: the size of one Element, with padding */
        uint32 ElementSize = 0;
        ImageShape Shape = ImageShape::None;

        bool operator==(const ShaderBinding&) const = default;
    };

    /** The push constant block. Size 0: the program has none. */
    struct ShaderPushConstants
    {
        String StructName;
        uint32 Stages = 0;
        uint32 Size = 0;

        bool operator==(const ShaderPushConstants&) const = default;
    };

    /** A vertex input, a color output, or a value between two stages */
    struct ShaderVarying
    {
        uint32 Location = 0;
        String Name;
        ShaderType Type;

        bool operator==(const ShaderVarying&) const = default;
    };

    /** A specialization constant: 4 bytes, set when the pipeline is made */
    struct ShaderConstant
    {
        uint32 Id = 0;
        String Name;
        ScalarKind Kind = ScalarKind::Uint;
        /** The bits of the default value in the shader. A bool is 0 or 1. */
        uint32 DefaultBits = 0;
        uint32 Stages = 0;

        bool operator==(const ShaderConstant&) const = default;
    };

    struct ShaderStageFile
    {
        ShaderStage Stage = ShaderStage::Vertex;
        /** The compiled file, relative to the compiled shader folder, for example "Deferred/deferred.vert.spv" */
        String File;

        bool operator==(const ShaderStageFile&) const = default;
    };

    /** Everything C++ needs to know about a program. Every list is in a fixed order (set, binding, location, id). */
    struct ProgramDesc
    {
        /** The path of the program without a stage, for example "Deferred/deferred" */
        String Name;
        std::vector<ShaderStageFile> Stages;
        std::vector<ShaderBinding> Bindings;
        ShaderPushConstants Push;
        std::vector<ShaderVarying> Inputs;
        std::vector<ShaderVarying> Outputs;
        std::vector<ShaderConstant> Constants;
        std::vector<ShaderStruct> Structs;
        /** The size of a compute work group. 0 for a graphics program. */
        uint32 GroupSize[3] = {0, 0, 0};

        bool operator==(const ProgramDesc&) const = default;

        bool IsCompute() const { return !Stages.empty() && Stages[0].Stage == ShaderStage::Compute; }

        RESOURCES_API const ShaderStruct* FindStruct(StringView t_Name) const;
        RESOURCES_API const ShaderBinding* FindBinding(StringView t_Name) const;

        /** The bindings of one descriptor set, in order */
        RESOURCES_API std::vector<ShaderBinding> BindingsOf(uint32 t_Set) const;

        /** The number of descriptor sets: the highest set that is used, plus 1 */
        RESOURCES_API uint32 SetCount() const;

        /**
         * A hash of all of the above. It does not cover the code of the shaders, so a change inside main() keeps it.
         * The same on every platform.
         */
        RESOURCES_API uint64 InterfaceHash() const;
    };

    /**
     * What the .program file beside the compiled shaders holds. The renderer compares it with the generated header and
     * with the .spv files, so an old or mixed Shaders folder is found when a program loads.
     */
    struct ProgramFile
    {
        ProgramDesc Desc;
        /** ShaderCodeHash of each .spv file, in the order of Desc.Stages */
        std::vector<uint64> CodeHashes;

        /** For a surface: the hash of the source that was compiled (SurfaceSource::Hash). 0 for other programs. */
        uint64 SourceHash = 0;

        /** For a surface: how far it can move a vertex, in world units (#pragma fling max_offset) */
        float MaxOffset = 0.0f;

        /** For a surface: it can give light by itself (SurfaceSource::HasEmissive) */
        bool HasEmissive = false;

        /** For a surface: it is drawn over what is behind it, after the lighting (#pragma fling transparent) */
        bool IsTransparent = false;
        /** For a surface: it leaves out pixels (#pragma fling alpha_cutoff), so its shadow needs its fragment stage */
        bool IsCutout = false;

        /** The text of the file. The same input gives the same text on every platform. */
        RESOURCES_API String ToText() const;

        /** @return False, with the reason in t_OutError, when the text is not a .program file of this version */
        RESOURCES_API static bool FromText(StringView t_Text, ProgramFile& t_Out, String& t_OutError);

        /** The .program file of a program, relative to the compiled shader folder */
        static String FileOf(const StringView t_ProgramName) { return String(t_ProgramName) + ".program"; }
    };

    /** A program that a running development build compiled */
    struct CompiledProgram
    {
        ProgramFile File;
        /** The code of each stage, in the order of File.Desc.Stages */
        std::vector<std::vector<uint32>> Codes;
    };

    /** The hash of a compiled shader file */
    RESOURCES_API uint64 ShaderCodeHash(std::span<const uint32> t_Code);

    /**
     * Read a compiled shader. It must be whole words and start with the SPIR-V magic number.
     *
     * @return False, with the reason (which names the file) in t_OutError
     */
    RESOURCES_API bool ReadShaderCode(StringView t_Path, std::vector<uint32>& t_Out, String& t_OutError);

    /** Read a whole file as bytes. @return False, with the reason in t_OutError, when it cannot be read */
    RESOURCES_API bool ReadTextFile(StringView t_Path, String& t_Out, String& t_OutError);
} // namespace Fling
