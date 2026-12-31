#include "Components/EntityGuid.h"
#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "Ecs/WorldEdit.h"
#include "HierarchyUtil.h"
#include "MathUtils.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <type_traits>
#include <unordered_map>

#if WITH_DEV_TOOLS
namespace Fling
{
    namespace
    {
        /** How far the length of a quaternion may be from 1. */
        constexpr double RotationTolerance = 1e-3;

        constexpr StringView VersionKey = "$v";

        String Join(const std::vector<String>& t_Items)
        {
            String Text;
            for (const String& Item : t_Items)
            {
                Text += (Text.empty() ? "" : ", ") + Item;
            }
            return Text;
        }

        /** A number for a message: as short as it can be, and the same on every machine. */
        String NumberText(const float t_Value)
        {
            char Buffer[32];
            const std::to_chars_result End = std::to_chars(Buffer, Buffer + sizeof(Buffer), t_Value);
            return String(Buffer, End.ptr);
        }

        /** Name and id are not components to an edit: the name has its own key, and nothing changes an id. */
        bool IsEntityLabel(const TypeDesc& t_Type)
        {
            return t_Type.Hash == TypeHashOf<NameComponent> || t_Type.Hash == TypeHashOf<EntityGuid>;
        }

        bool IsEditable(const TypeDesc& t_Type)
        {
            return !t_Type.IsSingleton() && !t_Type.Transient && !IsEntityLabel(t_Type) && !t_Type.CustomLoad;
        }

        /** The fields that an edit can set, for messages. */
        String EditableFields(const TypeDesc& t_Type)
        {
            std::vector<String> Names;
            for (const FieldDesc& Field : t_Type.Fields)
            {
                if (!Field.ReadOnly && !Field.Transient)
                {
                    Names.push_back(Field.Name);
                }
            }
            return Names.empty() ? String("none") : Join(Names);
        }

        /** The components that one edit gives to one entity, checked and ready to load. */
        struct CheckedComponent
        {
            const TypeDesc* Type = nullptr;
            Json Data;
        };

        /** Checks an edit before anything changes. Each Check function returns an empty string if the value is valid.
         */
        class EditChecker
        {
        public:
            EditChecker(const EntityStorage& t_Storage, const TypeRegistry& t_Types)
                : m_Storage(t_Storage), m_Types(t_Types)
            {
            }

            /**
             * Check the "components" of an edit.
             *
             * @param t_Target      The entity to change, or Null for a new one
             * @param t_OutParent   Set when the edit has a Parent: the new parent, or Null to detach
             */
            String CheckComponents(const Json& t_Components,
                                   const Entity t_Target,
                                   std::vector<CheckedComponent>& t_Out,
                                   std::optional<Entity>& t_OutParent)
            {
                if (!t_Components.IsObject())
                {
                    return "\"components\" must be an object, for example {\"Transform\":{\"position\":[0,1,0]}}";
                }
                for (const String& Key : t_Components.Keys())
                {
                    const TypeDesc* Type = m_Types.Find(Key);
                    if (Type == nullptr)
                    {
                        return "there is no component type '" + Key + "'. The types are: " + EditableTypes();
                    }
                    const Json Data = t_Components.Get(Key);
                    if (!Data.IsObject())
                    {
                        return Type->Name + " must be an object with its fields, for example {}";
                    }
                    if (Type->Hash == TypeHashOf<Parent>)
                    {
                        if (const String Error = CheckParent(Data, t_Target, t_OutParent); !Error.empty())
                        {
                            return Error;
                        }
                        continue;
                    }
                    if (!IsEditable(*Type))
                    {
                        return Type->Name + " cannot be edited: the engine makes it. The types are: " + EditableTypes();
                    }
                    if (!t_Target.IsNull() && !Type->Has(m_Storage, t_Target))
                    {
                        return "entity " + EntityToText(t_Target) + " has no " + Type->Name +
                               ". It has: " + ComponentNames(t_Target);
                    }
                    CheckedComponent Checked{Type, Json::Object()};
                    for (const String& Field : Data.Keys())
                    {
                        if (const String Error = CheckField(*Type, Field, Data, Checked.Data); !Error.empty())
                        {
                            return Error;
                        }
                    }
                    // Without it LoadObject takes the fields for a save of version 1, and upgrades them
                    Checked.Data.SetInt64(VersionKey, Type->Version);
                    t_Out.push_back(std::move(Checked));
                }
                return {};
            }

            /** The entities that the Entity fields of the checked components name. */
            const std::unordered_map<uint64, Entity>& References() const { return m_References; }

