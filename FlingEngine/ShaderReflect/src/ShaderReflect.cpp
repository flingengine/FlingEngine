#include "ShaderReflect.h"
#include "spirv_cross.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <tuple>

namespace Fling::ShaderReflect
{
    namespace
    {
        using spirv_cross::Compiler;
        using spirv_cross::Resource;
        using spirv_cross::SPIRType;

        /** Thrown inside this file only: ReflectProgram turns it into its error text */
        struct ReflectError : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        constexpr uint32 AlignUp(const uint32 t_Value, const uint32 t_Alignment)
        {
            return (t_Value + t_Alignment - 1) / t_Alignment * t_Alignment;
        }

        String StageName(const uint32 t_Stage)
        {
            return t_Stage == StageBit(ShaderStage::Vertex)     ? "vertex"
                   : t_Stage == StageBit(ShaderStage::Fragment) ? "fragment"
                                                                : "compute";
        }

        /**
         * The structs of a program, each after the structs that it uses. Two different structs with one name (GLSL
         * allows it, for example one struct in a std140 and in a std430 block) get different names.
         */
        class StructTable
        {
        public:
            /** Add a struct whose members already use the names of this table. @return The name it has here */
            String Add(ShaderStruct t_Struct)
            {
                const String Base = t_Struct.Name;
                for (uint32 Copy = 2;; ++Copy)
                {
                    const auto Found = std::ranges::find(m_Structs, t_Struct.Name, &ShaderStruct::Name);
                    if (Found == m_Structs.end())
                    {
                        m_Structs.push_back(t_Struct);
                        return t_Struct.Name;
                    }
                    if (*Found == t_Struct)
                    {
                        return t_Struct.Name;
                    }
                    t_Struct.Name = Base + "_" + std::to_string(Copy);
                }
            }

            std::vector<ShaderStruct>& All() { return m_Structs; }

        private:
            std::vector<ShaderStruct> m_Structs;
        };

        struct StageInterface
        {
            ShaderStage Stage = ShaderStage::Vertex;
            std::vector<ShaderBinding> Bindings;
            ShaderPushConstants Push;
            std::vector<ShaderVarying> Inputs;
            std::vector<ShaderVarying> Outputs;
            std::vector<ShaderConstant> Constants;
            StructTable Structs;
            uint32 GroupSize[3] = {0, 0, 0};
        };

        /** Reads one compiled stage */
        class StageReader
        {
        public:
            explicit StageReader(const StageCode& t_Stage)
                : m_File(t_Stage.File), m_Compiler(t_Stage.Code.data(), t_Stage.Code.size())
            {
            }

            StageInterface Read()
            {
                switch (m_Compiler.get_execution_model())
                {
                case spv::ExecutionModelVertex:
                    m_Out.Stage = ShaderStage::Vertex;
                    break;
                case spv::ExecutionModelFragment:
                    m_Out.Stage = ShaderStage::Fragment;
                    break;
                case spv::ExecutionModelGLCompute:
                    m_Out.Stage = ShaderStage::Compute;
                    for (uint32 i = 0; i < 3; ++i)
                    {
                        m_Out.GroupSize[i] = m_Compiler.get_execution_mode_argument(spv::ExecutionModeLocalSize, i);
                    }
                    break;
                default:
                    Fail("this kind of shader stage is not supported");
                }

                const spirv_cross::ShaderResources Resources = m_Compiler.get_shader_resources();
                if (!Resources.separate_images.empty() || !Resources.separate_samplers.empty() ||
                    !Resources.subpass_inputs.empty() || !Resources.acceleration_structures.empty() ||
                    !Resources.atomic_counters.empty())
                {
                    Fail("it uses a kind of resource that is not supported (use uniform and storage buffers, "
                         "sampler2D or samplerCube, and image2D)");
                }
                ReadBindings(Resources);
                ReadPushConstants(Resources);
                m_Out.Inputs = ReadVaryings(Resources.stage_inputs);
                m_Out.Outputs = ReadVaryings(Resources.stage_outputs);
                ReadConstants();
                return std::move(m_Out);
            }

        private:
            [[noreturn]] void Fail(const StringView t_Text) const
            {
                throw ReflectError(m_File + ": " + String(t_Text));
            }

