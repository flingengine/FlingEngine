#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "DevTools/DevTools.h"
#include "Ecs/EntitySearch.h"
#include "Ecs/TypeRegistry.h"
#include "Ecs/WorldEdit.h"
#include "ExecMode.h"
#include "MathUtils.h"
#include "TransformUtil.h"
#include "WorldDevTool.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#if WITH_DEV_TOOLS
namespace Fling
{
    namespace
    {
        /** How many entities the list has when the request does not say. A big level would fill an agent's context. */
        constexpr uint64 DefaultLimit = 100;

        /** The most that one request can list. The ticks wait while a list is made, so a client asks for pages. */
        constexpr uint64 MaxLimit = 200;

        const DevParam EntityParam{.Name = "entity",
                                   .Kind = DevParamKind::Text,
                                   .Required = true,
                                   .Description = "a handle such as 12:0 (from \"entities\"), or a name"};

        const DevParam OnlyParam{.Name = "only",
                                 .Description = "every field of these components, and no others: a comma list"};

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

        void AnswerWithTick(const WorldView& t_View, Json t_Result, const DevReply& t_Reply)
        {
            t_Result.SetUInt64("tick", t_View.Tick);
            t_Reply.Result(std::move(t_Result));
        }

        /** A comma list of component types. Returns the error, or an empty text. */
        String ParseTypes(const WorldView& t_View, const StringView t_List, std::vector<const TypeDesc*>& t_OutTypes)
        {
            for (size_t Start = 0; Start < t_List.size();)
            {
                const size_t Comma = Math::Min(t_List.find(',', Start), t_List.size());
                const String Name(t_List.substr(Start, Comma - Start));
                const TypeDesc* Type = t_View.Types.Find(Name);
                if (Type == nullptr || Type->Has == nullptr)
                {
                    return "there is no component type '" + Name + "'. Call \"types\" for the list";
                }
                t_OutTypes.push_back(Type);
                Start = Comma + 1;
            }
            return {};
        }

        /** The fields of the components in t_Types that the entity has. */
        Json DescribeComponents(const EntityStorage& t_Storage,
                                const std::vector<const TypeDesc*>& t_Types,
                                const Entity t_Entity)
        {
            Json Out = Json::Object();
            for (const TypeDesc* Type : t_Types)
            {
                if (Type->Has(t_Storage, t_Entity))
                {
                    Out.Set(Type->Name, DescribeComponent(t_Storage, *Type, t_Entity));
                }
            }
            return Out;
        }

        void ListEntities(const WorldView& t_View, const Json& t_Params, const DevReply& t_Reply)
        {
            EntitySearch Search;
            Search.NamePart = t_Params.GetString("name");
            Search.Skip = t_Params.GetUInt64("skip", 0);
            Search.Limit = t_Params.GetUInt64("limit", DefaultLimit);
            std::vector<const TypeDesc*> Only;
            String Error = ParseTypes(t_View, t_Params.GetString("with"), Search.With);
            if (Error.empty())
            {
                Error = ParseTypes(t_View, t_Params.GetString("only"), Only);
            }
            if (Error.empty() && Search.Limit > MaxLimit)
            {
                Error = "\"limit\" must be from 0 to " + std::to_string(MaxLimit) +
                        ". Use \"skip\" for the next ones, or \"name\" and \"with\" to find fewer";
            }
            if (!Error.empty())
            {
                t_Reply.Error(DevError::InvalidParams, Error);
                return;
            }

            const EntitySearchResult Found = FindEntities(t_View.Storage, Search);
            const TypeDesc* TransformType = t_View.Types.Find<Transform>();
            Json List = Json::Array();
            for (const Entity Each : Found.Entities)
            {
                Json Item = DescribeEntity(t_View.Storage, Each);
                if (!Only.empty())
                {
                    Item.Set("components", DescribeComponents(t_View.Storage, Only, Each));
                    List.PushBack(std::move(Item));
                    continue;
                }
                Json Names = Json::Array();
                for (const TypeDesc* Type : ComponentsOf(t_View.Storage, t_View.Types, Each))
                {
                    Names.PushBack(Json::Text(Type->Name));
                }
                Item.Set("components", std::move(Names));
                if (TransformType != nullptr && TransformType->Has(t_View.Storage, Each))
                {
                    Item.Set("transform", DescribeComponent(t_View.Storage, *TransformType, Each));
                }
                List.PushBack(std::move(Item));
            }
            Json Out = Json::Object();
            Out.SetUInt64("total", Found.Total);
            Out.Set("entities", std::move(List));
            AnswerWithTick(t_View, std::move(Out), t_Reply);
        }

