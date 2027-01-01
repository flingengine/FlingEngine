#pragma once

#include "AudioSnapshot.h"
#include "AudioTypes.h"
#include "FlingMath.h"
#include "MathUtils.h"

#include <cmath>

/**
 * How loud a sound in the world is in each output channel. Pure functions, with +, -, *, / and the square root only,
 * so they give the same bits on every platform.
 */
namespace Fling::SpatialMath
{
    /** What the place of a sound in the world does to it. The fields are the ones of AudioEmitter. */
    struct Settings
    {
        /** 0: a plain 2D sound. 1: a sound in the world. Between: a mix of the two. */
        float SpatialBlend = 1.0f;

        /** Inside this distance the sound has its full volume. */
        float MinDistance = 1.0f;

        /** At this distance, and past it, the sound is silent. */
        float MaxDistance = 50.0f;
    };

    /** 1 up to t_Min, exactly 0 from t_Max on, and a smooth curve between. */
    inline float Falloff(const float t_Distance, const float t_Min, const float t_Max)
    {
        if (t_Distance <= t_Min)
        {
            return 1.0f;
        }
        if (t_Distance >= t_Max)
        {
            return 0.0f;
        }
        const float Near = 1.0f - (t_Distance - t_Min) / (t_Max - t_Min);
        return Near * Near;
    }

    /** True when no part of the sound can be heard at t_Distance: it is past MaxDistance, and has no 2D part. */
    inline bool IsOutOfRange(const Settings& t_Settings, const float t_Distance)
    {
        return t_Settings.SpatialBlend >= 1.0f &&
               Falloff(t_Distance, t_Settings.MinDistance, t_Settings.MaxDistance) <= 0.0f;
    }

    /**
     * The gains of a sound at t_Position, for a listener. The 3D part mixes the clip to mono and pans it with equal
     * power, so a sound in front is 3 dB lower in each channel than a sound that is only on one side.
     */
    inline StereoGains
    Gains(const Settings& t_Settings, const ListenerPose& t_Listener, const glm::vec3& t_Position, const float t_Volume)
    {
        const float Blend = Math::Clamp(t_Settings.SpatialBlend, 0.0f, 1.0f);
        const float Flat = (1.0f - Blend) * t_Volume;
        StereoGains Out{.LeftToLeft = Flat, .LeftToRight = 0.0f, .RightToLeft = 0.0f, .RightToRight = Flat};
        if (Blend <= 0.0f)
        {
            return Out;
        }

        const glm::vec3 Offset = t_Position - t_Listener.Position;
        const float Distance = std::sqrt(glm::dot(Offset, Offset));

        // -1 at the left ear, 1 at the right ear. Close to the listener it goes to 0, so a sound does not jump from
        // one ear to the other when the listener walks through it
        float Side = 0.0f;
        if (Distance > 0.0f)
        {
            const glm::vec3 Right = t_Listener.Rotation * glm::vec3(1.0f, 0.0f, 0.0f);
            Side = Math::Clamp(glm::dot(Right, Offset) / Distance, -1.0f, 1.0f);
            if (Distance < t_Settings.MinDistance)
            {
                Side *= Distance / t_Settings.MinDistance;
            }
        }

        // Each source channel gives half of the mono mix
        const float Mono = 0.5f * Blend * t_Volume * Falloff(Distance, t_Settings.MinDistance, t_Settings.MaxDistance);
        const float Left = Mono * std::sqrt(0.5f * (1.0f - Side));
        const float Right = Mono * std::sqrt(0.5f * (1.0f + Side));
        Out.LeftToLeft += Left;
        Out.RightToLeft += Left;
        Out.LeftToRight += Right;
        Out.RightToRight += Right;
        return Out;
    }
} // namespace Fling::SpatialMath
