#include "DevTools/DevTools.h"
#include "Ecs/EntitySearch.h"
#include "Ecs/TypeRegistry.h"
#include "FlingMath.h"
#include "SandboxDevTool.h"

#if WITH_DEV_TOOLS
namespace Sandbox
{
    using namespace Fling;

    void SandboxDevTool::Register(DevTools& t_Tools)
    {
        t_Tools.Commands().Add(
            {.Name = "look",
             .Description = "Turn the mouse look camera of the Sandbox",
             .Params = {{.Name = "angles",
                         .Kind = DevParamKind::Numbers,
                         .Required = true,
                         .Description = "yaw,pitch in degrees"}},
             .Run = [&t_Tools](const Json& t_Params, const DevReply& t_Reply)
             {
                 const Json Angles = t_Params.Get("angles");
                 if (Angles.Size() != 2)
                 {
                     t_Reply.Error(DevError::InvalidParams, "\"angles\" must be two numbers: yaw,pitch in degrees");
                     return;
                 }
                 const glm::vec2 Degrees = t_Params.GetVec2("angles");

                 // First find the camera, between two ticks. Then change it with an edit, so that a recording has it
                 t_Tools.RequestRead(
                     [&t_Tools, Degrees, t_Reply](const WorldView& t_View)
                     {
                         const EntitySearchResult Found =
                             FindEntities(t_View.Storage, {.With = {t_View.Types.Find("LookCamera")}, .Limit = 1});
                         if (Found.Entities.empty())
                         {
                             t_Reply.Error(DevError::NotPossible, "there is no look camera: start play first");
                             return;
                         }
                         Json View = Json::Object();
                         View.Set("yaw", glm::radians(Degrees.x));
                         View.Set("pitch", glm::radians(Degrees.y));
                         Json Components = Json::Object();
                         Components.Set("LookCamera", View);
                         Json Edit = Json::Object();
                         Edit.Set("op", "set");
                         Edit.Set("entity", EntityToText(Found.Entities.front()));
                         Edit.Set("components", Components);
                         t_Tools.RequestEdit(Edit,
                                             [t_Reply](const WorldEditResult& t_Result)
                                             {
                                                 if (!t_Result.Ok)
                                                 {
                                                     t_Reply.Error(DevError::NotPossible, t_Result.Error);
                                                     return;
                                                 }
                                                 Json Out = Json::Object();
                                                 Out.SetUInt64("tick", t_Result.Tick);
                                                 t_Reply.Result(Out);
                                             });
                     });
             }});
    }
} // namespace Sandbox
#endif // WITH_DEV_TOOLS
