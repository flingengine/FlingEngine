#include "AudioDevTool.h"
#include "DevTools/DevTools.h"
#include "RunControls.h"

#include <utility>

#if WITH_DEV_TOOLS
namespace Fling
{
    AudioDevTool::AudioDevTool(GetControls t_GetControls) : m_GetControls(std::move(t_GetControls))
    {
    }

    void AudioDevTool::Register(DevTools& t_Tools)
    {
        t_Tools.Commands().Add(
            {.Name = "volume",
             .Description = "Set the master volume, or only say what it is",
             .Params = {{.Name = "master", .Kind = DevParamKind::Any, .Description = "from 0 (silent) to 1"}},
             .Run = [this](const Json& t_Params, const DevReply& t_Reply)
             {
                 RunControls* const Controls = m_GetControls();
                 if (Controls == nullptr)
                 {
                     t_Reply.Error(DevError::NotPossible, "the game did not start yet");
                     return;
                 }
                 if (t_Params.Contains("master"))
                 {
                     // A value that is no number becomes the default, which is not valid
                     const double Volume = t_Params.GetDouble("master", -1.0);
                     if (!(Volume >= 0.0 && Volume <= 1.0))
                     {
                         t_Reply.Error(DevError::InvalidParams,
                                       "\"master\" must be a number from 0 to 1, not " +
                                           t_Params.Get("master").DumpShort());
                         return;
                     }
                     Controls->SetMasterVolume(static_cast<float>(Volume));
                 }
                 Json Out = Json::Object();
                 Out.Set("master", Controls->MasterVolume());
                 t_Reply.Result(std::move(Out));
             }});
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