        private:
            String EditableTypes() const
            {
                std::vector<String> Names;
                for (const TypeDesc& Type : m_Types.All())
                {
                    if (IsEditable(Type))
                    {
                        Names.push_back(Type.Name);
                    }
                }
                std::sort(Names.begin(), Names.end());
                return Join(Names);
            }

            String ComponentNames(const Entity t_Entity) const
            {
                std::vector<String> Names;
                for (const TypeDesc* Type : ComponentsOf(m_Storage, m_Types, t_Entity))
                {
                    Names.push_back(Type->Name);
                }
                return Names.empty() ? String("no components") : Join(Names);
            }

            /** An Entity field: a handle, a name, or null. */
            String
            CheckEntity(const Json& t_Data, const StringView t_Key, const String& t_Label, Entity& t_OutEntity) const
            {
                t_OutEntity = Entity::Null;
                if (t_Data.Get(t_Key).IsNull())
                {
                    return {};
                }
                if (!t_Data.IsString(t_Key))
                {
                    return t_Label + " must be an entity (\"index:generation\" or a name) or null, not " +
                           t_Data.Get(t_Key).Dump(-1);
                }
                String Error;
                t_OutEntity = FindEntity(m_Storage, t_Data.GetString(t_Key), Error);
                return Error.empty() ? String() : t_Label + ": " + Error;
            }

            String CheckParent(const Json& t_Data, const Entity t_Target, std::optional<Entity>& t_OutParent) const
            {
                if (t_Data.Size() != 1 || !t_Data.Contains("value"))
                {
                    return "Parent has one field, \"value\": an entity, or null to detach";
                }
                Entity Value;
                if (const String Error = CheckEntity(t_Data, "value", "Parent.value", Value); !Error.empty())
                {
                    return Error;
                }
                if (!t_Target.IsNull() && !Value.IsNull() && HierarchyUtil::IsAncestorOf(m_Storage, t_Target, Value))
                {
                    return "Parent.value: entity " + EntityToText(Value) + " is " + EntityToText(t_Target) +
                           " or one of its children, so it cannot be its parent";
                }
                t_OutParent = Value;
                return {};
            }

            /** Check one field of t_Data, and copy it to t_Out. */
            String CheckField(const TypeDesc& t_Type, const String& t_Key, const Json& t_Data, Json& t_Out)
            {
                if (t_Key == "$enabled" && t_Type.SetEnabled != nullptr)
                {
                    if (!t_Data.Get(t_Key).IsBool())
                    {
                        return t_Type.Name + ".$enabled must be true or false";
                    }
                    t_Out.Set(t_Key, t_Data.GetBool(t_Key));
                    return {};
                }
                const FieldDesc* Field = t_Type.FindField(t_Key);
                if (Field == nullptr)
                {
                    return t_Type.Name + " has no field '" + t_Key + "'. The fields are: " + EditableFields(t_Type);
                }
                const String Label = t_Type.Name + "." + Field->Name;
                if (Field->ReadOnly || Field->Transient)
                {
                    return Label + " is read-only. The fields that can be set are: " + EditableFields(t_Type);
                }
                if (Field->Kind == FieldKind::Entity)
                {
                    Entity Value;
                    if (const String Error = CheckEntity(t_Data, t_Key, Label, Value); !Error.empty())
                    {
                        return Error;
                    }
                    // LoadObject finds an entity by its id. An entity can have none, so the edit gives its own numbers
                    uint64 Id = 0;
                    if (!Value.IsNull())
                    {
                        Id = m_References.size() + 1;
                        m_References.emplace(Id, Value);
                    }
                    t_Out.SetUInt64(Field->Name, Id);
                    return {};
                }
                if (const String Expected = CheckValue(*Field, t_Key, t_Data); !Expected.empty())
                {
                    return Label + " must be " + Expected + ", not " + t_Data.Get(t_Key).Dump(-1);
                }
                t_Out.Set(Field->Name, t_Data.Get(t_Key));
                return {};
            }