        void GetEntity(const WorldView& t_View, const Json& t_Params, const DevReply& t_Reply)
        {
            std::vector<const TypeDesc*> Types;
            String Error = ParseTypes(t_View, t_Params.GetString("only"), Types);
            Entity Target = Entity::Null;
            if (Error.empty())
            {
                Target = FindEntity(t_View.Storage, t_Params.GetString("entity"), Error);
            }
            if (!Error.empty())
            {
                t_Reply.Error(DevError::InvalidParams, Error);
                return;
            }
            if (Types.empty())
            {
                Types = ComponentsOf(t_View.Storage, t_View.Types, Target);
            }
            Json Out = DescribeEntity(t_View.Storage, Target);
            Out.Set("components", DescribeComponents(t_View.Storage, Types, Target));
            AnswerWithTick(t_View, std::move(Out), t_Reply);
        }

        /** Send an edit to the world, and answer when a tick has made it. */
        void Edit(DevTools& t_Tools, const Json& t_Edit, const DevReply& t_Reply)
        {
            const String Op = t_Edit.GetString("op");
            const bool bHasList = Op == "batch" || Op == "duplicate";
            t_Tools.RequestEdit(t_Edit,
                                [t_Reply, bHasList](const WorldEditResult& t_Result)
                                {
                                    if (!t_Result.Ok)
                                    {
                                        // Tick 0: no tick looked at it, because the game cannot take edits now
                                        t_Reply.Error(t_Result.Tick == 0 ? DevError::NotPossible
                                                                         : DevError::InvalidParams,
                                                      t_Result.Error);
                                        return;
                                    }
                                    Json Out = Json::Object();
                                    if (bHasList)
                                    {
                                        Json List = Json::Array();
                                        for (const Entity Each : t_Result.Targets)
                                        {
                                            List.PushBack(Json::Text(EntityToText(Each)));
                                        }
                                        Out.Set("entities", std::move(List));
                                    }
                                    else
                                    {
                                        Out.Set("entity", EntityToText(t_Result.Target));
                                    }
                                    Out.SetUInt64("tick", t_Result.Tick);
                                    t_Reply.Result(std::move(Out));
                                });
        }

        /** Copy the parameters with these names that the request has. */
        void CopyParams(const Json& t_Params, const std::vector<StringView>& t_Names, Json& t_Out)
        {
            for (const StringView Key : t_Names)
            {
                if (t_Params.Contains(Key))
                {
                    t_Out.Set(Key, t_Params.Get(Key));
                }
            }
        }

        /** Set the fields of a Transform that the request has parameters for. Returns the error, or an empty text. */
        String ReadTransform(const Json& t_Params, Json& t_Transform)
        {
            CopyParams(t_Params, {"position", "rotation", "scale"}, t_Transform);
            if (!t_Params.Contains("euler"))
            {
                return {};
            }
            std::vector<double> Degrees;
            if (!t_Params.GetNumbers("euler", Degrees) || Degrees.size() != 3)
            {
                return "\"euler\" must be 3 numbers of degrees: pitch (X), yaw (Y), roll (Z), not " +
                       t_Params.Get("euler").DumpShort();
            }
            if (t_Params.Contains("rotation"))
            {
                return "give \"euler\" or \"rotation\", not both";
            }
            for (double& Each : Degrees)
            {
                if (!(std::abs(Each) <= 1e6))
                {
                    return "an angle in \"euler\" is too big";
                }
            }
            const glm::quat Rotation = TransformUtil::FromEulerDegrees(glm::vec3(Degrees[0], Degrees[1], Degrees[2]));
            t_Transform.Set("rotation", glm::vec4(Rotation.x, Rotation.y, Rotation.z, Rotation.w));
            return {};
        }

