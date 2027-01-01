#include "AudioEngine.h"
#include "AudioSettings.h"
#include "LaunchOptions.h"

namespace Fling
{
    namespace
    {
        /** Read a volume of the config file. A key with no value keeps the default. */
        bool ReadVolume(const AudioSettings::ReadKey& t_Config, const char* t_Key, float& t_Out, String& t_OutError)
        {
            const String Text = t_Config(t_Key);
            if (Text.empty() || ParseVolume(Text, t_Out))
            {
                return true;
            }
            t_OutError =
                "[Audio] " + String(t_Key) + " in EngineConf.ini must be a number from 0 to 1, not '" + Text + "'";
            return false;
        }
    } // namespace

    bool AudioSettings::Resolve(const LaunchOptions& t_Options,
                                const ReadKey& t_Config,
                                AudioSettings& t_Out,
                                String& t_OutError)
    {
        t_Out = AudioSettings{};
        t_OutError.clear();
        if (const String Backend = t_Config("Backend"); !Backend.empty() && !ParseAudioBackend(Backend, t_Out.Backend))
        {
            t_OutError =
                "[Audio] Backend in EngineConf.ini must be auto, wasapi, pulse, alsa or null, not '" + Backend + "'";
            return false;
        }
        if (!ReadVolume(t_Config, "MasterVolume", t_Out.MasterVolume, t_OutError) ||
            !ReadVolume(t_Config, "MusicVolume", t_Out.MusicVolume, t_OutError) ||
            !ReadVolume(t_Config, "EffectsVolume", t_Out.EffectsVolume, t_OutError) ||
            !ReadVolume(t_Config, "UiVolume", t_Out.UiVolume, t_OutError))
        {
            return false;
        }

        if (t_Options.NullAudio)
        {
            t_Out.Backend = AudioBackend::Null;
        }
        t_Out.MasterVolume = t_Options.MasterVolume.value_or(t_Out.MasterVolume);
        return true;
    }
} // namespace Fling