            ShaderType TypeOf(const SPIRType& t_Type, const StringView t_What) const
            {
                ShaderType Out;
                switch (t_Type.basetype)
                {
                case SPIRType::Float:
                    Out.Kind = ScalarKind::Float;
                    break;
                case SPIRType::Int:
                    Out.Kind = ScalarKind::Int;
                    break;
                case SPIRType::UInt:
                    Out.Kind = ScalarKind::Uint;
                    break;
                case SPIRType::Boolean:
                    Out.Kind = ScalarKind::Bool;
                    break;
                case SPIRType::Struct:
                    Out.Kind = ScalarKind::Struct;
                    return Out;
                default:
                    Fail(String(t_What) + " has a type that is not supported (use 32 bit float, int and uint)");
                }
                Out.Rows = t_Type.vecsize;
                Out.Columns = t_Type.columns;
                return Out;
            }

            /** The alignment that the largest member needs, for the size of a struct in a std430 block */
            uint32 AlignmentOf(const SPIRType& t_Type) const
            {
                if (t_Type.basetype != SPIRType::Struct)
                {
                    return t_Type.vecsize == 1 ? 4 : t_Type.vecsize == 2 ? 8 : 16;
                }
                uint32 Alignment = 4;
                for (const uint32 Member : t_Type.member_types)
                {
                    Alignment = std::max(Alignment, AlignmentOf(m_Compiler.get_type(Member)));
                }
                return Alignment;
            }

            /**
             * Add a struct and the structs in it to the table.
             *
             * @param t_Stride  The size it has in an array. 0: it is not in one, so the size is made here
             * @param t_Std140  It is in a uniform block, where every struct is a multiple of 16 bytes
             * @return Its name in the table
             */
            String AddStruct(const SPIRType& t_Type, const uint32 t_Stride, const bool t_Std140)
            {
                ShaderStruct Out;
                Out.Name = m_Compiler.get_name(t_Type.self);
                if (Out.Name.empty())
                {
                    Fail("a struct has no name: compile the shader with debug names");
                }
                uint32 End = 0;
                for (uint32 i = 0; i < t_Type.member_types.size(); ++i)
                {
                    const SPIRType& Type = m_Compiler.get_type(t_Type.member_types[i]);
                    ShaderMember Member;
                    Member.Name = m_Compiler.get_member_name(t_Type.self, i);
                    const String What = "block " + Out.Name + ", member " + Member.Name;
                    Member.Type = TypeOf(Type, What);
                    Member.Offset = m_Compiler.type_struct_member_offset(t_Type, i);
                    if (Type.array.size() > 1)
                    {
                        Fail(What + " is an array of arrays, which is not supported");
                    }
                    if (!Type.array.empty())
                    {
                        if (!Type.array_size_literal[0])
                        {
                            Fail(What + " has a size from a specialization constant, which is not supported");
                        }
                        Member.ArrayCount = Type.array[0];
                        Member.ArrayStride = m_Compiler.type_struct_member_array_stride(t_Type, i);
                    }
                    if (Member.Type.Kind == ScalarKind::Struct)
                    {
                        Member.StructName = AddStruct(Type, Member.ArrayStride, t_Std140);
                        Member.Size = m_Out.Structs.All()[IndexOf(Member.StructName)].Size;
                    }
                    else if (Member.Type.Columns > 1)
                    {
                        Member.MatrixStride = m_Compiler.type_struct_member_matrix_stride(t_Type, i);
                        Member.RowMajor = m_Compiler.has_member_decoration(t_Type.self, i, spv::DecorationRowMajor);
                        Member.Size = Member.MatrixStride * (Member.RowMajor ? Member.Type.Rows : Member.Type.Columns);
                    }
                    else
                    {
                        Member.Size = 4 * Member.Type.Rows;
                    }
                    End = std::max(End,
                                   Member.Offset + (Member.ArrayStride != 0 ? Member.ArrayStride * Member.ArrayCount
                                                                            : Member.Size));
                    Out.Members.push_back(std::move(Member));
                }
                Out.Size = t_Stride != 0 ? t_Stride : AlignUp(End, t_Std140 ? 16 : AlignmentOf(t_Type));
                return m_Out.Structs.Add(std::move(Out));
            }