        /**
         * Makes the edit (Ecs/WorldEdit.h) of a command from its parameters. t_OutEdit has its "op" already.
         * Returns the error, or an empty text.
         */
        using MakeEditFn = String (*)(const Json& t_Params, Json& t_OutEdit);

        String MakeSpawn(const Json& t_Params, Json& t_OutEdit)
        {
            CopyParams(t_Params, {"name"}, t_OutEdit);
            Json Components = t_Params.Contains("components") ? t_Params.Get("components") : Json::Object();
            Json Place = Components.Contains("Transform") ? Components.Get("Transform") : Json::Object();
            Json Given = Json::Object();
            if (const String Error = ReadTransform(t_Params, Given); !Error.empty())
            {
                return Error;
            }
            if (Given.Size() > 0)
            {
                CopyParams(Given, {"position", "rotation", "scale"}, Place);
                Components.Set("Transform", Place);
            }
            t_OutEdit.Set("components", Components);
            return {};
        }

        String MakeMove(const Json& t_Params, Json& t_OutEdit)
        {
            Json Place = Json::Object();
            if (const String Error = ReadTransform(t_Params, Place); !Error.empty())
            {
                return Error;
            }
            if (Place.Size() == 0)
            {
                return "move needs a position, a rotation, an euler or a scale";
            }
            Json Components = Json::Object();
            Components.Set("Transform", Place);
            t_OutEdit.Set("op", "set");
            t_OutEdit.Set("components", Components);
            return {};
        }

        String MakeSet(const Json& t_Params, Json& t_OutEdit)
        {
            const bool bOneField = t_Params.Contains("field") && t_Params.Contains("value");
            if (bOneField == t_Params.Contains("components") ||
                t_Params.Contains("field") != t_Params.Contains("value"))
            {
                return "set needs \"field\" and \"value\", or \"components\" for more than one field";
            }
            Json Components = t_Params.Get("components");
            if (bOneField)
            {
                const String Path = t_Params.GetString("field");
                const size_t Dot = Path.find('.');
                if (Dot == String::npos)
                {
                    return "\"field\" must be <component>.<field>, for example Transform.position, not '" + Path + "'";
                }
                Json Fields = Json::Object();
                Fields.Set(Path.substr(Dot + 1), t_Params.Get("value"));
                Components = Json::Object();
                Components.Set(Path.substr(0, Dot), Fields);
            }
            t_OutEdit.Set("components", Components);
            return {};
        }

        /** For a command whose parameters are the keys of the edit. */
        String MakeSame(const Json& t_Params, Json& t_OutEdit)
        {
            CopyParams(t_Params, {"name", "component", "components", "offset", "count"}, t_OutEdit);
            return {};
        }

        struct EditCommand
        {
            const char* Name;
            const char* Description;
            std::vector<DevParam> Params;
            MakeEditFn Make;
        };