            /** What the field takes, if the value is not that. Empty if the value is valid. */
            static String CheckValue(const FieldDesc& t_Field, const StringView t_Key, const Json& t_Data)
            {
                switch (t_Field.Kind)
                {
                case FieldKind::Bool:
                    return t_Data.Get(t_Key).IsBool() ? "" : "true or false";
                case FieldKind::Int32:
                    return CheckInteger<int32>(t_Field, t_Key, t_Data);
                case FieldKind::UInt32:
                    return CheckInteger<uint32>(t_Field, t_Key, t_Data);
                case FieldKind::Int64:
                    return CheckInteger<int64>(t_Field, t_Key, t_Data);
                case FieldKind::UInt64:
                    return CheckInteger<uint64>(t_Field, t_Key, t_Data);
                case FieldKind::Float:
                    return CheckNumber(t_Field, t_Key, t_Data, std::numeric_limits<float>::max());
                case FieldKind::Double:
                    return CheckNumber(t_Field, t_Key, t_Data, std::numeric_limits<double>::max());
                case FieldKind::String:
                case FieldKind::Name:
                    return t_Data.IsString(t_Key) ? "" : "text";
                case FieldKind::Vec2:
                    return CheckNumbers(t_Field, t_Key, t_Data, 2, "[x, y]");
                case FieldKind::Vec3:
                    return CheckNumbers(t_Field, t_Key, t_Data, 3, "[x, y, z]");
                case FieldKind::Vec4:
                    return CheckNumbers(t_Field, t_Key, t_Data, 4, "[x, y, z, w]");
                case FieldKind::Quat:
                    return CheckRotation(t_Field, t_Key, t_Data);
                case FieldKind::Enum:
                    return CheckEnum(t_Field, t_Key, t_Data);
                case FieldKind::Custom:
                    return t_Field.CustomLoad != nullptr ? "" : "left out: this field cannot be loaded";
                case FieldKind::Entity:
                    break;
                }
                return "left out: this field cannot be edited";
            }

            static String RangeText(const FieldDesc& t_Field)
            {
                return " from " + NumberText(t_Field.Min) + " to " + NumberText(t_Field.Max);
            }

            static bool InRange(const FieldDesc& t_Field, const double t_Value)
            {
                return !t_Field.HasRange ||
                       (t_Value >= static_cast<double>(t_Field.Min) && t_Value <= static_cast<double>(t_Field.Max));
            }

            template <typename T>
            static String CheckInteger(const FieldDesc& t_Field, const StringView t_Key, const Json& t_Data)
            {
                using Limits = std::numeric_limits<T>;
                const String Expected =
                    "a whole number" + (t_Field.HasRange ? RangeText(t_Field)
                                                         : " from " + std::to_string(Limits::min()) + " to " +
                                                               std::to_string(Limits::max()));
                // Json gives the default for a value that is not whole or does not fit, so ask with two defaults
                if constexpr (std::is_signed_v<T>)
                {
                    const int64 Value = t_Data.GetInt64(t_Key, 0);
                    const bool bWhole = Value == t_Data.GetInt64(t_Key, 1);
                    return bWhole && Value >= Limits::min() && Value <= Limits::max() &&
                                   InRange(t_Field, static_cast<double>(Value))
                               ? String()
                               : Expected;
                }
                else
                {
                    const uint64 Value = t_Data.GetUInt64(t_Key, 0);
                    const bool bWhole = Value == t_Data.GetUInt64(t_Key, 1);
                    return bWhole && Value <= Limits::max() && InRange(t_Field, static_cast<double>(Value)) ? String()
                                                                                                            : Expected;
                }
            }

            static String
            CheckNumber(const FieldDesc& t_Field, const StringView t_Key, const Json& t_Data, const double t_Largest)
            {
                const double Value = t_Data.GetDouble(t_Key);
                return t_Data.Get(t_Key).IsNumber() && std::abs(Value) <= t_Largest && InRange(t_Field, Value)
                           ? String()
                           : "a number" + (t_Field.HasRange ? RangeText(t_Field) : String());
            }

            static String CheckNumbers(const FieldDesc& t_Field,
                                       const StringView t_Key,
                                       const Json& t_Data,
                                       const size_t t_Count,
                                       const StringView t_Example)
            {
                const String Expected = std::to_string(t_Count) + " numbers " + String(t_Example) +
                                        (t_Field.HasRange ? ", each" + RangeText(t_Field) : String());
                const Json List = t_Data.Get(t_Key);
                std::vector<double> Values;
                if (!List.IsArray() || List.Size() != t_Count || !t_Data.GetNumbers(t_Key, Values))
                {
                    return Expected;
                }
                for (size_t i = 0; i < t_Count; ++i)
                {
                    // GetNumbers also takes true and false
                    if (!List.At(i).IsNumber() || !InRange(t_Field, Values[i]) ||
                        std::abs(Values[i]) > static_cast<double>(std::numeric_limits<float>::max()))
                    {
                        return Expected;
                    }
                }
                return {};
            }

