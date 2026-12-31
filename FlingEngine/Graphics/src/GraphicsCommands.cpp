#include "FirstPersonCamera.h"
#include "FlingMath.h"
#include "RegisterGraphics.h"
#include "Screenshot.h"
#include "VulkanApp.h"

#if WITH_DEV_TOOLS
#include "RemoteCommands.h"

namespace Fling
{
    namespace
    {
        void DescribeCamera(const RemoteReply& t_Reply)
        {
            const FirstPersonCamera* Camera = VulkanApp::Get().GetCamera();
            if (Camera == nullptr)
            {
                t_Reply.Error(RemoteProtocol::NotPossible,
                              "there is no camera: the game runs without a renderer (--null-render)");
                return;
            }
            // The rows of a view matrix are the directions of the camera in the world. It looks along -Z
            const glm::mat4 World = glm::transpose(Camera->GetViewMatrix());
            Json Out = Json::Object();
            Out.Set("position", Camera->GetPosition());
            // Plus 0, so that no direction has a -0 in it
            Out.Set("forward", -glm::vec3(World[2]) + 0.0f);
            Out.Set("right", glm::vec3(World[0]) + 0.0f);
            Out.Set("up", glm::vec3(World[1]) + 0.0f);
            Out.Set("fovDegrees", glm::degrees(Camera->GetFieldOfView()));
            Out.Set("aspectRatio", Camera->GetAspectRatio());
            Out.Set("near", Camera->GetNearPlane());
            Out.Set("far", Camera->GetFarPlane());
            t_Reply.Result(Out);
        }

        void TakeScreenshot(const Json& t_Params, const RemoteReply& t_Reply)
        {
            const String Path = t_Params.GetString("path");
            if (t_Params.Contains("path") && !Path.ends_with(".png"))
            {
                t_Reply.Error(RemoteProtocol::InvalidParams, "\"path\" must end with .png, not '" + Path + "'");
                return;
            }
            // The frame loop answers a few frames later. It fails the request if there is no renderer
            Screenshot::Request(Path,
                                [t_Reply](const ScreenshotResult& t_Result)
                                {
                                    if (!t_Result.Ok)
                                    {
                                        t_Reply.Error(RemoteProtocol::NotPossible, t_Result.Error);
                                        return;
                                    }
                                    Json Out = Json::Object();
                                    Out.Set("path", t_Result.Path);
                                    Out.SetUInt64("width", t_Result.Width);
                                    Out.SetUInt64("height", t_Result.Height);
                                    t_Reply.Result(Out);
                                });
        }
    } // namespace

    void RegisterGraphicsCommands(RemoteCommands& t_Commands)
    {
        t_Commands.Add({.Name = "camera",
                        .Description = "Where the camera is, where it looks, and its field of view",
                        .Params = {},
                        .Run = [](const Json&, const RemoteReply& t_Reply)
                        {
                            DescribeCamera(t_Reply);
                        }});

        t_Commands.Add({.Name = "screenshot",
                        .Description = "Save the next frame as a PNG file",
                        .Params = {{.Name = "path",
                                    .Kind = RemoteParamKind::Path,
                                    .Description = "the .png file (default: a new one in Saved/Screenshots)"}},
                        .Run = [](const Json& t_Params, const RemoteReply& t_Reply)
                        {
                            TakeScreenshot(t_Params, t_Reply);
                        }});
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
