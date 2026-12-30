#include "ShaderReflect.h"
#include "SurfaceSource.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace Fling::ShaderReflect
{
    namespace
    {
        /** Thrown inside this file only: GenerateHeader turns it into its error text */
        struct HeaderError : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        /** C++ words that a GLSL name can be, and the names that the header itself uses */
        constexpr auto ReservedNames = std::to_array<StringView>({"alignas",
                                                                  "alignof",
                                                                  "and",
                                                                  "and_eq",
                                                                  "asm",
                                                                  "auto",
                                                                  "bitand",
                                                                  "bitor",
                                                                  "bool",
                                                                  "break",
                                                                  "case",
                                                                  "catch",
                                                                  "char",
                                                                  "class",
                                                                  "co_await",
                                                                  "co_return",
                                                                  "co_yield",
                                                                  "compl",
                                                                  "concept",
                                                                  "const",
                                                                  "const_cast",
                                                                  "consteval",
                                                                  "constexpr",
                                                                  "constinit",
                                                                  "continue",
                                                                  "decltype",
                                                                  "default",
                                                                  "delete",
                                                                  "do",
                                                                  "double",
                                                                  "dynamic_cast",
                                                                  "else",
                                                                  "enum",
                                                                  "explicit",
                                                                  "export",
                                                                  "extern",
                                                                  "false",
                                                                  "far",
                                                                  "float",
                                                                  "for",
                                                                  "friend",
                                                                  "glm",
                                                                  "goto",
                                                                  "if",
                                                                  "inline",
                                                                  "int",
                                                                  "int32",
                                                                  "long",
                                                                  "mutable",
                                                                  "namespace",
                                                                  "near",
                                                                  "new",
                                                                  "noexcept",
                                                                  "not",
                                                                  "not_eq",
                                                                  "nullptr",
                                                                  "operator",
                                                                  "or",
                                                                  "or_eq",
                                                                  "private",
                                                                  "protected",
                                                                  "public",
                                                                  "register",
                                                                  "reinterpret_cast",
                                                                  "requires",
                                                                  "return",
                                                                  "short",
                                                                  "signed",
                                                                  "sizeof",
                                                                  "static",
                                                                  "static_assert",
                                                                  "static_cast",
                                                                  "std",
                                                                  "struct",
                                                                  "switch",
                                                                  "template",
                                                                  "this",
                                                                  "thread_local",
                                                                  "throw",
                                                                  "true",
                                                                  "try",
                                                                  "typedef",
                                                                  "typeid",
                                                                  "typename",
                                                                  "uint32",
                                                                  "uint64",
                                                                  "union",
                                                                  "unsigned",
                                                                  "using",
                                                                  "virtual",
                                                                  "void",
                                                                  "volatile",
                                                                  "wchar_t",
                                                                  "while",
                                                                  "xor",
                                                                  "xor_eq",
                                                                  "Bindings",
                                                                  "Constants",
                                                                  "Desc",
                                                                  "Ids",
                                                                  "InterfaceHash",
                                                                  "WriteTo",
                                                                  "Bits"});

        String CppName(const StringView t_Name)
        {
            String Out;
            for (const char C : t_Name)
            {
                const bool bGood =
                    (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '_';
                Out += bGood ? C : '_';
            }
            if (Out.empty() || (Out[0] >= '0' && Out[0] <= '9'))
            {
                Out.insert(0, "_");
            }
            return std::ranges::find(ReservedNames, StringView(Out)) != ReservedNames.end() ? Out + "_" : Out;
        }

        String Number(const uint32 t_Value)
        {
            return std::to_string(t_Value);
        }

        /** The C++ type of a scalar, vector or matrix */
        String CppType(const ShaderType& t_Type)
        {
            const bool bFloat = t_Type.Kind == ScalarKind::Float;
            const bool bInt = t_Type.Kind == ScalarKind::Int;
            if (t_Type.Kind == ScalarKind::Bool)
            {
                return "bool";
            }
            if (t_Type.Columns > 1)
            {
                const String Size = t_Type.Columns == t_Type.Rows ? Number(t_Type.Rows)
                                                                  : Number(t_Type.Columns) + "x" + Number(t_Type.Rows);
                return "glm::mat" + Size;
            }
            if (t_Type.Rows > 1)
            {
                return String("glm::") + (bFloat ? "" : bInt ? "i" : "u") + "vec" + Number(t_Type.Rows);
            }
            return bFloat ? "float" : bInt ? "int32" : "uint32";
        }

        /** The type as the shader writes it, for messages */
        String GlslType(const ShaderMember& t_Member)
        {
            String Out = t_Member.Type.Kind == ScalarKind::Struct ? t_Member.StructName : CppType(t_Member.Type);
            if (Out.starts_with("glm::"))
            {
                Out.erase(0, 5);
            }
            if (Out == "uint32" || Out == "int32")
            {
                Out.resize(Out.size() - 2);
            }
            if (t_Member.ArrayStride != 0)
            {
                Out += "[" + (t_Member.ArrayCount == 0 ? String() : Number(t_Member.ArrayCount)) + "]";
            }
            return Out;
        }

        String Quoted(const StringView t_Text)
        {
            return "\"" + String(t_Text) + "\"";
        }

        /** A float with exactly these bits. The same text on every platform, which printf("%a") does not give. */
        String FloatText(const uint32 t_Bits)
        {
            char Text[64] = {};
            std::snprintf(Text, sizeof(Text), "std::bit_cast<float>(0x%08xu)", t_Bits);
            return Text;
        }

        class HeaderWriter
        {
        public:
            explicit HeaderWriter(const ProgramDesc& t_Desc) : m_Desc(t_Desc)
            {
                // "Deferred/deferred" is the namespace Fling::Shaders::Deferred::deferred
                m_Namespace = "Fling::Shaders";
                StringView Rest = t_Desc.Name;
                // The header of Materials/Default.surface is Shaders/Materials/Default.h
                if (Rest.ends_with(SurfaceSource::Extension))
                {
                    Rest.remove_suffix(StringView(SurfaceSource::Extension).size());
                }
                while (!Rest.empty())
                {
                    const size_t Slash = Rest.find('/');
                    m_Namespace += "::" + CppName(Rest.substr(0, Slash));
                    Rest = Slash == StringView::npos ? StringView() : Rest.substr(Slash + 1);
                }
            }

            String Write()
            {
                String Sources;
                for (const ShaderStageFile& Each : m_Desc.Stages)
                {
                    // The shader itself is the compiled file without ".spv"
                    const StringView File = Each.File;
                    Sources += Sources.empty() ? "" : " and ";
                    Sources += File.ends_with(".spv") ? File.substr(0, File.size() - 4) : File;
                }
                Line("// Generated by FlingShaderGen from " + Sources + ". Do not edit.");
                Line("#pragma once");
                Line();
                Line("#include \"FlingMath.h\"");
                Line("#include \"ShaderBindings.h\"");
                Line("#include \"ShaderInterface.h\"");
                Line();
                Line("#include <array>");
                Line("#include <bit>");
                Line("#include <cstddef>");
                Line();
                Line("namespace " + m_Namespace);
                Line("{");
                for (const ShaderStruct& Struct : m_Desc.Structs)
                {
                    if (IsUsed(Struct.Name))
                    {
                        WriteStruct(Struct);
                    }
                }
                WriteBindings();
                WriteConstants();
                char Hash[32] = {};
                std::snprintf(
                    Hash, sizeof(Hash), "0x%016llxull", static_cast<unsigned long long>(m_Desc.InterfaceHash()));
                Line("    /** ProgramDesc::InterfaceHash of Desc() */");
                Line("    inline constexpr uint64 InterfaceHash = " + String(Hash) + ";");
                Line();
                WriteDesc();
                Line("} // namespace " + m_Namespace);
                return std::move(m_Out);
            }

        private:
            void Line(const StringView t_Text = {})
            {
                m_Out += t_Text;
                m_Out += '\n';
            }

            /** Only descriptor set 0 and the push constants have C++ types: the set of a surface is filled by name */
            bool IsUsed(const StringView t_Struct) const
            {
                if (m_Desc.Push.StructName == t_Struct)
                {
                    return true;
                }
                for (const ShaderBinding& Each : m_Desc.Bindings)
                {
                    if (Each.Set == 0 && Contains(Each.StructName, t_Struct))
                    {
                        return true;
                    }
                }
                return !m_Desc.Push.StructName.empty() && Contains(m_Desc.Push.StructName, t_Struct);
            }

            bool Contains(const StringView t_Outer, const StringView t_Struct) const
            {
                if (t_Outer == t_Struct)
                {
                    return true;
                }
                const ShaderStruct* Outer = m_Desc.FindStruct(t_Outer);
                return Outer != nullptr &&
                       std::ranges::any_of(Outer->Members,
                                           [&](const ShaderMember& M)
                                           { return !M.StructName.empty() && Contains(M.StructName, t_Struct); });
            }

            /** A field cannot have the same name as an unqualified type in its struct */
            String StructType(const StringView t_Struct, const auto& t_HasField) const
            {
                const String Name = CppName(t_Struct);
                return t_HasField(Name) ? "::" + m_Namespace + "::" + Name : Name;
            }

            [[noreturn]] void
            Fail(const ShaderStruct& t_Struct, const ShaderMember& t_Member, const StringView t_Why) const
            {
                throw HeaderError(m_Desc.Name + ": block " + t_Struct.Name + ", member " + t_Member.Name + " (" +
                                  GlslType(t_Member) + "): " + String(t_Why));
            }

            /** Refuse a member whose C++ type has another layout, and say what to use */
            void CheckMember(const ShaderStruct& t_Struct, const ShaderMember& t_Member) const
            {
                if (t_Member.RowMajor)
                {
                    Fail(t_Struct, t_Member, "row_major has no C++ type. Use the default, column_major");
                }
                if (t_Member.Type.Columns > 1 && t_Member.MatrixStride != 4 * t_Member.Type.Rows)
                {
                    Fail(t_Struct,
                         t_Member,
                         "each column takes " + Number(t_Member.MatrixStride) + " bytes here, but " +
                             Number(4 * t_Member.Type.Rows) + " in C++. Use mat4, or mat" +
                             Number(t_Member.Type.Columns) + "x4");
                }
                if (t_Member.ArrayStride != 0 && t_Member.ArrayCount == 0)
                {
                    Fail(t_Struct,
                         t_Member,
                         "an array with no size must be the only member of its block. Put it in a buffer of its own");
                }
                if (t_Member.ArrayStride != 0 && t_Member.ArrayStride != t_Member.Size)
                {
                    const bool bFloat = t_Member.Type.Kind == ScalarKind::Float;
                    const bool bInt = t_Member.Type.Kind == ScalarKind::Int;
                    Fail(t_Struct,
                         t_Member,
                         "each element takes " + Number(t_Member.ArrayStride) + " bytes here, but " +
                             Number(t_Member.Size) + " in C++. Use an array of " +
                             (bFloat ? "vec4"
                              : bInt ? "ivec4"
                                     : "uvec4"));
                }
            }

            void WritePadding(const uint32 t_From, const uint32 t_To, uint32& t_InOutCount, const auto& t_HasField)
            {
                if (t_To > t_From)
                {
                    const uint32 Words = (t_To - t_From) / 4;
                    // The shader can have a member with such a name
                    while (t_HasField("_pad" + Number(t_InOutCount)))
                    {
                        ++t_InOutCount;
                    }
                    Line("        uint32 _pad" + Number(t_InOutCount++) + "[" + Number(Words) + "] = {};");
                }
            }

            void WriteStruct(const ShaderStruct& t_Struct)
            {
                const String Name = CppName(t_Struct.Name);
                auto HasField = [&](const StringView t_Field)
                {
                    return std::ranges::any_of(t_Struct.Members,
                                               [&](const ShaderMember& M) { return CppName(M.Name) == t_Field; });
                };
                Line("    struct " + Name);
                Line("    {");
                uint32 End = 0;
                uint32 Pads = 0;
                for (const ShaderMember& Member : t_Struct.Members)
                {
                    CheckMember(t_Struct, Member);
                    WritePadding(End, Member.Offset, Pads, HasField);
                    const String Type = Member.Type.Kind == ScalarKind::Struct ? StructType(Member.StructName, HasField)
                                                                               : CppType(Member.Type);
                    const bool bArray = Member.ArrayStride != 0;
                    Line("        " + Type + " " + CppName(Member.Name) +
                         (bArray ? "[" + Number(Member.ArrayCount) + "]" : String()) + " = {};");
                    End = Member.Offset + (bArray ? Member.ArrayStride * Member.ArrayCount : Member.Size);
                }
                WritePadding(End, t_Struct.Size, Pads, HasField);
                Line("    };");
                for (const ShaderMember& Member : t_Struct.Members)
                {
                    Line("    static_assert(offsetof(" + Name + ", " + CppName(Member.Name) +
                         ") == " + Number(Member.Offset) + ");");
                }
                Line("    static_assert(sizeof(" + Name + ") == " + Number(t_Struct.Size) + ");");
                Line();
            }

            String RefType(const ShaderBinding& t_Binding, const auto& t_HasField) const
            {
                const String Element = t_Binding.Element.Kind == ScalarKind::Struct
                                           ? StructType(t_Binding.StructName, t_HasField)
                                           : CppType(t_Binding.Element);
                switch (t_Binding.Kind)
                {
                case BindingKind::UniformBuffer:
                    return "UniformRef<" + Element + ">";
                case BindingKind::StorageBuffer:
                    return "StorageRef<" + Element + ">";
                case BindingKind::SampledImage:
                    return "SampledRef";
                default:
                    return "StorageImageRef";
                }
            }

            void WriteBindings()
            {
                const std::vector<ShaderBinding> Bindings = m_Desc.BindingsOf(0);
                if (Bindings.empty())
                {
                    return;
                }
                auto HasField = [&](const StringView t_Field)
                {
                    return std::ranges::any_of(Bindings,
                                               [&](const ShaderBinding& B) { return CppName(B.Name) == t_Field; });
                };
                for (const ShaderBinding& Each : Bindings)
                {
                    if (Each.Count != 1)
                    {
                        throw HeaderError(m_Desc.Name + ": " + Each.Name +
                                          " is an array of textures, which an engine program cannot have. Give each "
                                          "texture its own binding, or use a texture array (sampler2DArray)");
                    }
                    if (Each.Element.Kind != ScalarKind::Struct && Each.Kind == BindingKind::StorageBuffer &&
                        Each.ElementSize != 4 * Each.Element.Rows * Each.Element.Columns)
                    {
                        throw HeaderError(m_Desc.Name + ": block " + Each.Name + ": each element takes " +
                                          Number(Each.ElementSize) + " bytes here, but " +
                                          Number(4 * Each.Element.Rows * Each.Element.Columns) +
                                          " in C++. Use an array of vec4 or mat4");
                    }
                }
                Line("    /** Everything the program reads and writes. A field that is not set is a compile error. */");
                Line("    struct Bindings");
                Line("    {");
                for (const ShaderBinding& Each : Bindings)
                {
                    Line("        " + RefType(Each, HasField) + " " + CppName(Each.Name) + "; // binding " +
                         Number(Each.Binding));
                }
                Line();
                Line("        void WriteTo(DescriptorWriter& t_Writer) const");
                Line("        {");
                for (const ShaderBinding& Each : Bindings)
                {
                    Line("            t_Writer.Add(" + Number(Each.Binding) + ", " + CppName(Each.Name) + ");");
                }
                Line("        }");
                Line("    };");
                Line();
                Line("    /** One binding, to change it alone (ShaderProgram::WriteOne) */");
                Line("    struct Ids");
                Line("    {");
                for (const ShaderBinding& Each : Bindings)
                {
                    Line("        static constexpr BindingId<" + RefType(Each, HasField) + "> " + CppName(Each.Name) +
                         "{" + Number(Each.Binding) + "};");
                }
                Line("    };");
                Line();
            }

            void WriteConstants()
            {
                if (m_Desc.Constants.empty())
                {
                    return;
                }
                Line("    /** Specialization constants, with the defaults of the shader */");
                Line("    struct Constants");
                Line("    {");
                String Bits;
                for (const ShaderConstant& Each : m_Desc.Constants)
                {
                    const String Name = CppName(Each.Name);
                    const String Type = CppType(ShaderType{Each.Kind});
                    String Value;
                    switch (Each.Kind)
                    {
                    case ScalarKind::Bool:
                        Value = Each.DefaultBits != 0 ? "true" : "false";
                        Bits += (Bits.empty() ? "" : ", ") + Name + " ? 1u : 0u";
                        break;
                    case ScalarKind::Float:
                        Value = FloatText(Each.DefaultBits);
                        Bits += (Bits.empty() ? "" : ", ") + ("std::bit_cast<uint32>(" + Name + ")");
                        break;
                    default:
                        Value = "static_cast<" + Type + ">(" + Number(Each.DefaultBits) + "u)";
                        Bits += (Bits.empty() ? "" : ", ") + ("static_cast<uint32>(" + Name + ")");
                        break;
                    }
                    Line("        " + Type + " " + Name + " = " + Value + "; // constant_id " + Number(Each.Id));
                }
                const String Array = "std::array<uint32, " + Number(static_cast<uint32>(m_Desc.Constants.size())) + ">";
                Line();
                Line("        /** The values in the order of ProgramDesc::Constants */");
                Line("        " + Array + " Bits() const { return {" + Bits + "}; }");
                Line("    };");
                Line();
            }

            static String TypeValue(const ShaderType& t_Type)
            {
                constexpr const char* Kinds[] = {"Float", "Int", "Uint", "Bool", "Struct"};
                return String("{ScalarKind::") + Kinds[static_cast<uint32>(t_Type.Kind)] + ", " + Number(t_Type.Rows) +
                       ", " + Number(t_Type.Columns) + "}";
            }

            void WriteVaryings(const StringView t_List, const std::vector<ShaderVarying>& t_Varyings)
            {
                for (const ShaderVarying& Each : t_Varyings)
                {
                    Line("            D." + String(t_List) + ".push_back({" + Number(Each.Location) + ", " +
                         Quoted(Each.Name) + ", " + TypeValue(Each.Type) + "});");
                }
            }

            void WriteDesc()
            {
                constexpr const char* Kinds[] = {"UniformBuffer", "StorageBuffer", "SampledImage", "StorageImage"};
                constexpr const char* Shapes[] = {"None", "Image2D", "Cube", "Other"};
                Line("    /** The interface of the program, for ShaderProgram::Create */");
                Line("    inline const ProgramDesc& Desc()");
                Line("    {");
                Line("        static const ProgramDesc Value = []");
                Line("        {");
                Line("            ProgramDesc D;");
                Line("            D.Name = " + Quoted(m_Desc.Name) + ";");
                for (const ShaderStageFile& Each : m_Desc.Stages)
                {
                    const char* Stage = Each.Stage == ShaderStage::Vertex     ? "Vertex"
                                        : Each.Stage == ShaderStage::Fragment ? "Fragment"
                                                                              : "Compute";
                    Line(String("            D.Stages.push_back({ShaderStage::") + Stage + ", " + Quoted(Each.File) +
                         "});");
                }
                for (const ShaderBinding& Each : m_Desc.Bindings)
                {
                    Line("            D.Bindings.push_back({" + Number(Each.Set) + ", " + Number(Each.Binding) +
                         ", BindingKind::" + Kinds[static_cast<uint32>(Each.Kind)] + ", " + Quoted(Each.Name) + ", " +
                         Number(Each.Stages) + ", " + Number(Each.Count) + ", " + TypeValue(Each.Element) + ", " +
                         Quoted(Each.StructName) + ", " + Number(Each.ElementSize) +
                         ", ImageShape::" + Shapes[static_cast<uint32>(Each.Shape)] + "});");
                }
                if (m_Desc.Push.Size != 0)
                {
                    Line("            D.Push = {" + Quoted(m_Desc.Push.StructName) + ", " + Number(m_Desc.Push.Stages) +
                         ", " + Number(m_Desc.Push.Size) + "};");
                }
                WriteVaryings("Inputs", m_Desc.Inputs);
                WriteVaryings("Outputs", m_Desc.Outputs);
                for (const ShaderConstant& Each : m_Desc.Constants)
                {
                    constexpr const char* Scalars[] = {"Float", "Int", "Uint", "Bool", "Struct"};
                    Line("            D.Constants.push_back({" + Number(Each.Id) + ", " + Quoted(Each.Name) +
                         ", ScalarKind::" + Scalars[static_cast<uint32>(Each.Kind)] + ", " + Number(Each.DefaultBits) +
                         "u, " + Number(Each.Stages) + "});");
                }
                for (const ShaderStruct& Struct : m_Desc.Structs)
                {
                    Line("            D.Structs.push_back({" + Quoted(Struct.Name) + ", " + Number(Struct.Size) +
                         ", {}});");
                    for (const ShaderMember& M : Struct.Members)
                    {
                        Line("            D.Structs.back().Members.push_back({" + Quoted(M.Name) + ", " +
                             TypeValue(M.Type) + ", " + Quoted(M.StructName) + ", " + Number(M.Offset) + ", " +
                             Number(M.Size) + ", " + Number(M.ArrayCount) + ", " + Number(M.ArrayStride) + ", " +
                             Number(M.MatrixStride) + ", " + (M.RowMajor ? "true" : "false") + "});");
                    }
                }
                for (uint32 i = 0; i < 3 && m_Desc.IsCompute(); ++i)
                {
                    Line("            D.GroupSize[" + Number(i) + "] = " + Number(m_Desc.GroupSize[i]) + ";");
                }
                Line("            return D;");
                Line("        }();");
                Line("        return Value;");
                Line("    }");
            }

            const ProgramDesc& m_Desc;
            String m_Namespace;
            String m_Out;
        };
    } // namespace

    bool GenerateHeader(const ProgramDesc& t_Desc, String& t_Out, String& t_OutError)
    {
        try
        {
            t_Out = HeaderWriter(t_Desc).Write();
            return true;
        }
        catch (const HeaderError& Error)
        {
            t_OutError = Error.what();
            return false;
        }
    }
} // namespace Fling::ShaderReflect