            static String CheckRotation(const FieldDesc& t_Field, const StringView t_Key, const Json& t_Data)
            {
                const StringView Example = "[x, y, z, w]";
                if (const String Expected = CheckNumbers(t_Field, t_Key, t_Data, 4, Example); !Expected.empty())
                {
                    return Expected + " (a quaternion)";
                }
                std::vector<double> Values;
                t_Data.GetNumbers(t_Key, Values);
                double Squares = 0.0;
                for (const double Value : Values)
                {
                    Squares += Value * Value;
                }
                return std::abs(std::sqrt(Squares) - 1.0) <= RotationTolerance
                           ? String()
                           : "a quaternion " + String(Example) + " of length 1 (no rotation is [0, 0, 0, 1])";
            }

            static String CheckEnum(const FieldDesc& t_Field, const StringView t_Key, const Json& t_Data)
            {
                if (t_Field.EnumEntries.empty())
                {
                    return CheckInteger<int32>(t_Field, t_Key, t_Data);
                }
                std::vector<String> Names;
                for (const EnumEntry& Entry : t_Field.EnumEntries)
                {
                    if (t_Data.IsString(t_Key) && t_Data.GetString(t_Key) == Entry.Name)
                    {
                        return {};
                    }
                    Names.push_back(Entry.Name);
                }
                return "one of: " + Join(Names);
            }

            const EntityStorage& m_Storage;
            const TypeRegistry& m_Types;
            std::unordered_map<uint64, Entity> m_References;
        };

        WorldEditResult Failed(String t_Error)
        {
            WorldEditResult Result;
            Result.Error = std::move(t_Error);
            return Result;
        }

        /** The first key of the edit that its op does not have, as an error. */
        String CheckKeys(const Json& t_Edit, const std::vector<String>& t_Allowed)
        {
            for (const String& Key : t_Edit.Keys())
            {
                if (Key != "op" && std::find(t_Allowed.begin(), t_Allowed.end(), Key) == t_Allowed.end())
                {
                    return "a " + t_Edit.GetString("op") + " has no \"" + Key + "\". It has: " + Join(t_Allowed);
                }
            }
            return {};
        }
    } // namespace

    String EntityToText(const Entity t_Entity)
    {
        return std::to_string(t_Entity.Index) + ":" + std::to_string(t_Entity.Generation);
    }

    Entity FindEntity(const EntityStorage& t_Storage, const StringView t_Text, String& t_OutError)
    {
        t_OutError.clear();
        const char* const End = t_Text.data() + t_Text.size();
        Entity Handle;
        const std::from_chars_result Index = std::from_chars(t_Text.data(), End, Handle.Index);
        if (Index.ec == std::errc() && Index.ptr != End && *Index.ptr == ':')
        {
            const std::from_chars_result Generation = std::from_chars(Index.ptr + 1, End, Handle.Generation);
            if (Generation.ec == std::errc() && Generation.ptr == End)
            {
                if (t_Storage.IsValid(Handle))
                {
                    return Handle;
                }
                t_OutError = "there is no entity " + String(t_Text) + " (it was destroyed, or never existed)";
                return Entity::Null;
            }
        }

        std::vector<Entity> Found;
        t_Storage.EachEntity(
            [&](const Entity t_Entity)
            {
                const NameComponent* Named = t_Storage.TryGet<NameComponent>(t_Entity);
                if (Named != nullptr && !t_Text.empty() && Named->Name.ToView() == t_Text)
                {
                    Found.push_back(t_Entity);
                }
            });
        if (Found.size() == 1)
        {
            return Found.front();
        }
        if (Found.empty())
        {
            t_OutError = "there is no entity '" + String(t_Text) + "'. Use a handle such as 12:0, or a name";
            return Entity::Null;
        }
        std::sort(Found.begin(), Found.end());
        std::vector<String> Handles;
        for (size_t i = 0; i < Math::Min<size_t>(Found.size(), 10); ++i)
        {
            Handles.push_back(EntityToText(Found[i]));
        }
        t_OutError = std::to_string(Found.size()) + " entities have the name '" + String(t_Text) +
                     "'. Use a handle: " + Join(Handles) + (Found.size() > Handles.size() ? ", ..." : "");
        return Entity::Null;
    }