            size_t IndexOf(const StringView t_Struct)
            {
                const std::vector<ShaderStruct>& All = m_Out.Structs.All();
                return static_cast<size_t>(std::ranges::find(All, t_Struct, &ShaderStruct::Name) - All.begin());
            }

            /** What a buffer holds: its block, or the element of a block that is only an array with no size */
            void ReadElement(ShaderBinding& t_Binding, const SPIRType& t_Block)
            {
                const bool bStd140 = t_Binding.Kind == BindingKind::UniformBuffer;
                if (t_Block.member_types.size() == 1)
                {
                    const SPIRType& Only = m_Compiler.get_type(t_Block.member_types[0]);
                    if (Only.array.size() == 1 && Only.array_size_literal[0] && Only.array[0] == 0)
                    {
                        const uint32 Stride = m_Compiler.type_struct_member_array_stride(t_Block, 0);
                        t_Binding.Element = TypeOf(Only, "block " + t_Binding.Name);
                        if (t_Binding.Element.Kind == ScalarKind::Struct)
                        {
                            t_Binding.StructName = AddStruct(Only, Stride, bStd140);
                        }
                        t_Binding.ElementSize = Stride;
                        return;
                    }
                }
                t_Binding.Element.Kind = ScalarKind::Struct;
                t_Binding.StructName = AddStruct(t_Block, 0, bStd140);
                t_Binding.ElementSize = m_Out.Structs.All()[IndexOf(t_Binding.StructName)].Size;
            }

            ImageShape ShapeOf(const SPIRType& t_Type) const
            {
                const auto& Image = t_Type.image;
                if (Image.depth || Image.arrayed || Image.ms ||
                    m_Compiler.get_type(Image.type).basetype != SPIRType::Float)
                {
                    return ImageShape::Other;
                }
                return Image.dim == spv::Dim2D     ? ImageShape::Image2D
                       : Image.dim == spv::DimCube ? ImageShape::Cube
                                                   : ImageShape::Other;
            }

            /** A block with no variable name (buffer Slots { ... };) is known by its block name */
            String NameOf(const Resource& t_Resource) const
            {
                String Name = m_Compiler.get_name(t_Resource.id);
                return Name.empty() ? m_Compiler.get_name(t_Resource.base_type_id) : Name;
            }

            void ReadBindings(const spirv_cross::ShaderResources& t_Resources)
            {
                struct Found
                {
                    const Resource* Item;
                    BindingKind Kind;
                };
                // By set and binding, never by id: SPIRV-Cross returns resources in no useful order
                std::map<std::tuple<uint32, uint32>, Found> Ordered;
                auto Collect = [&](const auto& t_List, const BindingKind t_Kind)
                {
                    for (const Resource& Each : t_List)
                    {
                        if (!m_Compiler.has_decoration(Each.id, spv::DecorationBinding))
                        {
                            Fail(Each.name + " has no binding number");
                        }
                        const uint32 Set = m_Compiler.get_decoration(Each.id, spv::DecorationDescriptorSet);
                        const uint32 Binding = m_Compiler.get_decoration(Each.id, spv::DecorationBinding);
                        if (const auto [At, bNew] = Ordered.try_emplace({Set, Binding}, Found{&Each, t_Kind}); !bNew)
                        {
                            const auto [First, Second] = std::minmax<String>({NameOf(*At->second.Item), NameOf(Each)});
                            Fail(First + " and " + Second + " both use set " + std::to_string(Set) + ", binding " +
                                 std::to_string(Binding));
                        }
                    }
                };
                Collect(t_Resources.uniform_buffers, BindingKind::UniformBuffer);
                Collect(t_Resources.storage_buffers, BindingKind::StorageBuffer);
                Collect(t_Resources.sampled_images, BindingKind::SampledImage);
                Collect(t_Resources.storage_images, BindingKind::StorageImage);

                for (const auto& [Key, Each] : Ordered)
                {
                    ShaderBinding Binding;
                    std::tie(Binding.Set, Binding.Binding) = Key;
                    Binding.Kind = Each.Kind;
                    Binding.Name = NameOf(*Each.Item);
                    Binding.Stages = StageBit(m_Out.Stage);
                    const SPIRType& Type = m_Compiler.get_type(Each.Item->type_id);
                    if (!Type.array.empty())
                    {
                        if (Type.array.size() > 1 || !Type.array_size_literal[0] || Type.array[0] == 0)
                        {
                            Fail(Binding.Name + " is an array of resources with no fixed size, which is not supported");
                        }
                        Binding.Count = Type.array[0];
                    }
                    if (Each.Kind == BindingKind::UniformBuffer || Each.Kind == BindingKind::StorageBuffer)
                    {
                        ReadElement(Binding, m_Compiler.get_type(Each.Item->base_type_id));
                    }
                    else
                    {
                        Binding.Shape = ShapeOf(Type);
                    }
                    m_Out.Bindings.push_back(std::move(Binding));
                }
            }

