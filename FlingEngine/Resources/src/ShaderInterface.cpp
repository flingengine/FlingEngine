#include "Json.h"
#include "ShaderInterface.h"
#include "Strings/Hash.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace Fling
{
    namespace
    {
        /** Goes up when the layout of the file changes, so an old file is refused */
        constexpr int FormatVersion = 2;
        constexpr uint32 SpirvMagic = 0x07230203;

        /** 64 bit values are text: other JSON readers keep only 53 bits of a number */
        String ToHex(const uint64 t_Value)
        {
            char Text[17] = {};
            std::snprintf(Text, sizeof(Text), "%016llx", static_cast<unsigned long long>(t_Value));
            return Text;
        }

        uint64 FromHex(const StringView t_Text)
        {
            uint64 Value = 0;
            for (const char C : t_Text)
            {
                const uint64 Digit = C >= 'a' ? static_cast<uint64>(C - 'a') + 10 : static_cast<uint64>(C - '0');
                Value = (Value << 4) | (Digit & 0xF);
            }
            return Value;
        }

        uint32 GetU32(const Json& t_Json, const StringView t_Key)
        {
            return static_cast<uint32>(t_Json.GetUInt64(t_Key));
        }

        void SetType(Json& t_Json, const ShaderType& t_Type)
        {
            t_Json.SetUInt64("kind", static_cast<uint32>(t_Type.Kind));
            t_Json.SetUInt64("rows", t_Type.Rows);
            t_Json.SetUInt64("columns", t_Type.Columns);
        }

        ShaderType GetType(const Json& t_Json)
        {
            return ShaderType{
                static_cast<ScalarKind>(GetU32(t_Json, "kind")), GetU32(t_Json, "rows"), GetU32(t_Json, "columns")};
        }

        template <typename T, typename Fn>
        Json ListToJson(const std::vector<T>& t_List, Fn&& t_Write)
        {
            Json Out = Json::Array();
            for (const T& Item : t_List)
            {
                Json Each = Json::Object();
                t_Write(Each, Item);
                Out.PushBack(Each);
            }
            return Out;
        }

        template <typename T, typename Fn>
        std::vector<T> ListFromJson(const Json& t_List, Fn&& t_Read)
        {
            std::vector<T> Out;
            for (size_t i = 0; i < t_List.Size(); ++i)
            {
                Out.push_back(t_Read(t_List.At(i)));
            }
            return Out;
        }

        void WriteVarying(Json& t_Json, const ShaderVarying& t_Item)
        {
            t_Json.SetUInt64("location", t_Item.Location);
            t_Json.Set("name", StringView(t_Item.Name));
            SetType(t_Json, t_Item.Type);
        }

        ShaderVarying ReadVarying(const Json& t_Json)
        {
            return ShaderVarying{GetU32(t_Json, "location"), t_Json.GetString("name"), GetType(t_Json)};
        }

        Json DescToJson(const ProgramDesc& t_Desc)
        {
            Json Out = Json::Object();
            Out.Set("name", StringView(t_Desc.Name));
            Out.Set("stages",
                    ListToJson(t_Desc.Stages,
                               [](Json& J, const ShaderStageFile& S)
                               {
                                   J.SetUInt64("stage", StageBit(S.Stage));
                                   J.Set("file", StringView(S.File));
                               }));
            Out.Set("bindings",
                    ListToJson(t_Desc.Bindings,
                               [](Json& J, const ShaderBinding& B)
                               {
                                   J.SetUInt64("set", B.Set);
                                   J.SetUInt64("binding", B.Binding);
                                   J.SetUInt64("resource", static_cast<uint32>(B.Kind));
                                   J.Set("name", StringView(B.Name));
                                   J.SetUInt64("stages", B.Stages);
                                   J.SetUInt64("count", B.Count);
                                   SetType(J, B.Element);
                                   J.Set("struct", StringView(B.StructName));
                                   J.SetUInt64("size", B.ElementSize);
                                   J.SetUInt64("shape", static_cast<uint32>(B.Shape));
                               }));
            Json Push = Json::Object();
            Push.Set("struct", StringView(t_Desc.Push.StructName));
            Push.SetUInt64("stages", t_Desc.Push.Stages);
            Push.SetUInt64("size", t_Desc.Push.Size);
            Out.Set("push", Push);
            Out.Set("inputs", ListToJson(t_Desc.Inputs, WriteVarying));
            Out.Set("outputs", ListToJson(t_Desc.Outputs, WriteVarying));
            Out.Set("constants",
                    ListToJson(t_Desc.Constants,
                               [](Json& J, const ShaderConstant& C)
                               {
                                   J.SetUInt64("id", C.Id);
                                   J.Set("name", StringView(C.Name));
                                   J.SetUInt64("kind", static_cast<uint32>(C.Kind));
                                   J.SetUInt64("default", C.DefaultBits);
                                   J.SetUInt64("stages", C.Stages);
                               }));
            Out.Set("structs",
                    ListToJson(t_Desc.Structs,
                               [](Json& J, const ShaderStruct& S)
                               {
                                   J.Set("name", StringView(S.Name));
                                   J.SetUInt64("size", S.Size);
                                   J.Set("members",
                                         ListToJson(S.Members,
                                                    [](Json& K, const ShaderMember& M)
                                                    {
                                                        K.Set("name", StringView(M.Name));
                                                        SetType(K, M.Type);
                                                        K.Set("struct", StringView(M.StructName));
                                                        K.SetUInt64("offset", M.Offset);
                                                        K.SetUInt64("size", M.Size);
                                                        K.SetUInt64("arrayCount", M.ArrayCount);
                                                        K.SetUInt64("arrayStride", M.ArrayStride);
                                                        K.SetUInt64("matrixStride", M.MatrixStride);
                                                        K.Set("rowMajor", M.RowMajor);
                                                    }));
                               }));
            for (uint32 i = 0; i < 3; ++i)
            {
                Out.SetUInt64(i == 0 ? "groupX" : i == 1 ? "groupY" : "groupZ", t_Desc.GroupSize[i]);
            }
            return Out;
        }

        ProgramDesc DescFromJson(const Json& t_Json)
        {
            ProgramDesc Out;
            Out.Name = t_Json.GetString("name");
            Out.Stages = ListFromJson<ShaderStageFile>(
                t_Json.Get("stages"),
                [](const Json& J)
                { return ShaderStageFile{static_cast<ShaderStage>(GetU32(J, "stage")), J.GetString("file")}; });
            Out.Bindings = ListFromJson<ShaderBinding>(t_Json.Get("bindings"),
                                                       [](const Json& J)
                                                       {
                                                           ShaderBinding B;
                                                           B.Set = GetU32(J, "set");
                                                           B.Binding = GetU32(J, "binding");
                                                           B.Kind = static_cast<BindingKind>(GetU32(J, "resource"));
                                                           B.Name = J.GetString("name");
                                                           B.Stages = GetU32(J, "stages");
                                                           B.Count = GetU32(J, "count");
                                                           B.Element = GetType(J);
                                                           B.StructName = J.GetString("struct");
                                                           B.ElementSize = GetU32(J, "size");
                                                           B.Shape = static_cast<ImageShape>(GetU32(J, "shape"));
                                                           return B;
                                                       });
            const Json Push = t_Json.Get("push");
            Out.Push = ShaderPushConstants{Push.GetString("struct"), GetU32(Push, "stages"), GetU32(Push, "size")};
            Out.Inputs = ListFromJson<ShaderVarying>(t_Json.Get("inputs"), ReadVarying);
            Out.Outputs = ListFromJson<ShaderVarying>(t_Json.Get("outputs"), ReadVarying);
            Out.Constants =
                ListFromJson<ShaderConstant>(t_Json.Get("constants"),
                                             [](const Json& J)
                                             {
                                                 return ShaderConstant{GetU32(J, "id"),
                                                                       J.GetString("name"),
                                                                       static_cast<ScalarKind>(GetU32(J, "kind")),
                                                                       GetU32(J, "default"),
                                                                       GetU32(J, "stages")};
                                             });
            Out.Structs = ListFromJson<ShaderStruct>(t_Json.Get("structs"),
                                                     [](const Json& J)
                                                     {
                                                         ShaderStruct S;
                                                         S.Name = J.GetString("name");
                                                         S.Size = GetU32(J, "size");
                                                         S.Members = ListFromJson<ShaderMember>(
                                                             J.Get("members"),
                                                             [](const Json& K)
                                                             {
                                                                 ShaderMember M;
                                                                 M.Name = K.GetString("name");
                                                                 M.Type = GetType(K);
                                                                 M.StructName = K.GetString("struct");
                                                                 M.Offset = GetU32(K, "offset");
                                                                 M.Size = GetU32(K, "size");
                                                                 M.ArrayCount = GetU32(K, "arrayCount");
                                                                 M.ArrayStride = GetU32(K, "arrayStride");
                                                                 M.MatrixStride = GetU32(K, "matrixStride");
                                                                 M.RowMajor = K.GetBool("rowMajor");
                                                                 return M;
                                                             });
                                                         return S;
                                                     });
            Out.GroupSize[0] = GetU32(t_Json, "groupX");
            Out.GroupSize[1] = GetU32(t_Json, "groupY");
            Out.GroupSize[2] = GetU32(t_Json, "groupZ");
            return Out;
        }
    } // namespace

    const ShaderStruct* ProgramDesc::FindStruct(const StringView t_Name) const
    {
        const auto Found = std::ranges::find(Structs, t_Name, &ShaderStruct::Name);
        return Found == Structs.end() ? nullptr : &*Found;
    }

    const ShaderBinding* ProgramDesc::FindBinding(const StringView t_Name) const
    {
        const auto Found = std::ranges::find(Bindings, t_Name, &ShaderBinding::Name);
        return Found == Bindings.end() ? nullptr : &*Found;
    }

    std::vector<ShaderBinding> ProgramDesc::BindingsOf(const uint32 t_Set) const
    {
        std::vector<ShaderBinding> Out;
        std::ranges::copy_if(Bindings, std::back_inserter(Out), [&](const ShaderBinding& B) { return B.Set == t_Set; });
        return Out;
    }

    uint32 ProgramDesc::SetCount() const
    {
        uint32 Count = 0;
        for (const ShaderBinding& Each : Bindings)
        {
            Count = std::max(Count, Each.Set + 1);
        }
        return Count;
    }

    uint64 ProgramDesc::InterfaceHash() const
    {
        // The JSON has every field, no float, and its keys in alphabetical order
        return HashText(DescToJson(*this).Dump(0));
    }

    String ProgramFile::ToText() const
    {
        Json Out = Json::Object();
        Out.Set("version", FormatVersion);
        Out.Set("interface", StringView(ToHex(Desc.InterfaceHash())));
        Out.Set("source", StringView(ToHex(SourceHash)));
        Out.Set("maxOffset", MaxOffset);
        Out.Set("emissive", HasEmissive);
        Out.Set("transparent", IsTransparent);
        Out.Set("cutout", IsCutout);
        Out.Set("program", DescToJson(Desc));
        Json Hashes = Json::Array();
        for (const uint64 Hash : CodeHashes)
        {
            Json Each = Json::Object();
            Each.Set("hash", StringView(ToHex(Hash)));
            Hashes.PushBack(Each);
        }
        Out.Set("code", Hashes);
        return Out.Dump(1) + "\n";
    }

    bool ProgramFile::FromText(const StringView t_Text, ProgramFile& t_Out, String& t_OutError)
    {
        try
        {
            const Json In = Json::Parse(t_Text);
            if (!In.IsObject() || In.GetInt("version", -1) != FormatVersion)
            {
                t_OutError = "it is not a program file of version " + std::to_string(FormatVersion);
                return false;
            }
            t_Out = ProgramFile{};
            t_Out.Desc = DescFromJson(In.Get("program"));
            t_Out.CodeHashes =
                ListFromJson<uint64>(In.Get("code"), [](const Json& J) { return FromHex(J.GetString("hash")); });
            t_Out.SourceHash = FromHex(In.GetString("source"));
            t_Out.MaxOffset = In.GetFloat("maxOffset");
            t_Out.HasEmissive = In.GetBool("emissive");
            t_Out.IsTransparent = In.GetBool("transparent");
            t_Out.IsCutout = In.GetBool("cutout");
            if (t_Out.Desc.Stages.empty() || t_Out.CodeHashes.size() != t_Out.Desc.Stages.size() ||
                t_Out.Desc.InterfaceHash() != FromHex(In.GetString("interface")))
            {
                t_OutError = "its contents do not match their own hash";
                return false;
            }
            return true;
        }
        catch (const std::exception& Error)
        {
            t_OutError = Error.what();
            return false;
        }
    }

    uint64 ShaderCodeHash(const std::span<const uint32> t_Code)
    {
        return HashText(StringView(reinterpret_cast<const char*>(t_Code.data()), t_Code.size_bytes()));
    }

    bool ReadTextFile(const StringView t_Path, String& t_Out, String& t_OutError)
    {
        const std::filesystem::path Path = PathFromUtf8(t_Path);
        std::ifstream File(Path, std::ios::binary);
        // On Linux a folder opens as a file, and the first read of it throws
        std::error_code Ignored;
        if (!File || std::filesystem::is_directory(Path, Ignored))
        {
            t_OutError = "cannot open " + String(t_Path);
            return false;
        }
        t_Out.assign(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
        return true;
    }

    bool ReadShaderCode(const StringView t_Path, std::vector<uint32>& t_Out, String& t_OutError)
    {
        String Bytes;
        if (!ReadTextFile(t_Path, Bytes, t_OutError))
        {
            return false;
        }
        // The header of a SPIR-V file is 5 words
        if (Bytes.size() < 5 * sizeof(uint32) || Bytes.size() % sizeof(uint32) != 0)
        {
            t_OutError = String(t_Path) + " is not a compiled shader (" + std::to_string(Bytes.size()) + " bytes)";
            return false;
        }
        t_Out.resize(Bytes.size() / sizeof(uint32));
        std::memcpy(t_Out.data(), Bytes.data(), Bytes.size());
        if (t_Out[0] != SpirvMagic)
        {
            t_OutError = String(t_Path) + " is not a compiled shader (it does not start with the SPIR-V number)";
            return false;
        }
        return true;
    }
} // namespace Fling