        /** The commands that make one edit. A line of a batch takes the same names and parameters. */
        const std::vector<EditCommand>& EditCommands()
        {
            const DevParam Position{.Name = "position", .Kind = DevParamKind::Numbers, .Description = "x,y,z"};
            const DevParam Euler{.Name = "euler",
                                 .Kind = DevParamKind::Numbers,
                                 .Description =
                                     "the rotation in degrees, as in the editor: pitch (X), yaw (Y), roll (Z)"};
            const DevParam Rotation{
                .Name = "rotation", .Kind = DevParamKind::Numbers, .Description = "a quaternion x,y,z,w of length 1"};
            const DevParam Scale{.Name = "scale", .Kind = DevParamKind::Numbers, .Description = "x,y,z"};
            static const std::vector<EditCommand> s_Commands = {
                {"spawn",
                 "Make an entity. Components that the given ones need are added too",
                 {{.Name = "name", .Description = "the name of the entity"},
                  Position,
                  {.Name = "components",
                   .Kind = DevParamKind::Object,
                   .Description = "for example {\"MeshRenderer\":{\"mesh\":\"Models/sphere.obj\"}}"},
                  Euler,
                  Rotation,
                  Scale},
                 &MakeSpawn},
                {"move",
                 "Change the Transform of an entity (relative to its parent, if it has one)",
                 {EntityParam, Position, Euler, Rotation, Scale},
                 &MakeMove},
                {"set",
                 "Set one field of a component, or several with --components",
                 {EntityParam,
                  {.Name = "field", .Description = "<component>.<field>, for example RigidBody.mass"},
                  {.Name = "value", .Kind = DevParamKind::Any, .Description = "the new value"},
                  {.Name = "components",
                   .Kind = DevParamKind::Object,
                   .Description = "for example {\"RigidBody\":{\"mass\":2,\"friction\":1}}"}},
                 &MakeSet},
                {"add",
                 "Add components to an entity, and the ones that they need",
                 {EntityParam,
                  {.Name = "components",
                   .Kind = DevParamKind::Object,
                   .Required = true,
                   .Description = "for example {\"RigidBody\":{\"mass\":2}}"}},
                 &MakeSame},
                {"remove",
                 "Remove a component from an entity",
                 {EntityParam, {.Name = "component", .Required = true, .Description = "for example RigidBody"}},
                 &MakeSame},
                {"rename",
                 "Give an entity another name",
                 {EntityParam, {.Name = "name", .Required = true, .Description = "the new name"}},
                 &MakeSame},
                {"duplicate",
                 "Copy an entity and its children. Copy n is moved by n times the offset, and is named <name>_<number>",
                 {EntityParam,
                  {.Name = "offset", .Kind = DevParamKind::Numbers, .Description = "x,y,z from one copy to the next"},
                  {.Name = "count", .Kind = DevParamKind::Count, .Description = "how many copies (1)"}},
                 &MakeSame},
                {"destroy", "Destroy an entity and its children", {EntityParam}, &MakeSame},
            };
            return s_Commands;
        }

        /** The edit for a command, or the error. */
        String MakeEdit(const EditCommand& t_Command, const Json& t_Params, Json& t_OutEdit)
        {
            t_OutEdit = Json::Object();
            t_OutEdit.Set("op", t_Command.Name);
            CopyParams(t_Params, {"entity"}, t_OutEdit);
            return t_Command.Make(t_Params, t_OutEdit);
        }

        /** The edit for the lines of a batch, or the error. */
        String MakeBatch(const DevCommands& t_Commands, const Json& t_Lines, Json& t_OutEdit)
        {
            Json Edits = Json::Array();
            for (size_t i = 0; i < t_Lines.Size(); ++i)
            {
                Json Params = t_Lines.At(i);
                const String Op = Params.GetString("op");
                Params.Remove("op");
                const auto Command = std::find_if(EditCommands().begin(),
                                                  EditCommands().end(),
                                                  [&](const EditCommand& t_Each) { return Op == t_Each.Name; });
                Json One;
                DevError Code{};
                String Error;
                if (Command == EditCommands().end())
                {
                    Error = "\"op\" must be a command that makes an edit, such as spawn or set, not '" + Op + "'";
                }
                else if (t_Commands.Check(Op, Params, Code, Error) != nullptr)
                {
                    Error = MakeEdit(*Command, Params, One);
                }
                if (!Error.empty())
                {
                    return "edit " + std::to_string(i + 1) + " of the batch: " + Error;
                }
                Edits.PushBack(std::move(One));
            }
            t_OutEdit = Json::Object();
            t_OutEdit.Set("op", "batch");
            t_OutEdit.Set("edits", std::move(Edits));
            return {};
        }
    } // namespace

