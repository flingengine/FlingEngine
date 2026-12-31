#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "Ecs/WorldEdit.h"
#include "ExecMode.h"
#include "MathUtils.h"
#include "RemoteCommands.h"
#include "World.h"
#include "WorldCommands.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace Fling
{
    namespace
    {
        /** How many entities the list has when the request does not say. A big level would fill an agent's context. */
        constexpr uint64 DefaultLimit = 100;

        const RemoteParam EntityParam{.Name = "entity",
                                      .Kind = RemoteParamKind::Text,
                                      .Required = true,
                                      .Description = "a handle such as 12:0 (from \"entities\"), or a name"};

        StringView FieldKindName(const FieldKind t_Kind)
        {
            switch (t_Kind)
            {
            case FieldKind::Bool:
                return "bool";
            case FieldKind::Int32:
                return "int32";
            case FieldKind::UInt32:
                return "uint32";
            case FieldKind::Int64:
                return "int64";
            case FieldKind::UInt64:
                return "uint64";
            case FieldKind::Float:
                return "float";
            case FieldKind::Double:
                return "double";
            case FieldKind::String:
            case FieldKind::Name:
                return "text";
            case FieldKind::Vec2:
                return "[x, y]";
            case FieldKind::Vec3:
                return "[x, y, z]";
            case FieldKind::Vec4:
                return "[x, y, z, w]";
            case FieldKind::Quat:
                return "quaternion [x, y, z, w]";
            case FieldKind::Enum:
                return "enum";
            case FieldKind::Entity:
                return "entity";
            case FieldKind::Custom:
                return "custom";
            }
            return "custom";
        }

        Json DescribeField(const FieldDesc& t_Field)
        {
            Json Out = Json::Object();
            Out.Set("name", t_Field.Name);
            Out.Set("kind", FieldKindName(t_Field.Kind));
            if (t_Field.HasRange)
            {
                Out.Set("min", t_Field.Min);
                Out.Set("max", t_Field.Max);
            }
            if (!t_Field.EnumEntries.empty())
            {
                Json Values = Json::Array();
                for (const EnumEntry& Entry : t_Field.EnumEntries)
                {
                    Values.PushBack(Json::Text(Entry.Name));
                }
                Out.Set("values", Values);
            }
            if (!t_Field.Tooltip.empty())
            {
                Out.Set("description", t_Field.Tooltip);
            }
            // Parent.value is read-only to the inspector, and "set" moves the entity in the hierarchy
            if (t_Field.ReadOnly || t_Field.Transient)
            {
                Out.Set("readOnly", true);
            }
            return Out;
        }

        Json DescribeType(const TypeDesc& t_Type)
        {
            Json Out = Json::Object();
            Out.Set("name", t_Type.Name);
            if (!t_Type.Category.empty())
            {
                Out.Set("category", t_Type.Category);
            }
            Json Fields = Json::Array();
            for (const FieldDesc& Field : t_Type.Fields)
            {
                Json Item = DescribeField(Field);
                if (t_Type.Hash == TypeHashOf<Parent>)
                {
                    Item.Remove("readOnly");
                }
                Fields.PushBack(Item);
            }
            Out.Set("fields", Fields);
            return Out;
        }

        /** The handle, the name, and where the entity is: what every answer about an entity starts with. */
        Json DescribeEntity(const EntityStorage& t_Storage, const Entity t_Entity)
        {
            Json Out = Json::Object();
            Out.Set("entity", EntityToText(t_Entity));
            if (const NameComponent* Named = t_Storage.TryGet<NameComponent>(t_Entity))
            {
                Out.Set("name", Named->Name.ToView());
            }
            // The Transform is relative to the parent. This is the place in the world, as of the last tick
            if (const LocalToWorld* World = t_Storage.TryGet<LocalToWorld>(t_Entity))
            {
                Out.Set("worldPosition", glm::vec3(World->Value[3]));
            }
            return Out;
        }

        void AnswerWithTick(const WorldView& t_View, Json t_Result, const RemoteReply& t_Reply)
        {
            t_Result.SetUInt64("tick", t_View.Tick);
            t_Reply.Result(t_Result);
        }

        void ListEntities(const WorldView& t_View, const Json& t_Params, const RemoteReply& t_Reply)
        {
            // "with" is a comma list of component types
            std::vector<const TypeDesc*> With;
            const String WithText = t_Params.GetString("with");
            for (size_t Start = 0; Start < WithText.size();)
            {
                const size_t Comma = Math::Min(WithText.find(',', Start), WithText.size());
                const String Name = WithText.substr(Start, Comma - Start);
                const TypeDesc* Type = t_View.Types.Find(Name);
                if (Type == nullptr || Type->Has == nullptr)
                {
                    t_Reply.Error(RemoteProtocol::InvalidParams,
                                  "there is no component type '" + Name + "'. Call \"types\" for the list");
                    return;
                }
                With.push_back(Type);
                Start = Comma + 1;
            }

            const String NamePart = t_Params.GetString("name");
            std::vector<Entity> Matches;
            t_View.Storage.EachEntity(
                [&](const Entity t_Entity)
                {
                    const NameComponent* Named = t_View.Storage.TryGet<NameComponent>(t_Entity);
                    if (!NamePart.empty() &&
                        (Named == nullptr || Named->Name.ToView().find(NamePart) == StringView::npos))
                    {
                        return;
                    }
                    if (std::all_of(With.begin(),
                                    With.end(),
                                    [&](const TypeDesc* t_Type) { return t_Type->Has(t_View.Storage, t_Entity); }))
                    {
                        Matches.push_back(t_Entity);
                    }
                });
            std::sort(Matches.begin(), Matches.end());

            const TypeDesc* TransformType = t_View.Types.Find<Transform>();
            const uint64 First = Math::Min<uint64>(t_Params.GetUInt64("skip", 0), Matches.size());
            const uint64 Count = Math::Min<uint64>(t_Params.GetUInt64("limit", DefaultLimit), Matches.size() - First);
            Json List = Json::Array();
            for (uint64 i = First; i < First + Count; ++i)
            {
                Json Item = DescribeEntity(t_View.Storage, Matches[i]);
                Json Names = Json::Array();
                for (const TypeDesc* Type : ComponentsOf(t_View.Storage, t_View.Types, Matches[i]))
                {
                    Names.PushBack(Json::Text(Type->Name));
                }
                Item.Set("components", Names);
                if (TransformType != nullptr && TransformType->Has(t_View.Storage, Matches[i]))
                {
                    Item.Set("transform", DescribeComponent(t_View.Storage, *TransformType, Matches[i]));
                }
                List.PushBack(Item);
            }
            Json Out = Json::Object();
            Out.SetUInt64("total", Matches.size());
            Out.Set("entities", List);
            AnswerWithTick(t_View, Out, t_Reply);
        }

        void GetEntity(const WorldView& t_View, const Json& t_Params, const RemoteReply& t_Reply)
        {
            String Error;
            const Entity Target = FindEntity(t_View.Storage, t_Params.GetString("entity"), Error);
            if (!Error.empty())
            {
                t_Reply.Error(RemoteProtocol::InvalidParams, Error);
                return;
            }
            Json Out = DescribeEntity(t_View.Storage, Target);
            Json Components = Json::Object();
            for (const TypeDesc* Type : ComponentsOf(t_View.Storage, t_View.Types, Target))
            {
                Components.Set(Type->Name, DescribeComponent(t_View.Storage, *Type, Target));
            }
            Out.Set("components", Components);
            AnswerWithTick(t_View, Out, t_Reply);
        }

        /** Send an edit to the world, and answer when a tick has made it. */
        void Edit(World& t_World, const Json& t_Edit, const RemoteReply& t_Reply)
        {
            t_World.RequestEdit(t_Edit,
                                [t_Reply](const WorldEditResult& t_Result)
                                {
                                    if (!t_Result.Ok)
                                    {
                                        // Tick 0: no tick looked at it, because the game cannot take edits now
                                        t_Reply.Error(t_Result.Tick == 0 ? RemoteProtocol::NotPossible
                                                                         : RemoteProtocol::InvalidParams,
                                                      t_Result.Error);
                                        return;
                                    }
                                    Json Out = Json::Object();
                                    Out.Set("entity", EntityToText(t_Result.Target));
                                    Out.SetUInt64("tick", t_Result.Tick);
                                    t_Reply.Result(Out);
                                });
        }

        Json MakeEdit(const StringView t_Op, const Json& t_Params)
        {
            Json Out = Json::Object();
            Out.Set("op", t_Op);
            if (t_Params.Contains("entity"))
            {
                Out.Set("entity", t_Params.Get("entity"));
            }
            return Out;
        }

        /** Copy the parameters that the request has to the fields of a Transform with the same names. */
        Json TransformFrom(const Json& t_Params)
        {
            Json Out = Json::Object();
            for (const StringView Key : {"position", "rotation", "scale"})
            {
                if (t_Params.Contains(Key))
                {
                    Out.Set(Key, t_Params.Get(Key));
                }
            }
            return Out;
        }

        void Spawn(World& t_World, const Json& t_Params, const RemoteReply& t_Reply)
        {
            Json Request = MakeEdit("spawn", t_Params);
            if (t_Params.Contains("name"))
            {
                Request.Set("name", t_Params.Get("name"));
            }
            Json Components = t_Params.Contains("components") ? t_Params.Get("components") : Json::Object();
            if (t_Params.Contains("position"))
            {
                Json Place = Components.Contains("Transform") ? Components.Get("Transform") : Json::Object();
                Place.Set("position", t_Params.Get("position"));
                Components.Set("Transform", Place);
            }
            Request.Set("components", Components);
            Edit(t_World, Request, t_Reply);
        }

        void SetFields(World& t_World, const Json& t_Params, const RemoteReply& t_Reply)
        {
            const bool bOneField = t_Params.Contains("field") && t_Params.Contains("value");
            if (bOneField == t_Params.Contains("components") ||
                t_Params.Contains("field") != t_Params.Contains("value"))
            {
                t_Reply.Error(RemoteProtocol::InvalidParams,
                              "set needs \"field\" and \"value\", or \"components\" for more than one field");
                return;
            }
            Json Components = t_Params.Get("components");
            if (bOneField)
            {
                const String Path = t_Params.GetString("field");
                const size_t Dot = Path.find('.');
                if (Dot == String::npos)
                {
                    t_Reply.Error(RemoteProtocol::InvalidParams,
                                  "\"field\" must be <component>.<field>, for example Transform.position, not '" +
                                      Path + "'");
                    return;
                }
                Json Fields = Json::Object();
                Fields.Set(Path.substr(Dot + 1), t_Params.Get("value"));
                Components = Json::Object();
                Components.Set(Path.substr(0, Dot), Fields);
            }
            Json Request = MakeEdit("set", t_Params);
            Request.Set("components", Components);
            Edit(t_World, Request, t_Reply);
        }
    } // namespace

    void RegisterWorldCommands(RemoteCommands& t_Commands, World& t_World)
    {
        t_Commands.Add({.Name = "status",
                        .Description = "Is the game playing or paused, its tick, its rate and how many entities it has",
                        .Params = {},
                        .Run = [&t_World](const Json&, const RemoteReply& t_Reply)
                        {
                            Json Out = Json::Object();
                            Out.Set("exec", StringView(ExecModeName(t_World.GetExecMode())));
                            Out.SetUInt64("simHz", t_World.GetSimHz());
                            t_World.RequestRead(
                                [Out, t_Reply](const WorldView& t_View)
                                {
                                    Json Result = Out;
                                    Result.Set("playing", t_View.IsPlaying);
                                    Result.Set("paused", t_View.IsPaused);
                                    Result.SetUInt64("entityCount", t_View.Storage.EntityCount());
                                    AnswerWithTick(t_View, Result, t_Reply);
                                });
                        }});

        t_Commands.Add({.Name = "types",
                        .Description = "The component types: their fields, the kind and the valid range of each",
                        .Params = {{.Name = "type", .Description = "only this component type"}},
                        .Run = [&t_World](const Json& t_Params, const RemoteReply& t_Reply)
                        {
                            const String Only = t_Params.GetString("type");
                            Json List = Json::Array();
                            bool bFound = false;
                            // World::Init makes the types, and nothing changes them after it
                            for (const TypeDesc& Type : t_World.GetTypes().All())
                            {
                                const bool bCanEdit = !Type.IsSingleton() && !Type.Transient;
                                if (Only.empty() ? bCanEdit : Type.Name == Only)
                                {
                                    List.PushBack(DescribeType(Type));
                                    bFound = true;
                                }
                            }
                            if (!bFound && !Only.empty())
                            {
                                t_Reply.Error(RemoteProtocol::InvalidParams,
                                              "there is no component type '" + Only +
                                                  "'. Call \"types\" with no parameter for the list");
                                return;
                            }
                            Json Out = Json::Object();
                            Out.Set("types", List);
                            t_Reply.Result(Out);
                        }});

        t_Commands.Add(
            {.Name = "entities",
             .Description = "List the entities: handle, name, components and Transform",
             .Params = {{.Name = "name", .Description = "only names that have this text in them"},
                        {.Name = "with", .Description = "only entities with these components, a comma list"},
                        {.Name = "limit", .Kind = RemoteParamKind::Count, .Description = "at most this many (100)"},
                        {.Name = "skip", .Kind = RemoteParamKind::Count, .Description = "leave out the first ones"}},
             .Run = [&t_World](const Json& t_Params, const RemoteReply& t_Reply)
             {
                 t_World.RequestRead([t_Params, t_Reply](const WorldView& t_View)
                                     { ListEntities(t_View, t_Params, t_Reply); });
             }});

        t_Commands.Add({.Name = "get",
                        .Description = "Every component of one entity, with every field",
                        .Params = {EntityParam},
                        .Run = [&t_World](const Json& t_Params, const RemoteReply& t_Reply)
                        {
                            t_World.RequestRead([t_Params, t_Reply](const WorldView& t_View)
                                                { GetEntity(t_View, t_Params, t_Reply); });
                        }});

        t_Commands.Add({.Name = "spawn",
                        .Description = "Make an entity. Components that the given ones need are added too",
                        .Params = {{.Name = "name", .Description = "the name of the entity"},
                                   {.Name = "position", .Kind = RemoteParamKind::Numbers, .Description = "x,y,z"},
                                   {.Name = "components",
                                    .Kind = RemoteParamKind::Object,
                                    .Description = "for example {\"MeshRenderer\":{\"mesh\":\"Models/sphere.obj\"}}"}},
                        .Run = [&t_World](const Json& t_Params, const RemoteReply& t_Reply)
                        {
                            Spawn(t_World, t_Params, t_Reply);
                        }});

        t_Commands.Add({.Name = "move",
                        .Description = "Change the Transform of an entity (relative to its parent, if it has one)",
                        .Params = {EntityParam,
                                   {.Name = "position", .Kind = RemoteParamKind::Numbers, .Description = "x,y,z"},
                                   {.Name = "rotation",
                                    .Kind = RemoteParamKind::Numbers,
                                    .Description = "a quaternion x,y,z,w of length 1"},
                                   {.Name = "scale", .Kind = RemoteParamKind::Numbers, .Description = "x,y,z"}},
                        .Run = [&t_World](const Json& t_Params, const RemoteReply& t_Reply)
                        {
                            const Json Place = TransformFrom(t_Params);
                            if (Place.Size() == 0)
                            {
                                t_Reply.Error(RemoteProtocol::InvalidParams,
                                              "move needs a position, a rotation or a scale");
                                return;
                            }
                            Json Components = Json::Object();
                            Components.Set("Transform", Place);
                            Json Request = MakeEdit("set", t_Params);
                            Request.Set("components", Components);
                            Edit(t_World, Request, t_Reply);
                        }});

        t_Commands.Add({.Name = "set",
                        .Description = "Set one field of a component, or several with --components",
                        .Params = {EntityParam,
                                   {.Name = "field", .Description = "<component>.<field>, for example RigidBody.mass"},
                                   {.Name = "value", .Kind = RemoteParamKind::Any, .Description = "the new value"},
                                   {.Name = "components",
                                    .Kind = RemoteParamKind::Object,
                                    .Description = "for example {\"RigidBody\":{\"mass\":2,\"friction\":1}}"}},
                        .Run = [&t_World](const Json& t_Params, const RemoteReply& t_Reply)
                        {
                            SetFields(t_World, t_Params, t_Reply);
                        }});

        t_Commands.Add({.Name = "destroy",
                        .Description = "Destroy an entity and its children",
                        .Params = {EntityParam},
                        .Run = [&t_World](const Json& t_Params, const RemoteReply& t_Reply)
                        {
                            Edit(t_World, MakeEdit("destroy", t_Params), t_Reply);
                        }});
    }
} // namespace Fling
