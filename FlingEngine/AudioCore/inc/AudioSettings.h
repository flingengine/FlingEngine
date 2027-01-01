#pragma once

#include "AudioCoreAPI.h"
#include "AudioTypes.h"
#include "Strings/String.h"

#include <functional>

namespace Fling
{
    struct LaunchOptions;

    /** The audio settings that a run starts with: the launch flags, then [Audio] in EngineConf.ini, then these. */
    struct AUDIOCORE_API AudioSettings
    {
        AudioBackend Backend = AudioBackend::Auto;

        /** From 0 to 1. RunControls::SetMasterVolume changes it while the game runs. */
        float MasterVolume = 1.0f;
        float MusicVolume = 1.0f;
        float EffectsVolume = 1.0f;
        float UiVolume = 1.0f;

        /** The text of a key in [Audio], or an empty text. */
        using ReadKey = std::function<String(const char* t_Key)>;

        /**
         * @param t_OutError    Receives a message for the first setting that is not valid
         * @return False if a setting is not valid
         */
        static bool
        Resolve(const LaunchOptions& t_Options, const ReadKey& t_Config, AudioSettings& t_Out, String& t_OutError);
    };
} // namespace Fling
