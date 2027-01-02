#include "Interpolate.h"
#include "SimMath.h"
#include "Systems/PublishAudioSnapshotSystem.h"
#include "TransformUtil.h"

#include <cmath>

namespace Fling
{
    namespace
    {
        /** The world matrix of an entity at the blend point of the frame. */
        template <typename Ctx>
        glm::mat4 WorldOf(Ctx& ctx, const Entity entity, const Transform& local, const float alpha)
        {
            glm::mat4 world{1.0f};
            if (Interpolate::BlendedWorld(ctx, entity, alpha, world))
            {
                return world;
            }
            if (const LocalToWorld* latest = ctx.template TryGet<const LocalToWorld>(entity))
            {
                return latest->Value;
            }
            // Made after the last tick, so it has no matrix yet
            const Parent* link = ctx.template TryGet<const Parent>(entity);
            return TransformUtil::WorldFromParents(ctx, local, link != nullptr ? link->Value : Entity::Null);
        }

        /** The rotation of a world matrix, without its scale. No rotation when a scale is 0. */
        glm::quat RotationOf(const glm::mat4& world)
        {
            glm::mat3 axes(world);
            for (int i = 0; i < 3; ++i)
            {
                const float length = std::sqrt(glm::dot(axes[i], axes[i]));
                if (!(length > 0.0f))
                {
                    return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                }
                axes[i] /= length;
            }
            return glm::quat_cast(axes);
        }
    } // namespace

    void PublishAudioSnapshotSystem::Update(Context& ctx) const
    {
        AudioSnapshot& snapshot = ctx.Singleton<AudioSnapshot>();
        const RealFrameTime& time = ctx.Singleton<const RealFrameTime>();

        // The items are reused, so their path strings keep their memory and a steady frame does not allocate
        size_t count = 0;
        for (auto [entity, transform, emitter] : ctx.Query<const Transform, const AudioEmitter>())
        {
            if (count == snapshot.Emitters.size())
            {
                snapshot.Emitters.emplace_back();
            }
            AudioSnapshot::Item& item = snapshot.Emitters[count++];
            item.Key = entity;
            item.Emitter = emitter;
            item.Position = glm::vec3(WorldOf(ctx, entity, transform, time.BlendAlpha)[3]);
        }
        snapshot.Emitters.resize(count);

        snapshot.HasListener = false;
        for (auto [entity, transform] : ctx.Query<const Transform>(With<AudioListener>{}))
        {
            const glm::mat4 world = WorldOf(ctx, entity, transform, time.BlendAlpha);
            snapshot.HasListener = true;
            snapshot.Listener.Position = glm::vec3(world[3]);
            // The game's view turns the ears too, so that left and right agree with the picture
            const CameraView& view = ctx.Singleton<const CameraView>();
            snapshot.Listener.Rotation =
                view.Active ? SimMath::FromYawPitchRoll(view.Yaw, view.Pitch, 0.0f) : RotationOf(world);
            break;
        }

        snapshot.Music = ctx.Singleton<const BackgroundMusic>();
        snapshot.Overlay = ctx.Singleton<const MusicOverlay>();
        snapshot.Pause = ctx.Singleton<const AudioPause>();
        snapshot.Volume = ctx.Singleton<const AudioVolume>();
        snapshot.Tick = time.Latest.Tick;
    }
} // namespace Fling