    void WorldDevTool::Register(DevTools& t_Tools)
    {
        DevCommands& Commands = t_Tools.Commands();
        Commands.Add({.Name = "status",
                      .Description = "Is the game playing or paused, its tick, its rate and how many entities it has",
                      .Params = {},
                      .Run = [&t_Tools](const Json&, const DevReply& t_Reply)
                      {
                          t_Tools.RequestRead(
                              [t_Reply](const WorldView& t_View)
                              {
                                  Json Result = Json::Object();
                                  Result.Set("exec", StringView(ExecModeName(t_View.Exec)));
                                  Result.SetUInt64("simHz", t_View.SimHz);
                                  Result.Set("playing", t_View.IsPlaying);
                                  Result.Set("paused", t_View.IsPaused);
                                  Result.SetUInt64("entityCount", t_View.Storage.EntityCount());
                                  AnswerWithTick(t_View, Result, t_Reply);
                              });
                      }});

        Commands.Add({.Name = "types",
                      .Description = "The component types: their fields, the kind and the valid range of each",
                      .Params = {{.Name = "type", .Description = "only this component type"}},
                      .Run = [&t_Tools](const Json& t_Params, const DevReply& t_Reply)
                      {
                          const String Only = t_Params.GetString("type");
                          Json List = Json::Array();
                          bool bFound = false;
                          // Nothing changes the types after World::Init
                          for (const TypeDesc& Type : t_Tools.GetTypes().All())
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
                              t_Reply.Error(DevError::InvalidParams,
                                            "there is no component type '" + Only +
                                                "'. Call \"types\" with no parameter for the list");
                              return;
                          }
                          Json Out = Json::Object();
                          Out.Set("types", List);
                          t_Reply.Result(std::move(Out));
                      }});

        Commands.Add(
            {.Name = "entities",
             .Description = "List the entities: handle, name, components and Transform",
             .Params = {{.Name = "name", .Description = "only names that have this text in them"},
                        {.Name = "with", .Description = "only entities with these components, a comma list"},
                        {.Name = "limit",
                         .Kind = DevParamKind::Count,
                         .Description = "at most this many (100, up to 200)"},
                        {.Name = "skip", .Kind = DevParamKind::Count, .Description = "leave out the first ones"},
                        OnlyParam},
             .Run = [&t_Tools](const Json& t_Params, const DevReply& t_Reply)
             {
                 t_Tools.RequestRead([t_Params, t_Reply](const WorldView& t_View)
                                     { ListEntities(t_View, t_Params, t_Reply); });
             }});

        Commands.Add({.Name = "get",
                      .Description = "Every component of one entity, with every field",
                      .Params = {EntityParam, OnlyParam},
                      .Run = [&t_Tools](const Json& t_Params, const DevReply& t_Reply)
                      {
                          t_Tools.RequestRead([t_Params, t_Reply](const WorldView& t_View)
                                              { GetEntity(t_View, t_Params, t_Reply); });
                      }});

        for (const EditCommand& Each : EditCommands())
        {
            Commands.Add({.Name = Each.Name,
                          .Description = Each.Description,
                          .Params = Each.Params,
                          .Run = [&t_Tools, &Each](const Json& t_Params, const DevReply& t_Reply)
                          {
                              Json Request;
                              if (const String Error = MakeEdit(Each, t_Params, Request); !Error.empty())
                              {
                                  t_Reply.Error(DevError::InvalidParams, Error);
                                  return;
                              }
                              Edit(t_Tools, Request, t_Reply);
                          }});
        }

        Commands.Add({.Name = "batch",
                      .Description = "Make many edits in one tick: all of them, or none if one is not valid",
                      .Params = {{.Name = "edits",
                                  .Kind = DevParamKind::Lines,
                                  .Required = true,
                                  .Description = "each is a command that makes an edit, with its parameters: "
                                                 "{\"op\":\"spawn\",\"name\":\"Box\",\"position\":[0,1,0]}"}},
                      .Run = [&t_Tools](const Json& t_Params, const DevReply& t_Reply)
                      {
                          Json Request;
                          if (const String Error = MakeBatch(t_Tools.Commands(), t_Params.Get("edits"), Request);
                              !Error.empty())
                          {
                              t_Reply.Error(DevError::InvalidParams, Error);
                              return;
                          }
                          Edit(t_Tools, Request, t_Reply);
                      }});
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