            void ReadPushConstants(const spirv_cross::ShaderResources& t_Resources)
            {
                if (t_Resources.push_constant_buffers.empty())
                {
                    return;
                }
                const SPIRType& Block = m_Compiler.get_type(t_Resources.push_constant_buffers[0].base_type_id);
                m_Out.Push.StructName = AddStruct(Block, 0, false);
                m_Out.Push.Stages = StageBit(m_Out.Stage);
                m_Out.Push.Size = m_Out.Structs.All()[IndexOf(m_Out.Push.StructName)].Size;
            }

            template <typename List>
            std::vector<ShaderVarying> ReadVaryings(const List& t_List) const
            {
                std::vector<ShaderVarying> Out;
                for (const Resource& Each : t_List)
                {
                    const SPIRType& Type = m_Compiler.get_type(Each.type_id);
                    if (Type.basetype == SPIRType::Struct || !Type.array.empty())
                    {
                        Fail(Each.name + " is a struct or an array between two stages, which is not supported");
                    }
                    Out.push_back(ShaderVarying{m_Compiler.get_decoration(Each.id, spv::DecorationLocation),
                                                m_Compiler.get_name(Each.id),
                                                TypeOf(Type, Each.name)});
                }
                std::ranges::sort(Out, {}, &ShaderVarying::Location);
                return Out;
            }

            void ReadConstants()
            {
                for (const spirv_cross::SpecializationConstant& Each : m_Compiler.get_specialization_constants())
                {
                    const spirv_cross::SPIRConstant& Value = m_Compiler.get_constant(Each.id);
                    ShaderConstant Constant;
                    Constant.Id = Each.constant_id;
                    Constant.Name = m_Compiler.get_name(Each.id);
                    const SPIRType& Type = m_Compiler.get_type(Value.constant_type);
                    if (Constant.Name.empty())
                    {
                        Constant.Name = "constant" + std::to_string(Constant.Id);
                    }
                    Constant.Kind = TypeOf(Type, "constant " + Constant.Name).Kind;
                    Constant.DefaultBits = Value.scalar();
                    Constant.Stages = StageBit(m_Out.Stage);
                    m_Out.Constants.push_back(std::move(Constant));
                }
                std::ranges::sort(m_Out.Constants, {}, &ShaderConstant::Id);
            }

            String m_File;
            Compiler m_Compiler;
            StageInterface m_Out;
        };

        /** Adds one stage to a program */
        class ProgramMerger
        {
        public:
            explicit ProgramMerger(ProgramDesc& t_Out) : m_Out(t_Out) {}

            void Add(StageInterface t_Stage)
            {
                // The structs of this stage may get other names in the program
                std::map<String, String> Names;
                auto Rename = [&](String& t_Name)
                {
                    if (!t_Name.empty())
                    {
                        t_Name = Names.at(t_Name);
                    }
                };
                for (ShaderStruct& Struct : t_Stage.Structs.All())
                {
                    const String Old = Struct.Name;
                    for (ShaderMember& Member : Struct.Members)
                    {
                        Rename(Member.StructName);
                    }
                    Names[Old] = m_Structs.Add(std::move(Struct));
                }

                for (ShaderBinding& Binding : t_Stage.Bindings)
                {
                    Rename(Binding.StructName);
                    AddBinding(std::move(Binding));
                }
                if (t_Stage.Push.Size != 0)
                {
                    Rename(t_Stage.Push.StructName);
                    if (m_Out.Push.Size != 0 && m_Out.Push.StructName != t_Stage.Push.StructName)
                    {
                        throw ReflectError("the stages have different push constant blocks (" + m_Out.Push.StructName +
                                           " and " + t_Stage.Push.StructName + "): use one block in both");
                    }
                    t_Stage.Push.Stages |= m_Out.Push.Stages;
                    m_Out.Push = t_Stage.Push;
                }
                for (ShaderConstant& Constant : t_Stage.Constants)
                {
                    AddConstant(std::move(Constant));
                }
                if (t_Stage.Stage == ShaderStage::Vertex)
                {
                    m_Out.Inputs = t_Stage.Inputs;
                    m_VertexOutputs = t_Stage.Outputs;
                }
                else if (t_Stage.Stage == ShaderStage::Fragment)
                {
                    CheckVaryings(t_Stage.Inputs);
                    m_Out.Outputs = t_Stage.Outputs;
                }
                else
                {
                    std::ranges::copy(t_Stage.GroupSize, m_Out.GroupSize);
                }
            }

