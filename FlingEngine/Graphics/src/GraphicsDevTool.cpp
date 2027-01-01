#include "DevTools/DevTools.h"
#include "FirstPersonCamera.h"
#include "FlingMath.h"
#include "GraphicsDevTool.h"
#include "Screenshot.h"
#include "VulkanApp.h"

#include <algorithm>
#include <cmath>
#include <vector>

#if WITH_DEV_TOOLS
namespace Fling
{
    namespace
    {
        /** Three numbers of a parameter. Returns the error, or an empty text. */
        String ReadPoint(const Json& t_Params, const StringView t_Name, glm::vec3& t_Out)
        {
            std::vector<double> Values;
            if (!t_Params.GetNumbers(t_Name, Values) || Values.size() != 3 ||
                std::any_of(
                    Values.begin(), Values.end(), [](const double t_Value) { return !(std::abs(t_Value) <= 1e9); }))
            {
                return "\"" + String(t_Name) + "\" must be 3 numbers x,y,z, not " + t_Params.Get(t_Name).DumpShort();
            }
            t_Out = glm::vec3(Values[0], Values[1], Values[2]);
            return {};
        }

        void MoveOrDescribeCamera(const Json& t_Params, const DevReply& t_Reply)
        {
            FirstPersonCamera* Camera = VulkanApp::Get().GetCamera();
            if (Camera == nullptr)
            {
                t_Reply.Error(DevError::NotPossible,
                              "there is no camera: the game runs without a renderer (--null-render)");
                return;
            }
            glm::vec3 Position = Camera->GetPosition();
            glm::vec3 Target{0.0f};
            String Error = t_Params.Contains("position") ? ReadPoint(t_Params, "position", Position) : String();
            if (Error.empty() && t_Params.Contains("look-at"))
            {
                Error = ReadPoint(t_Params, "look-at", Target);
                if (Error.empty() && Target == Position)
                {
                    Error = "the camera cannot look at the place where it is";
                }
            }
            if (!Error.empty())
            {
                t_Reply.Error(DevError::InvalidParams, Error);
                return;
            }
            if (t_Params.Contains("look-at") && VulkanApp::Get().DoesGameTurnCamera())
            {
                t_Reply.Error(DevError::NotPossible,
                              "the game turns the camera now, so \"look-at\" would be gone in the next frame. "
                              "screenshot --position --look-at works");
                return;
            }
            Camera->SetPosition(Position);
            if (t_Params.Contains("look-at"))
            {
                Camera->LookAt(Target);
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

        void TakeScreenshot(const Json& t_Params, const DevReply& t_Reply)
        {
            const String Path = t_Params.GetString("path");
            if (t_Params.Contains("path") && !Path.ends_with(".png"))
            {
                t_Reply.Error(DevError::InvalidParams, "\"path\" must end with .png, not '" + Path + "'");
                return;
            }
            ScreenshotOptions Options;
            Options.HideUi = t_Params.GetBool("no-ui");
            Options.HasView = t_Params.Contains("position");
            if (Options.HasView != t_Params.Contains("look-at"))
            {
                t_Reply.Error(DevError::InvalidParams, "a view needs \"position\" and \"look-at\"");
                return;
            }
            if (Options.HasView)
            {
                String Error = ReadPoint(t_Params, "position", Options.ViewPosition);
                if (Error.empty())
                {
                    Error = ReadPoint(t_Params, "look-at", Options.ViewTarget);
                }
                if (Error.empty() && Options.ViewPosition == Options.ViewTarget)
                {
                    Error = "a view cannot look at the place where it is";
                }
                if (!Error.empty())
                {
                    t_Reply.Error(DevError::InvalidParams, Error);
                    return;
                }
            }
            // The frame loop answers a few frames later. It fails the request if there is no renderer
            Screenshot::Request(
                Path,
                [t_Reply](const ScreenshotResult& t_Result)
                {
                    if (!t_Result.Ok)
                    {
                        t_Reply.Error(DevError::NotPossible, t_Result.Error);
                        return;
                    }
                    Json Out = Json::Object();
                    Out.Set("path", t_Result.Path);
                    Out.SetUInt64("width", t_Result.Width);
                    Out.SetUInt64("height", t_Result.Height);
                    t_Reply.Result(Out);
                },
                Options);
        }
    } // namespace

    void GraphicsDevTool::Register(DevTools& t_Tools)
    {
        DevCommands& Commands = t_Tools.Commands();
        Commands.Add({.Name = "camera",
                      .Description = "Move the camera, or only say where it is, where it looks, and its field of view",
                      .Params = {{.Name = "position", .Kind = DevParamKind::Numbers, .Description = "x,y,z"},
                                 {.Name = "look-at",
                                  .Kind = DevParamKind::Numbers,
                                  .Description = "a point x,y,z in the world to look at"}},
                      .Run = [](const Json& t_Params, const DevReply& t_Reply)
                      {
                          MoveOrDescribeCamera(t_Params, t_Reply);
                      }});

        Commands.Add({.Name = "screenshot",
                      .Description = "Save a frame as a PNG file",
                      .Params = {{.Name = "path",
                                  .Kind = DevParamKind::Path,
                                  .Description = "the .png file (default: a new one in Saved/Screenshots)"},
                                 {.Name = "no-ui",
                                  .Kind = DevParamKind::Flag,
                                  .Description = "without the editor and other panels"},
                                 {.Name = "position",
                                  .Kind = DevParamKind::Numbers,
                                  .Description = "draw it from x,y,z. The camera of the user stays where it is"},
                                 {.Name = "look-at",
                                  .Kind = DevParamKind::Numbers,
                                  .Description = "with --position: the point x,y,z to look at"}},
                      .Run = [](const Json& t_Params, const DevReply& t_Reply)
                      {
                          TakeScreenshot(t_Params, t_Reply);
                      }});
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
