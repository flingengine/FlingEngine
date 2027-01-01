#include "Systems/SendAudioCuesSystem.h"

#include <utility>

namespace Fling
{
    void SendAudioCuesSystem::OnPlayBegin(Context& ctx) const
    {
        AudioCueLink& link = ctx.Singleton<AudioCueLink>();
        // The ticks of each session start at 1
        link.LastTickSent = 0;
        ++link.Channel->Session;
        link.Channel->Playing = true;
    }

    void SendAudioCuesSystem::FixedUpdate(Context& ctx) const
    {
        AudioCueLink& link = ctx.Singleton<AudioCueLink>();
        const uint64 tick = ctx.Singleton<const SimTime>().Tick;
        auto cues = ctx.Drain<AudioCues>();
        if (tick <= link.LastTickSent)
        {
            return;
        }
        link.LastTickSent = tick;
        for (AudioCue& cue : cues)
        {
            link.Channel->Cues.Push(StampedCue{.Session = link.Channel->Session, .Tick = tick, .Cue = std::move(cue)});
        }
    }

    void SendAudioCuesSystem::OnPlayEnd(Context& ctx) const
    {
        AudioCueChannel& channel = *ctx.Singleton<AudioCueLink>().Channel;
        channel.Playing = false;
        ++channel.Session;

        ctx.Singleton<AudioPause>() = {};
        ctx.Singleton<AudioVolume>() = {};
        ctx.Singleton<MusicOverlay>() = {};
    }
} // namespace Fling
