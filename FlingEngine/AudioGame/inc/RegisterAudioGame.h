#pragma once

#include "AudioGameAPI.h"

namespace Fling
{
    class ModuleRegistration;

    /**
     * Adds the AudioGame module's component types (AudioComponents.h) and systems (Audio.SendCues and
     * Audio.PublishSnapshot). Engine::Startup calls it before World::Init.
     */
    AUDIOGAME_API void RegisterAudioGame(ModuleRegistration& t_Modules);
} // namespace Fling
