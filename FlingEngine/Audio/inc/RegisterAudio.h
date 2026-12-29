#pragma once

namespace Fling
{
    class ModuleRegistration;

    /**
     * Adds the Audio module's component types (AudioComponents.h) and systems (Audio.SendCues and
     * Audio.PublishSnapshot). Engine::Startup calls it before World::Init.
     */
    void RegisterAudio(ModuleRegistration& t_Modules);
} // namespace Fling
