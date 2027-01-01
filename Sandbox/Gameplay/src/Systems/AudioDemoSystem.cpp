#include "Systems/AudioDemoSystem.h"

namespace Sandbox
{
    void AudioDemoSystem::FixedUpdate(Context& ctx) const
    {
        const Fling::InputState& input = ctx.Singleton<const Fling::InputState>();
        const bool ping = input.WasPressed(Fling::Keys::C);
        const bool menu = input.WasPressed(Fling::Keys::P);
        if (!ping && !menu)
        {
            return;
        }

        for (auto [entity, transform, demo] : ctx.Query<const Fling::Transform, AudioDemo>())
        {
            if (ping)
            {
                ctx.Queue<Fling::AudioCues>().Push(
                    Fling::AudioCue{.Clip = "Audio/DemoPing.wav", .Position = transform.Position, .MinDistance = 2.0f});
            }
            if (menu)
            {
                demo.MenuOpen = !demo.MenuOpen;
                ctx.Singleton<Fling::AudioPause>().Effects = demo.MenuOpen;
                ctx.Singleton<Fling::MusicOverlay>().Clip = demo.MenuOpen ? "Audio/DemoMenu.mp3" : "";
                ctx.Queue<Fling::AudioCues>().Push(
                    Fling::AudioCue{.Clip = "Audio/DemoClick.wav", .Bus = Fling::AudioBus::Ui});
            }
        }
    }
} // namespace Sandbox
