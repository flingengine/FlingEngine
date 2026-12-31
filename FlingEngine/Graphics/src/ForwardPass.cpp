#include "CommandBuffer.h"
#include "FirstPersonCamera.h"
#include "ForwardPass.h"
#include "FrameBuffer.h"
#include "FrameSync.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "Model.h"
#include "OffscreenSubpass.h"
#include "Particles/ParticleSim.h"
#include "Profiler.h"
#include "SceneLighting.h"

#include <algorithm>
#include <cstring>

namespace Fling
{
    namespace Particle = Shaders::Particles::particle;

    namespace
    {
        /** The most particles that one frame draws */
        constexpr size_t MaxParticles = 65536;

        constexpr VkMemoryPropertyFlags HostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        static_assert(sizeof(ParticleInstance) == sizeof(Particle::Particle));
    } // namespace

    ForwardPass::ForwardPass(const LogicalDevice* t_Dev,
                             const Swapchain* t_Swap,
                             const FirstPersonCamera* t_Cam,
                             const OffscreenSubpass* t_Offscreen,
                             SceneLighting* t_Lighting,
                             std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)),
          m_Camera(t_Cam),
          m_Offscreen(t_Offscreen),
          m_Lighting(t_Lighting)
    {
        const std::vector<VkDescriptorSet> Sets = AllocateSets(FrameSync::FramesInFlight);
        m_Slots.resize(Sets.size());
        for (size_t i = 0; i < Sets.size(); ++i)
        {
            PerSlot& Each = m_Slots[i];
            Each.Set = Sets[i];
            Each.Capacity = 256;
            Each.Particles = std::make_unique<TypedBuffer<Particle::Particle>>(
                Each.Capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, HostVisible);
            Each.Particles->MapMemory();
            Each.View =
                std::make_unique<TypedBuffer<Particle::View>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible);
            Each.View->MapMemory();
        }
    }

    ForwardPass::~ForwardPass() = default;

    void ForwardPass::WriteSet(PerSlot& t_Slot) const
    {
        FrameBuffer* GBuffer = m_Offscreen->GetOffscreenFrameBuffer();
        m_Program->Write(
            t_Slot.Set,
            Particle::Bindings{.Particles = *t_Slot.Particles,
                               .camera = *t_Slot.View,
                               .positions = SampledRef(GBuffer->GetSamplerHandle(),
                                                       GBuffer->GetAttachmentAtIndex(0)->GetViewHandle())});
    }

    void ForwardPass::CreateDescriptorSets()
    {
        for (PerSlot& Each : m_Slots)
        {
            WriteSet(Each);
        }
    }

    void ForwardPass::OnSwapchainResized()
    {
        CreateDescriptorSets();
    }

    void ForwardPass::CreateGraphicsPipeline()
    {
        const PipelineState State = {
            .Cull = VK_CULL_MODE_NONE, .DepthWrite = false, .Blend = PipelineState::PremultipliedBlend()};
        SetPipeline(State, m_Offscreen->GetTargets().GetScenePass());
        m_GlowPipeline = std::make_unique<GraphicsPipeline>(m_Program, State, m_Device->GetVkDevice());
        String Error;
        if (!m_GlowPipeline->Build(m_Offscreen->GetTargets().GetEmissivePass(), Error))
        {
            F_LOG_FATAL("Cannot make the pipeline of the particles that glow");
        }
    }

    bool ForwardPass::OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError)
    {
        if (!Subpass::OnProgramCompiled(t_Program, t_OutError))
        {
            return false;
        }
        if (t_OutError.empty())
        {
            m_GlowPipeline->Rebuild(t_OutError);
        }
        return true;
    }

    void ForwardPass::DrawParticles(const VkCommandBuffer t_Cmd,
                                    const GraphicsPipeline& t_Pipeline,
                                    const uint32 t_First,
                                    const uint32 t_Count,
                                    const bool t_GlowOnly) const
    {
        t_Pipeline.Bind(t_Cmd);
        m_Program->BindSet(t_Cmd, m_Slots[FrameSync::Slot()].Set);
        m_Program->Push(t_Cmd, Particle::Settings{.glowOnly = t_GlowOnly ? 1u : 0u});
        // Two triangles for each particle
        vkCmdDraw(t_Cmd, 6, t_Count, 0, t_First);
    }

    void ForwardPass::Draw(CommandBuffer& t_CmdBuf,
                           const uint32 t_ActiveFrameInFlight,
                           const RenderSnapshot& t_Snapshot,
                           const float DeltaTime)
    {
        FLING_PROFILE_SCOPE("Transparent.Record");
        const glm::vec3 Eye = m_Camera->GetPosition();

        std::vector<ParticleInstance> Particles;
        for (const ParticleEmitterItem& Each : t_Snapshot.Emitters)
        {
            ParticleSim::Emit(Each.Emitter, Each.Position, t_Snapshot.Time, Particles);
        }
        Particles.resize(std::min(Particles.size(), MaxParticles));
        const std::vector<TransparentDraw>& Meshes = m_Offscreen->GetTransparents();

        // Everything from far to near. Equal distances keep their order, so a picture does not flicker
        struct Entry
        {
            float Distance;
            bool IsMesh;
            uint32 Index;
        };
        std::vector<Entry> Order;
        Order.reserve(Particles.size() + Meshes.size());
        for (uint32 i = 0; i < Meshes.size(); ++i)
        {
            const glm::vec3 To = Meshes[i].Center - Eye;
            Order.push_back({glm::dot(To, To), true, i});
        }
        for (uint32 i = 0; i < Particles.size(); ++i)
        {
            const glm::vec3 To = glm::vec3(Particles[i].PosSize) - Eye;
            Order.push_back({glm::dot(To, To), false, i});
        }
        std::ranges::stable_sort(Order, std::greater<>(), &Entry::Distance);

        PerSlot& Slot = m_Slots[FrameSync::Slot()];
        m_Count = static_cast<uint32>(Particles.size());
        m_HasGlow = false;
        if (m_Count > Slot.Capacity)
        {
            // The frame that used this slot before is done, so its buffer and set can change
            while (Slot.Capacity < m_Count)
            {
                Slot.Capacity *= 2;
            }
            Slot.Particles = std::make_unique<TypedBuffer<Particle::Particle>>(
                Slot.Capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, HostVisible);
            Slot.Particles->MapMemory();
            WriteSet(Slot);
        }

        Particle::View Camera;
        Camera.view = m_Camera->GetViewMatrix();
        Camera.projection = m_Camera->GetProjectionMatrix();
        Camera.projection[1][1] *= -1.0f;
        *Slot.View->Mapped() = Camera;

        // The buffer is in the order of the draws, so that particles in a row are one draw
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        uint32 Written = 0;
        uint32 First = 0;
        auto Flush = [&]()
        {
            if (Written > First)
            {
                DrawParticles(Cmd, *m_GraphicsPipeline, First, Written - First, false);
                First = Written;
            }
        };
        for (const Entry& Each : Order)
        {
            if (!Each.IsMesh)
            {
                const ParticleInstance& Source = Particles[Each.Index];
                std::memcpy(Slot.Particles->Mapped() + Written++, &Source, sizeof(Source));
                m_HasGlow |= glm::any(glm::greaterThan(glm::vec3(Source.Emissive), glm::vec3(0.0f)));
                continue;
            }
            Flush();
            const TransparentDraw& Draw = Meshes[Each.Index];
            const Surface* Look = Draw.Look;
            Look->Pipeline->Bind(Cmd);
            // View 0 is the camera
            Look->Program->Push(Cmd, Shaders::Materials::Default::FlingPass{.view = 0});
            Look->Program->BindSet(Cmd, Draw.MeshSet);
            if (Draw.MaterialSet != VK_NULL_HANDLE)
            {
                Look->Program->BindSet(Cmd, Draw.MaterialSet, 1);
            }
            if (Look->Program->GetDesc().SetCount() > 2)
            {
                Look->Program->BindSet(Cmd, m_Lighting->SetFor(Look->Program, 2, FrameSync::Slot()), 2);
            }
            const VkBuffer Vertices = Draw.Mesh->GetVertexBuffer()->GetVkBuffer();
            const VkDeviceSize Offset = 0;
            vkCmdBindVertexBuffers(Cmd, 0, 1, &Vertices, &Offset);
            vkCmdBindIndexBuffer(Cmd, Draw.Mesh->GetIndexBuffer()->GetVkBuffer(), 0, Draw.Mesh->GetIndexType());
            vkCmdDrawIndexed(Cmd, Draw.Mesh->GetIndexCount(), 1, 0, 0, 0);
        }
        Flush();
        FLING_PROFILE_COUNTER("Render.Particles", m_Count);
        FLING_PROFILE_COUNTER("Render.TransparentMeshes", Meshes.size());
    }

    void ForwardPass::RecordGlow(const VkCommandBuffer t_Cmd) const
    {
        m_Offscreen->GetTargets().BeginEmissive(t_Cmd);
        DrawParticles(t_Cmd, *m_GlowPipeline, 0, m_Count, true);
        vkCmdEndRenderPass(t_Cmd);
    }
} // namespace Fling
