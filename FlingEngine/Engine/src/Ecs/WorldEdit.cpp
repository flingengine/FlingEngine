#include "Components/EntityGuid.h"
#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "Ecs/EntitySearch.h"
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
#include <unordered_set>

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

        /**
         * The generation of an entity that a batch will make: Index is its place among them. A storage starts
         * at generation 0 and never gets here.
         */
        constexpr uint32 NewEntityGeneration = std::numeric_limits<uint32>::max();

        bool IsNewEntity(const Entity t_Entity)
        {
            return !t_Entity.IsNull() && t_Entity.Generation == NewEntityGeneration;
        }

        enum class EditOp : uint8
        {
            Spawn,
            Set,
            Add,
            Remove,
            Rename,
            Duplicate,
            Destroy,
        };

        struct EditOpInfo
        {
            EditOp Op;
            const char* Name;
            std::vector<String> Keys;
        };

        /** Every op but "batch", with the keys that it takes. */
        const std::vector<EditOpInfo>& EditOps()
        {
            static const std::vector<EditOpInfo> s_Ops = {
                {EditOp::Spawn, "spawn", {"name", "components"}},
                {EditOp::Set, "set", {"entity", "components"}},
                {EditOp::Add, "add", {"entity", "components"}},
                {EditOp::Remove, "remove", {"entity", "component"}},
                {EditOp::Rename, "rename", {"entity", "name"}},
                {EditOp::Duplicate, "duplicate", {"entity", "offset", "count"}},
                {EditOp::Destroy, "destroy", {"entity"}},
            };
            return s_Ops;
        }

        /** The components that one edit gives to one entity, checked and ready to load. */
        struct CheckedComponent
        {
            const TypeDesc* Type = nullptr;
            Json Data;
        };

        /** One edit that passed every check. An entity in it can be one that the batch makes (IsNewEntity). */
        struct CheckedEdit
        {
            EditOp Op = EditOp::Set;
            Entity Target = Entity::Null;
            String Label;
            std::vector<CheckedComponent> Components;

            /** Set when the edit has a Parent: the new parent, or Null to detach. */
            std::optional<Entity> NewParent;

            /** Remove only. */
            const TypeDesc* Removed = nullptr;

            /** The entities that the Entity fields of Components name. */
            std::unordered_map<uint64, Entity> References;

            /** Duplicate only. */
            glm::vec3 Offset{0.0f};
            uint64 Count = 1;
        };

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

        /** A name is its hash, so this compares numbers. FromHash does not add the text to the name table. */
        uint64 CountNamed(const EntityStorage& t_Storage, const StringView t_Name)
        {
            return FindEntities(t_Storage, {.Named = Name::FromHash(HashText(t_Name)), .Limit = 1}).Total;
        }

        /** The entity and everything below it, each parent before its children. */
        std::vector<Entity> SubtreeOf(const EntityStorage& t_Storage, const Entity t_Root)
        {
            std::vector<Entity> Found{t_Root};
            for (size_t i = 0; i < Found.size(); ++i)
            {
                if (const Children* Below = t_Storage.TryGet<Children>(Found[i]))
                {
                    Found.insert(Found.end(), Below->Value.begin(), Below->Value.end());
                }
            }
            return Found;
        }

        /**
         * Checks edits before anything changes. Each Check function returns an empty string if the value is valid.
         * For a batch it remembers what the edits before this one will do, as far as a later one can depend on it.
         */
        class EditChecker
        {
        public:
            EditChecker(const EntityStorage& t_Storage, const TypeRegistry& t_Types)
                : m_Storage(t_Storage), m_Types(t_Types)
            {
            }

            /** Check one edit that is not a batch. */
            String Check(const Json& t_Edit, CheckedEdit& t_Out)
            {
                const String OpName = t_Edit.GetString("op");
                const auto Info = std::find_if(EditOps().begin(),
                                               EditOps().end(),
                                               [&](const EditOpInfo& t_Each) { return OpName == t_Each.Name; });
                if (Info == EditOps().end())
                {
                    std::vector<String> Names;
                    for (const EditOpInfo& Each : EditOps())
                    {
                        Names.push_back(Each.Name);
                    }
                    return "\"op\" must be one of: " + Join(Names) + ", not '" + OpName + "'";
                }
                t_Out.Op = Info->Op;
                if (const String Error = CheckKeys(t_Edit, Info->Keys); !Error.empty())
                {
                    return Error;
                }
                if (t_Out.Op != EditOp::Spawn)
                {
                    if (const String Error = CheckTarget(t_Edit, t_Out); !Error.empty())
                    {
                        return Error;
                    }
                }
                switch (t_Out.Op)
                {
                case EditOp::Spawn:
                {
                    if (t_Edit.Contains("name") && !t_Edit.IsString("name"))
                    {
                        return "\"name\" must be text";
                    }
                    t_Out.Label = t_Edit.GetString("name");
                    const String Error =
                        t_Edit.Contains("components") ? CheckComponents(t_Edit.Get("components"), t_Out) : String();
                    if (Error.empty())
                    {
                        const Entity Made{m_NewEntities++, NewEntityGeneration};
                        m_NewNames[t_Out.Label].push_back(Made);
                        m_NewParents[Made] = t_Out.NewParent.value_or(Entity::Null);
                    }
                    return Error;
                }
                case EditOp::Set:
                case EditOp::Add:
                {
                    const String Error = CheckComponents(t_Edit.Get("components"), t_Out);
                    if (Error.empty() && t_Out.NewParent)
                    {
                        m_NewParents[t_Out.Target] = *t_Out.NewParent;
                    }
                    if (t_Out.Op == EditOp::Add)
                    {
                        m_Rebuilt.insert(t_Out.Target);
                    }
                    return Error;
                }
                case EditOp::Remove:
                    return CheckRemove(t_Edit, t_Out);
                case EditOp::Rename:
                    t_Out.Label = t_Edit.GetString("name");
                    return t_Out.Label.empty() ? "\"name\" must be text, and not empty" : "";
                case EditOp::Duplicate:
                    return CheckDuplicate(t_Edit, t_Out);
                case EditOp::Destroy:
                    m_Destroyed.insert(t_Out.Target);
                    return {};
                }
                return {};
            }

        private:
            /** The entity that an edit changes. */
            String CheckTarget(const Json& t_Edit, CheckedEdit& t_Out)
            {
                if (!t_Edit.IsString("entity"))
                {
                    return "\"entity\" must be a handle such as \"12:0\", or a name";
                }
                String Error;
                t_Out.Target = Resolve(t_Edit.GetString("entity"), Error);
                if (!Error.empty())
                {
                    return Error;
                }
                if (IsNewEntity(t_Out.Target))
                {
                    return "this batch makes '" + t_Edit.GetString("entity") +
                           "'. Put all of its components in its spawn";
                }
                if (t_Out.Op != EditOp::Destroy && m_Rebuilt.contains(t_Out.Target))
                {
                    return "an edit before it in this batch adds or removes a component of entity " +
                           EntityToText(t_Out.Target) + ". Change it in the next batch";
                }
                return {};
            }

            String CheckRemove(const Json& t_Edit, CheckedEdit& t_Out)
            {
                const String Name = t_Edit.GetString("component");
                const TypeDesc* Type = m_Types.Find(Name);
                if (Type == nullptr || Type->Has == nullptr || !Type->Has(m_Storage, t_Out.Target))
                {
                    return "entity " + EntityToText(t_Out.Target) + " has no component '" + Name +
                           "'. It has: " + ComponentNames(t_Out.Target);
                }
                if (Type->Hash == TypeHashOf<Parent>)
                {
                    t_Out.NewParent = Entity::Null;
                    m_NewParents[t_Out.Target] = Entity::Null;
                    return {};
                }
                if (!IsEditable(*Type))
                {
                    return Type->Name + " cannot be removed: the engine makes it";
                }
                if (const TypeDesc* Needs = m_Types.RequiredBy(m_Storage, t_Out.Target, *Type))
                {
                    return Needs->Name + " needs " + Type->Name + ". Remove " + Needs->Name + " first";
                }
                t_Out.Removed = Type;
                m_Rebuilt.insert(t_Out.Target);
                return {};
            }

            String CheckDuplicate(const Json& t_Edit, CheckedEdit& t_Out) const
            {
                t_Out.Count = t_Edit.GetUInt64("count", t_Edit.Contains("count") ? 0 : 1);
                const size_t Size = SubtreeOf(m_Storage, t_Out.Target).size();
                if (t_Out.Count == 0 || t_Out.Count > MaxEditEntities / Size)
                {
                    return "\"count\" must be a whole number from 1 to " + std::to_string(MaxEditEntities / Size) +
                           ": one edit makes at most " + std::to_string(MaxEditEntities) +
                           " entities, and the children count too";
                }
                if (t_Edit.Contains("offset"))
                {
                    std::vector<double> Values;
                    if (!t_Edit.Get("offset").IsArray() || !t_Edit.GetNumbers("offset", Values) || Values.size() != 3 ||
                        std::any_of(Values.begin(),
                                    Values.end(),
                                    [](const double t_Value) { return !(std::abs(t_Value) <= 1e9); }))
                    {
                        return "\"offset\" must be 3 numbers [x, y, z], not " + t_Edit.Get("offset").DumpShort();
                    }
                    t_Out.Offset = glm::vec3(Values[0], Values[1], Values[2]);
                }
                return {};
            }

            /** FindEntity, which also knows the names of the entities that the batch makes and what it destroys. */
            Entity Resolve(const StringView t_Text, String& t_OutError) const
            {
                Entity Result = FindEntity(m_Storage, t_Text, t_OutError);
                const auto Made = m_NewNames.find(String(t_Text));
                if (Made != m_NewNames.end() && !t_Text.empty())
                {
                    if (Made->second.size() > 1 || CountNamed(m_Storage, t_Text) > 0)
                    {
                        t_OutError = "more than one entity has the name '" + String(t_Text) +
                                     "' with the ones that this batch makes";
                        return Entity::Null;
                    }
                    t_OutError.clear();
                    Result = Made->second.front();
                }
                // Destroyed with one of its parents, as they are at this place in the batch
                Entity Each = Result;
                for (size_t Depth = 0; !m_Destroyed.empty() && Depth < MaxDepth && !Each.IsNull(); ++Depth)
                {
                    if (m_Destroyed.contains(Each))
                    {
                        t_OutError = "an edit before it in this batch destroys '" + String(t_Text) + "'";
                        return Entity::Null;
                    }
                    Each = ParentOf(Each);
                }
                return Result;
            }

            Entity ParentOf(const Entity t_Entity) const
            {
                const auto Changed = m_NewParents.find(t_Entity);
                return Changed != m_NewParents.end() ? Changed->second : HierarchyUtil::GetParent(m_Storage, t_Entity);
            }

            bool IsAncestorOf(const Entity t_Ancestor, Entity t_Entity) const
            {
                for (size_t Depth = 0; Depth < MaxDepth && !t_Entity.IsNull(); ++Depth)
                {
                    if (t_Entity == t_Ancestor)
                    {
                        return true;
                    }
                    t_Entity = ParentOf(t_Entity);
                }
                return false;
            }

            /** Check the "components" of a spawn, a set or an add. */
            String CheckComponents(const Json& t_Components, CheckedEdit& t_Out)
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
                        if (const String Error = CheckParent(Data, t_Out); !Error.empty())
                        {
                            return Error;
                        }
                        continue;
                    }
                    if (!IsEditable(*Type))
                    {
                        return Type->Name + " cannot be edited: the engine makes it. The types are: " + EditableTypes();
                    }
                    if (t_Out.Op == EditOp::Set && !Type->Has(m_Storage, t_Out.Target))
                    {
                        return "entity " + EntityToText(t_Out.Target) + " has no " + Type->Name +
                               ". It has: " + ComponentNames(t_Out.Target);
                    }
                    if (t_Out.Op == EditOp::Add && Type->Has(m_Storage, t_Out.Target))
                    {
                        return "entity " + EntityToText(t_Out.Target) + " already has " + Type->Name +
                               ". Use set to change it";
                    }
                    CheckedComponent Checked{Type, Json::Object()};
                    for (const String& Field : Data.Keys())
                    {
                        if (const String Error = CheckField(*Type, Field, Data, Checked.Data, t_Out.References);
                            !Error.empty())
                        {
                            return Error;
                        }
                    }
                    // Without it LoadObject takes the fields for a save of version 1, and upgrades them
                    Checked.Data.SetInt64(VersionKey, Type->Version);
                    t_Out.Components.push_back(std::move(Checked));
                }
                return {};
            }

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
            CheckEntity(const Json& t_Data, const StringView t_Key, const StringView t_Label, Entity& t_OutEntity) const
            {
                t_OutEntity = Entity::Null;
                if (t_Data.Get(t_Key).IsNull())
                {
                    return {};
                }
                if (!t_Data.IsString(t_Key))
                {
                    return String(t_Label) + " must be an entity (\"index:generation\" or a name) or null, not " +
                           t_Data.Get(t_Key).DumpShort();
                }
                String Error;
                t_OutEntity = Resolve(t_Data.GetString(t_Key), Error);
                return Error.empty() ? String() : String(t_Label) + ": " + Error;
            }

            String CheckParent(const Json& t_Data, CheckedEdit& t_Out) const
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
                if (!t_Out.Target.IsNull() && !Value.IsNull() && IsAncestorOf(t_Out.Target, Value))
                {
                    return "Parent.value: entity " + t_Data.GetString("value") + " is " + EntityToText(t_Out.Target) +
                           " or one of its children, so it cannot be its parent";
                }
                t_Out.NewParent = Value;
                return {};
            }

            /** Check one field of t_Data, and copy it to t_Out. */
            String CheckField(const TypeDesc& t_Type,
                              const StringView t_Key,
                              const Json& t_Data,
                              Json& t_Out,
                              std::unordered_map<uint64, Entity>& t_References) const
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
                    return t_Type.Name + " has no field '" + String(t_Key) +
                           "'. The fields are: " + EditableFields(t_Type);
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
                        Id = t_References.size() + 1;
                        t_References.emplace(Id, Value);
                    }
                    t_Out.SetUInt64(Field->Name, Id);
                    return {};
                }
                if (const String Expected = CheckValue(*Field, t_Key, t_Data); !Expected.empty())
                {
                    return Label + " must be " + Expected + ", not " + t_Data.Get(t_Key).DumpShort();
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

            /** Stops a walk to the root in bad data, as HierarchyUtil does. */
            static constexpr size_t MaxDepth = 4096;

            /** What the edits before this one in the batch do. */
            uint32 m_NewEntities = 0;
            std::unordered_map<String, std::vector<Entity>> m_NewNames;
            std::unordered_map<Entity, Entity> m_NewParents;
            std::unordered_set<Entity> m_Destroyed;
            /** Entities that got or lost a component: what they have now is not in the storage yet. */
            std::unordered_set<Entity> m_Rebuilt;
        };

        WorldEditResult Failed(String t_Error)
        {
            WorldEditResult Result;
            Result.Error = std::move(t_Error);
            return Result;
        }

        void SetName(EntityStorage& t_Storage, const Entity t_Entity, const StringView t_Label)
        {
            t_Storage.GetOrAdd<NameComponent>(t_Entity).Name = Name(t_Label);
        }

        /** Makes one edit that passed every check. Nothing in here fails. */
        class EditMaker
        {
        public:
            EditMaker(EntityStorage& t_Storage, const TypeRegistry& t_Types, WorldEditResult& t_Result)
                : m_Storage(t_Storage), m_Types(t_Types), m_Result(t_Result)
            {
            }

            void Make(CheckedEdit& t_Edit)
            {
                switch (t_Edit.Op)
                {
                case EditOp::Spawn:
                    t_Edit.Target = m_Storage.Create();
                    m_Made.push_back(t_Edit.Target);
                    if (!t_Edit.Label.empty())
                    {
                        SetName(m_Storage, t_Edit.Target, t_Edit.Label);
                    }
                    LoadComponents(t_Edit);
                    break;
                case EditOp::Set:
                case EditOp::Add:
                    LoadComponents(t_Edit);
                    break;
                case EditOp::Remove:
                    if (t_Edit.Removed != nullptr)
                    {
                        t_Edit.Removed->Remove(m_Storage, t_Edit.Target);
                        m_Types.NotifyEdited(m_Storage, t_Edit.Target, *t_Edit.Removed);
                    }
                    else
                    {
                        HierarchyUtil::Detach(m_Storage, t_Edit.Target);
                    }
                    break;
                case EditOp::Rename:
                    SetName(m_Storage, t_Edit.Target, t_Edit.Label);
                    break;
                case EditOp::Duplicate:
                    Duplicate(t_Edit);
                    return;
                case EditOp::Destroy:
                    HierarchyUtil::DestroySubtree(m_Storage, t_Edit.Target);
                    break;
                }
                m_Result.Targets.push_back(t_Edit.Target);
            }

        private:
            /** The entity itself, or the one that the batch made for it. */
            Entity Real(const Entity t_Entity) const
            {
                return IsNewEntity(t_Entity) ? m_Made[t_Entity.Index] : t_Entity;
            }

            void LoadComponents(CheckedEdit& t_Edit)
            {
                for (auto& [Id, Each] : t_Edit.References)
                {
                    Each = Real(Each);
                }
                const LoadContext Context{&t_Edit.References, "World edit"};
                for (const CheckedComponent& Each : t_Edit.Components)
                {
                    const std::function<void(void*)> Fill = [&](void* t_Object)
                    {
                        LoadObject(*Each.Type, t_Object, Each.Data, Context);
                    };
                    if (t_Edit.Op != EditOp::Set)
                    {
                        m_Types.AddWithRequired(m_Storage, t_Edit.Target, *Each.Type, &Fill);
                    }
                    else if (Each.Type->Get != nullptr)
                    {
                        // In place, as the editor does: no add hook runs, so nothing else on the entity starts again
                        Fill(Each.Type->Get(m_Storage, t_Edit.Target));
                    }
                    LoadEnabled(*Each.Type, m_Storage, t_Edit.Target, Each.Data, Context);
                }
                if (t_Edit.NewParent && (t_Edit.Op != EditOp::Spawn || !t_Edit.NewParent->IsNull()))
                {
                    HierarchyUtil::SetParent(m_Storage, t_Edit.Target, Real(*t_Edit.NewParent));
                }
                for (const CheckedComponent& Each : t_Edit.Components)
                {
                    m_Types.NotifyEdited(m_Storage, t_Edit.Target, *Each.Type);
                }
            }

            /** The next "<base>_<number>" that no entity has. */
            String NextName(const StringView t_Base, uint64& t_Number) const
            {
                for (;;)
                {
                    const String Text = String(t_Base) + "_" + std::to_string(++t_Number);
                    if (CountNamed(m_Storage, Text) == 0)
                    {
                        return Text;
                    }
                }
            }

            void Duplicate(const CheckedEdit& t_Edit)
            {
                // Everything as text first: to make an entity moves the components of the others in memory
                struct Source
                {
                    Entity From;
                    std::vector<CheckedComponent> Components;
                };
                std::vector<Source> Sources;
                std::unordered_map<uint64, Entity> References;
                for (const Entity From : SubtreeOf(m_Storage, t_Edit.Target))
                {
                    Source& Each = Sources.emplace_back(Source{From, {}});
                    for (const TypeDesc& Type : m_Types.All())
                    {
                        // What a level saves. Parent and Children come from the new links
                        if (Type.IsSaved() && !Type.IsSingleton() && !IsEntityLabel(Type) &&
                            Type.Hash != TypeHashOf<Parent> && Type.Has(m_Storage, From))
                        {
                            Each.Components.push_back({&Type, SaveWithReferences(Type, From, References)});
                        }
                    }
                }

                const NameComponent* Named = m_Storage.TryGet<NameComponent>(t_Edit.Target);
                const String Base = Named != nullptr ? String(Named->Name.ToView()) : String();
                uint64 Number = 0;
                for (uint64 Copy = 1; Copy <= t_Edit.Count; ++Copy)
                {
                    std::unordered_map<Entity, Entity> Copies;
                    for (const Source& Each : Sources)
                    {
                        Copies.emplace(Each.From, m_Storage.Create());
                    }
                    // A reference to an entity that is copied too is to the copy
                    std::unordered_map<uint64, Entity> CopyReferences = References;
                    for (auto& [Id, Each] : CopyReferences)
                    {
                        const auto Found = Copies.find(Each);
                        Each = Found != Copies.end() ? Found->second : Each;
                    }
                    const LoadContext Context{&CopyReferences, "World edit"};
                    for (const Source& Each : Sources)
                    {
                        const Entity To = Copies.at(Each.From);
                        const bool bRoot = Each.From == t_Edit.Target;
                        if (const NameComponent* Label = m_Storage.TryGet<NameComponent>(Each.From);
                            Label != nullptr && !Label->Name.IsNone())
                        {
                            const String Text = bRoot ? NextName(Base, Number) : String(Label->Name.ToView());
                            SetName(m_Storage, To, Text);
                        }
                        for (const CheckedComponent& Part : Each.Components)
                        {
                            const std::function<void(void*)> Fill = [&](void* t_Object)
                            {
                                LoadObject(*Part.Type, t_Object, Part.Data, Context);
                                if (bRoot && Part.Type->Hash == TypeHashOf<Transform>)
                                {
                                    static_cast<Transform*>(t_Object)->Position +=
                                        t_Edit.Offset * static_cast<float>(Copy);
                                }
                            };
                            m_Types.AddWithRequired(m_Storage, To, *Part.Type, &Fill);
                            LoadEnabled(*Part.Type, m_Storage, To, Part.Data, Context);
                        }
                        const Entity Above = HierarchyUtil::GetParent(m_Storage, Each.From);
                        if (!Above.IsNull())
                        {
                            HierarchyUtil::SetParent(m_Storage, To, bRoot ? Above : Copies.at(Above));
                        }
                    }
                    m_Result.Targets.push_back(Copies.at(t_Edit.Target));
                }
            }

            /** The component as a level saves it, with a number of t_References for each entity that it names. */
            Json SaveWithReferences(const TypeDesc& t_Type,
                                    const Entity t_Entity,
                                    std::unordered_map<uint64, Entity>& t_References) const
            {
                Json Data = Json::Object();
                SaveComponent(t_Type, m_Storage, t_Entity, Data, SaveContext{});
                const void* Object = t_Type.GetConst != nullptr ? t_Type.GetConst(m_Storage, t_Entity) : nullptr;
                for (const FieldDesc& Field : t_Type.Fields)
                {
                    if (Object == nullptr || Field.Kind != FieldKind::Entity || Field.Transient || t_Type.CustomSave)
                    {
                        continue;
                    }
                    const Entity Value = *static_cast<const Entity*>(Field.Address(Object));
                    const uint64 Id = m_Storage.IsValid(Value) ? t_References.size() + 1 : 0;
                    if (Id != 0)
                    {
                        t_References.emplace(Id, Value);
                    }
                    Data.SetUInt64(Field.Name, Id);
                }
                return Data;
            }

            EntityStorage& m_Storage;
            const TypeRegistry& m_Types;
            WorldEditResult& m_Result;

            /** The entities that the spawns of the batch made, in order. */
            std::vector<Entity> m_Made;
        };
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

        // A name is its hash, so this compares numbers. FromHash does not add the text to the name table
        constexpr uint64 MaxHandlesInError = 10;
        EntitySearchResult Found;
        if (!t_Text.empty())
        {
            Found = FindEntities(t_Storage, {.Named = Name::FromHash(HashText(t_Text)), .Limit = MaxHandlesInError});
        }
        if (Found.Total == 1)
        {
            return Found.Entities.front();
        }
        if (Found.Total == 0)
        {
            t_OutError = "there is no entity '" + String(t_Text) + "'. Use a handle such as 12:0, or a name";
            return Entity::Null;
        }
        std::vector<String> Handles;
        for (const Entity Each : Found.Entities)
        {
            Handles.push_back(EntityToText(Each));
        }
        t_OutError = std::to_string(Found.Total) + " entities have the name '" + String(t_Text) +
                     "'. Use a handle: " + Join(Handles) + (Found.Total > Handles.size() ? ", ..." : "");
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
        EditChecker Checker(t_Storage, t_Types);
        std::vector<CheckedEdit> Edits;
        if (t_Edit.GetString("op") == "batch")
        {
            if (const String Error = CheckKeys(t_Edit, {"edits"}); !Error.empty())
            {
                return Failed(Error);
            }
            const Json List = t_Edit.Get("edits");
            if (!List.IsArray() || List.Size() == 0 || List.Size() > MaxEditEntities)
            {
                return Failed("\"edits\" must be a list of 1 to " + std::to_string(MaxEditEntities) + " edits");
            }
            for (size_t i = 0; i < List.Size(); ++i)
            {
                const Json Each = List.At(i);
                // Its size is not known before the edits in front of it are made
                const String Error = Each.IsObject() && Each.GetString("op") == "duplicate"
                                         ? String("a batch cannot duplicate")
                                         : Checker.Check(Each, Edits.emplace_back());
                if (!Error.empty())
                {
                    return Failed("edit " + std::to_string(i + 1) + " of the batch: " + Error);
                }
            }
        }
        else if (const String Error = Checker.Check(t_Edit, Edits.emplace_back()); !Error.empty())
        {
            return Failed(Error);
        }

        // Everything is valid. From here on nothing fails
        WorldEditResult Result;
        EditMaker Maker(t_Storage, t_Types, Result);
        for (CheckedEdit& Each : Edits)
        {
            Maker.Make(Each);
        }
        Result.Target = Result.Targets.front();
        Result.Ok = true;
        return Result;
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
