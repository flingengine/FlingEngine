#include "Ecs/ModuleRegistration.h"
#include "GraphicsDevTool.h"
#include "Lighting/DirectionalLight.hpp"
#include "Lighting/PointLight.hpp"
#include "MeshRenderer.h"
#include "Particles/ParticleEmitter.h"
#include "RegisterGraphics.h"
#include "RenderSnapshot.h"
#include "Systems/PublishSnapshotSystem.h"

// The Graphics module's register file: every Graphics component type and system is
// listed here, and only this file includes the system headers.

namespace Fling
{
    void RegisterGraphics(ModuleRegistration& t_Modules)
    {
        t_Modules.Component<MeshRenderer>(
            [](TypeBuilder<MeshRenderer>& t_Type)
            {
                t_Type.Category("Rendering");
                t_Type.Field("mesh", &MeshRenderer::Mesh).Tooltip("A model, relative to the assets folder");
                t_Type.Field("material", &MeshRenderer::Material).Tooltip("Empty uses the default material");
                t_Type.Field("castShadows", &MeshRenderer::CastShadows);
            });

        t_Modules.Component<DirectionalLight>(
            [](TypeBuilder<DirectionalLight>& t_Type)
            {
                t_Type.Category("Lighting");
                t_Type.Field("color", &DirectionalLight::DiffuseColor).Color();
                t_Type.Field("direction", &DirectionalLight::Direction);
                t_Type.Field("intensity", &DirectionalLight::Intensity).Range(0.0f, 100.0f);
                t_Type.Field("castShadows", &DirectionalLight::CastShadows);
            });

        t_Modules.Component<PointLight>(
            [](TypeBuilder<PointLight>& t_Type)
            {
                t_Type.Category("Lighting");
                t_Type.Field("color", &PointLight::DiffuseColor).Color();
                // Not saved: the renderer's copy takes it from the Transform
                t_Type.Field("position", &PointLight::Pos).Transient().Hidden();
                t_Type.Field("range", &PointLight::Range).Range(0.0f, 1000.0f);
                t_Type.Field("intensity", &PointLight::Intensity).Range(0.0f, 1000.0f);
                t_Type.Field("castShadows", &PointLight::CastShadows);
            });

        t_Modules.Component<ParticleEmitter>(
            [](TypeBuilder<ParticleEmitter>& t_Type)
            {
                t_Type.Category("Rendering");
                t_Type.Field("rate", &ParticleEmitter::Rate).Range(0.0f, 1000.0f);
                t_Type.Field("lifetime", &ParticleEmitter::Lifetime).Range(0.0f, 60.0f);
                t_Type.Field("speed", &ParticleEmitter::Speed).Range(0.0f, 100.0f);
                t_Type.Field("spread", &ParticleEmitter::Spread).Range(0.0f, 10.0f);
                t_Type.Field("radius", &ParticleEmitter::Radius).Range(0.0f, 100.0f);
                t_Type.Field("gravity", &ParticleEmitter::Gravity).Range(-100.0f, 100.0f);
                t_Type.Field("startSize", &ParticleEmitter::StartSize).Range(0.0f, 100.0f);
                t_Type.Field("endSize", &ParticleEmitter::EndSize).Range(0.0f, 100.0f);
                t_Type.Field("startColor", &ParticleEmitter::StartColor).Color();
                t_Type.Field("endColor", &ParticleEmitter::EndColor).Color();
                t_Type.Field("startEmissive", &ParticleEmitter::StartEmissive);
                t_Type.Field("endEmissive", &ParticleEmitter::EndEmissive);
                t_Type.Field("softness", &ParticleEmitter::Softness).Range(0.0f, 10.0f);
                t_Type.Field("seed", &ParticleEmitter::Seed);
            });

        t_Modules.Component<RenderSnapshot>();

        t_Modules.System<PublishSnapshotSystem>();

#if WITH_DEV_TOOLS
        t_Modules.DevTool<GraphicsDevTool>();
#endif
    }
} // namespace Fling