            void Finish()
            {
                std::ranges::sort(
                    m_Out.Bindings, {}, [](const ShaderBinding& B) { return std::pair(B.Set, B.Binding); });
                std::ranges::sort(m_Out.Constants, {}, &ShaderConstant::Id);
                m_Out.Structs = m_Structs.All();
            }

        private:
            void AddBinding(ShaderBinding t_New)
            {
                for (ShaderBinding& Old : m_Out.Bindings)
                {
                    const bool bSamePlace = Old.Set == t_New.Set && Old.Binding == t_New.Binding;
                    if (!bSamePlace)
                    {
                        if (Old.Name == t_New.Name)
                        {
                            throw ReflectError(t_New.Name + " has binding " + std::to_string(Old.Binding) +
                                               " in one stage and binding " + std::to_string(t_New.Binding) +
                                               " in the other");
                        }
                        continue;
                    }
                    const uint32 Stages = Old.Stages | t_New.Stages;
                    t_New.Stages = Old.Stages;
                    if (!(Old == t_New))
                    {
                        throw ReflectError("the stages do not agree on set " + std::to_string(Old.Set) + ", binding " +
                                           std::to_string(Old.Binding) + ": " + Old.Name + " and " + t_New.Name +
                                           " must have the same name, type and members");
                    }
                    Old.Stages = Stages;
                    return;
                }
                m_Out.Bindings.push_back(std::move(t_New));
            }

            void AddConstant(ShaderConstant t_New)
            {
                for (ShaderConstant& Old : m_Out.Constants)
                {
                    if (Old.Id != t_New.Id)
                    {
                        continue;
                    }
                    if (Old.Name != t_New.Name || Old.Kind != t_New.Kind || Old.DefaultBits != t_New.DefaultBits)
                    {
                        throw ReflectError("the stages do not agree on constant_id " + std::to_string(Old.Id) + ": " +
                                           Old.Name + " and " + t_New.Name +
                                           " must have the same name, type and default");
                    }
                    Old.Stages |= t_New.Stages;
                    return;
                }
                m_Out.Constants.push_back(std::move(t_New));
            }

            void CheckVaryings(const std::vector<ShaderVarying>& t_Inputs) const
            {
                for (const ShaderVarying& Input : t_Inputs)
                {
                    const auto Found = std::ranges::find(m_VertexOutputs, Input.Location, &ShaderVarying::Location);
                    if (Found == m_VertexOutputs.end())
                    {
                        throw ReflectError("the fragment shader reads " + Input.Name + " at location " +
                                           std::to_string(Input.Location) + ", which the vertex shader does not write");
                    }
                    if (Found->Type != Input.Type)
                    {
                        throw ReflectError("the vertex shader writes " + Found->Name +
                                           " and the fragment shader reads " + Input.Name + " at location " +
                                           std::to_string(Input.Location) + ", with different types");
                    }
                }
            }

            ProgramDesc& m_Out;
            StructTable m_Structs;
            std::vector<ShaderVarying> m_VertexOutputs;
        };
    } // namespace