    std::vector<const TypeDesc*>
    ComponentsOf(const EntityStorage& t_Storage, const TypeRegistry& t_Types, const Entity t_Entity)
    {
        std::vector<const TypeDesc*> Types;
        for (const TypeDesc& Type : t_Types.All())
        {
            if (!IsEntityLabel(Type) && Type.Has != nullptr && Type.Has(t_Storage, t_Entity))
            {
                Types.push_back(&Type);
            }
        }
        std::sort(Types.begin(), Types.end(), [](const TypeDesc* a, const TypeDesc* b) { return a->Name < b->Name; });
        return Types;
    }

    Json DescribeComponent(const EntityStorage& t_Storage, const TypeDesc& t_Type, const Entity t_Entity)
    {
        Json Out = Json::Object();
        SaveContext Context;
        Context.IncludeTransientFields = true;
        SaveComponent(t_Type, t_Storage, t_Entity, Out, Context);
        Out.Remove(VersionKey);
        const void* Object = t_Type.GetConst != nullptr ? t_Type.GetConst(t_Storage, t_Entity) : nullptr;
        for (const FieldDesc& Field : t_Type.Fields)
        {
            if (Object != nullptr && Field.Kind == FieldKind::Entity)
            {
                const Entity Value = *static_cast<const Entity*>(Field.Address(Object));
                Out.Set(Field.Name, Json());
                if (t_Storage.IsValid(Value))
                {
                    Out.Set(Field.Name, EntityToText(Value));
                }
            }
        }
        return Out;
    }

    WorldEditResult ApplyWorldEdit(EntityStorage& t_Storage, const TypeRegistry& t_Types, const Json& t_Edit)
    {
        const String Op = t_Edit.GetString("op");
        const bool bSpawn = Op == "spawn";
        const bool bSet = Op == "set";
        if (!bSpawn && !bSet && Op != "destroy")
        {
            return Failed("\"op\" must be spawn, set or destroy, not '" + Op + "'");
        }
        std::vector<String> Keys;
        if (bSpawn)
        {
            Keys = {"name", "components"};
        }
        else if (bSet)
        {
            Keys = {"entity", "components"};
        }
        else
        {
            Keys = {"entity"};
        }
        if (const String Error = CheckKeys(t_Edit, Keys); !Error.empty())
        {
            return Failed(Error);
        }

        WorldEditResult Result;
        if (!bSpawn)
        {
            if (!t_Edit.IsString("entity"))
            {
                return Failed("\"entity\" must be a handle such as \"12:0\", or a name");
            }
            String Error;
            Result.Target = FindEntity(t_Storage, t_Edit.GetString("entity"), Error);
            if (!Error.empty())
            {
                return Failed(Error);
            }
            if (!bSet)
            {
                HierarchyUtil::DestroySubtree(t_Storage, Result.Target);
                Result.Ok = true;
                return Result;
            }
        }
        else if (t_Edit.Contains("name") && !t_Edit.IsString("name"))
        {
            return Failed("\"name\" must be text");
        }

        EditChecker Checker(t_Storage, t_Types);
        std::vector<CheckedComponent> Components;
        std::optional<Entity> NewParent;
        if (bSet || t_Edit.Contains("components"))
        {
            const String Error =
                Checker.CheckComponents(t_Edit.Get("components"), Result.Target, Components, NewParent);
            if (!Error.empty())
            {
                return Failed(Error);
            }
        }

        // Everything is valid. From here on nothing fails
        if (bSpawn)
        {
            Result.Target = t_Storage.Create();
            if (const String Label = t_Edit.GetString("name"); !Label.empty())
            {
                t_Storage.Add<NameComponent>(Result.Target).Name = Name(Label);
            }
        }
        const LoadContext Context{&Checker.References(), "World edit"};
        for (const CheckedComponent& Each : Components)
        {
            const std::function<void(void*)> Fill = [&](void* t_Object)
            {
                LoadObject(*Each.Type, t_Object, Each.Data, Context);
            };
            if (bSpawn)
            {
                t_Types.AddWithRequired(t_Storage, Result.Target, *Each.Type, &Fill);
            }
            else if (Each.Type->Get != nullptr)
            {
                // In place, as the editor does: no add hook runs, so nothing else on the entity starts again
                Fill(Each.Type->Get(t_Storage, Result.Target));
            }
            LoadEnabled(*Each.Type, t_Storage, Result.Target, Each.Data, Context);
        }
        if (NewParent && (bSet || !NewParent->IsNull()))
        {
            HierarchyUtil::SetParent(t_Storage, Result.Target, *NewParent);
        }
        for (const CheckedComponent& Each : Components)
        {
            t_Types.NotifyEdited(t_Storage, Result.Target, *Each.Type);
        }
        Result.Ok = true;
        return Result;
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
