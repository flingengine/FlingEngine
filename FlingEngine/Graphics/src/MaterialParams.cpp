#include "MaterialParams.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Fling
{
    namespace
    {
        /** The type of a parameter as the author writes it */
        String TypeText(const ShaderMember& t_Member)
        {
            const ShaderType& Type = t_Member.Type;
            const String Rows = std::to_string(Type.Rows);
            String Out;
            if (Type.Columns > 1)
            {
                Out = "mat" + std::to_string(Type.Columns) + (Type.Columns == Type.Rows ? "" : "x" + Rows);
            }
            else if (Type.Rows > 1)
            {
                Out = (Type.Kind == ScalarKind::Int ? "ivec" : Type.Kind == ScalarKind::Uint ? "uvec" : "vec") + Rows;
            }
            else
            {
                Out = Type.Kind == ScalarKind::Int ? "int" : Type.Kind == ScalarKind::Uint ? "uint" : "float";
            }
            return t_Member.ArrayStride != 0 ? Out + "[" + std::to_string(t_Member.ArrayCount) + "]" : Out;
        }

        template <typename T>
        bool WriteWhole(const double t_Value, uint8* t_Out)
        {
            if (!(t_Value >= static_cast<double>(std::numeric_limits<T>::min()) &&
                  t_Value <= static_cast<double>(std::numeric_limits<T>::max())) ||
                std::floor(t_Value) != t_Value)
            {
                return false;
            }
            const T Value = static_cast<T>(t_Value);
            std::memcpy(t_Out, &Value, sizeof(Value));
            return true;
        }

        bool WriteNumber(const ScalarKind t_Kind, const double t_Value, uint8* t_Out)
        {
            if (t_Kind == ScalarKind::Int)
            {
                return WriteWhole<int32>(t_Value, t_Out);
            }
            if (t_Kind == ScalarKind::Uint)
            {
                return WriteWhole<uint32>(t_Value, t_Out);
            }
            // The range check comes first: the cast of a double that a float cannot hold is undefined
            if (!std::isfinite(t_Value) || std::abs(t_Value) > static_cast<double>(std::numeric_limits<float>::max()))
            {
                return false;
            }
            const float Value = static_cast<float>(t_Value);
            std::memcpy(t_Out, &Value, sizeof(Value));
            return true;
        }
    } // namespace

    const ShaderStruct* MaterialParams::FindBlock(const ProgramDesc& t_Surface)
    {
        for (const ShaderBinding& Each : t_Surface.Bindings)
        {
            if (Each.Set == 1 && Each.Kind == BindingKind::UniformBuffer)
            {
                return t_Surface.FindStruct(Each.StructName);
            }
        }
        return nullptr;
    }

    std::vector<uint8> MaterialParams::Pack(const ShaderStruct& t_Block,
                                            const Material::Params& t_Params,
                                            std::vector<String>& t_OutProblems)
    {
        std::vector<uint8> Out(t_Block.Size, 0);
        for (const ShaderMember& Member : t_Block.Members)
        {
            const auto Found = t_Params.find(Member.Name);
            if (Found == t_Params.end())
            {
                t_OutProblems.push_back("parameter " + Member.Name + " (" + TypeText(Member) +
                                        ") has no value: it is 0");
                continue;
            }
            const std::vector<double>& Values = Found->second;
            const ShaderType& Type = Member.Type;
            const size_t Count = size_t{Type.Rows} * Type.Columns * Member.ArrayCount;
            if (Values.size() != Count)
            {
                t_OutProblems.push_back("parameter " + Member.Name + " (" + TypeText(Member) + ") needs " +
                                        std::to_string(Count) + " number(s), not " + std::to_string(Values.size()));
                continue;
            }
            std::vector<uint8> Bytes(Out);
            bool bFits = true;
            size_t Next = 0;
            for (uint32 Element = 0; Element < Member.ArrayCount; ++Element)
            {
                for (uint32 Column = 0; Column < Type.Columns; ++Column)
                {
                    for (uint32 Row = 0; Row < Type.Rows; ++Row)
                    {
                        const size_t At = size_t{Member.Offset} + size_t{Element} * Member.ArrayStride +
                                          size_t{Column} * Member.MatrixStride + size_t{Row} * 4;
                        bFits = bFits && At + 4 <= Bytes.size() &&
                                WriteNumber(Type.Kind, Values[Next++], Bytes.data() + At);
                    }
                }
            }
            if (!bFits)
            {
                t_OutProblems.push_back("parameter " + Member.Name + " (" + TypeText(Member) +
                                        ") has a number that its type cannot hold");
                continue;
            }
            Out = std::move(Bytes);
        }
        for (const auto& [Name, Values] : t_Params)
        {
            if (std::ranges::find(t_Block.Members, Name, &ShaderMember::Name) == t_Block.Members.end())
            {
                t_OutProblems.push_back("the surface has no parameter " + Name);
            }
        }
        return Out;
    }
} // namespace Fling