    bool ReflectProgram(const StringView t_Name,
                        const std::span<const StageCode> t_Stages,
                        ProgramDesc& t_Out,
                        String& t_OutError)
    {
        t_Out = ProgramDesc{};
        t_Out.Name = t_Name;
        try
        {
            std::vector<std::pair<String, StageInterface>> Stages;
            uint32 Mask = 0;
            for (const StageCode& Each : t_Stages)
            {
                Stages.emplace_back(Each.File, StageReader(Each).Read());
                const uint32 Bit = StageBit(Stages.back().second.Stage);
                if ((Mask & Bit) != 0)
                {
                    throw ReflectError("it has two " + StageName(Bit) + " shaders");
                }
                Mask |= Bit;
            }
            if (Mask != StageBit(ShaderStage::Compute) &&
                Mask != (StageBit(ShaderStage::Vertex) | StageBit(ShaderStage::Fragment)))
            {
                throw ReflectError("a program is a vertex and a fragment shader with one name, or one compute shader");
            }
            // The vertex stage first, whatever order they were given in
            std::ranges::sort(Stages, {}, [](const auto& Each) { return StageBit(Each.second.Stage); });
            ProgramMerger Merger(t_Out);
            for (auto& [File, Stage] : Stages)
            {
                t_Out.Stages.push_back(ShaderStageFile{Stage.Stage, File});
                Merger.Add(std::move(Stage));
            }
            Merger.Finish();
            return true;
        }
        catch (const std::exception& Error)
        {
            // SPIRV-Cross reports a file that it cannot read as an exception too
            t_OutError = String(t_Name) + ": " + Error.what();
            return false;
        }
    }

    bool CheckEngineSets(const ProgramDesc& t_Desc, String& t_OutError)
    {
        for (const ShaderBinding& Each : t_Desc.Bindings)
        {
            if (Each.Set != 0)
            {
                t_OutError = t_Desc.Name + ": " + Each.Name + " is in descriptor set " + std::to_string(Each.Set) +
                             ". Engine programs use only set 0 (set 1 is for materials)";
                return false;
            }
        }
        return true;
    }

    bool CheckSurfaceSets(const ProgramDesc& t_Desc, String& t_OutError)
    {
        uint32 Blocks = 0;
        for (const ShaderBinding& Each : t_Desc.Bindings)
        {
            const String What = t_Desc.Name + ": " + Each.Name;
            // Set 2 has the lights of a transparent surface (Lighting/Scene.h)
            if (Each.Set == 0 || Each.Set == 2)
            {
                // A layout with no "set" is in set 0
                if (!Each.Name.starts_with("fling"))
                {
                    t_OutError = What + " is in a descriptor set of the engine (0 or 2). Write layout(set = 1, ...)";
                    return false;
                }
                continue;
            }
            if (Each.Set > 1)
            {
                t_OutError = What + " is in descriptor set " + std::to_string(Each.Set) + ". A surface uses set 1";
                return false;
            }
            const bool bBlock = Each.Kind == BindingKind::UniformBuffer;
            if ((!bBlock && Each.Kind != BindingKind::SampledImage) || Each.Count != 1)
            {
                t_OutError = What + ": a surface can have one uniform block and sampler2D textures, with no arrays";
                return false;
            }
            if (!bBlock && Each.Shape != ImageShape::Image2D)
            {
                t_OutError = What + ": a material can give a surface only sampler2D textures";
                return false;
            }
            if (bBlock && ++Blocks > 1)
            {
                t_OutError = What + " is a second uniform block: put all parameters of a surface in one";
                return false;
            }
        }
        for (const ShaderBinding& Each : t_Desc.BindingsOf(1))
        {
            const ShaderStruct* Params = t_Desc.FindStruct(Each.StructName);
            for (const ShaderMember& Member : Params != nullptr ? Params->Members : std::vector<ShaderMember>())
            {
                if (Member.Type.Kind == ScalarKind::Struct || Member.RowMajor)
                {
                    t_OutError = t_Desc.Name + ": parameter " + Member.Name +
                                 ": a parameter is a number, a vector, a matrix (not row_major) or an array of these";
                    return false;
                }
            }
        }
        // The one push constant block is the engine's: which view the vertex shader draws for
        if (t_Desc.Push.Size != 0 && (t_Desc.Push.StructName != "FlingPass" || t_Desc.Push.Size != sizeof(uint32)))
        {
            t_OutError = t_Desc.Name + ": a surface cannot have push constants";
            return false;
        }
        return true;
    }
} // namespace Fling::ShaderReflect
