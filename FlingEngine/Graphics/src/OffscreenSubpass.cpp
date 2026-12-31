#include "Buffer.h"
#include "CommandBuffer.h"
#include "FirstPersonCamera.h"
#include "FlingIntegers.h"
#include "FlingVulkan.h"
#include "FrameBuffer.h"
#include "GpuProfiler.h"
#include "GraphicsHelpers.h"
#include "Lighting/DeferredLightSettings.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "Material.h"
#include "Model.h"
#include "OffscreenSubpass.h"
#include "PhyscialDevice.h"
#include "PreCullView.h"
#include "Profiler.h"
#include "ShaderReloader.h"
#include "SwapChain.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace Fling
{
    namespace
    {
        /** The size in texels of one cascade of the sun, and of one face of a point light */
        constexpr uint32 ShadowResolution = 2048;
        constexpr uint32 PointShadowResolution = 512;
        /** How far from the camera the sun has shadows */
        constexpr float ShadowDistance = 60.0f;
    } // namespace

    namespace Engine = Shaders::Materials::Default;

    OffscreenSubpass::OffscreenSubpass(const LogicalDevice* t_Dev,
                                       const Swapchain* t_Swap,
                                       FirstPersonCamera* t_Cam,
                                       std::shared_ptr<ShaderProgram> t_Program,
                                       ShaderReloader* t_Reloader)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_Camera(t_Cam), m_Reloader(t_Reloader)
    {
        m_Surfaces = std::make_unique<SurfaceLibrary>(m_Program, m_Device, m_Reloader);

        // Set the clear values for the G Buffer
        m_ClearValues.resize(DepthAttachment + 1);
        for (uint32 i = 0; i < DepthAttachment; ++i)
        {
            m_ClearValues[i].color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        }
        m_ClearValues[DepthAttachment].depthStencil = {1.0f, 0};

        // Build offscreen semaphores -------
        m_OffscreenSemaphores.resize(VkConfig::MAX_FRAMES_IN_FLIGHT);
        for (int32 i = 0; i < VkConfig::MAX_FRAMES_IN_FLIGHT; i++)
        {
            m_OffscreenSemaphores[i] = GraphicsHelpers::CreateSemaphore(m_Device->GetVkDevice());
        }

        GraphicsHelpers::CreateCommandPool(&m_CommandPool, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);

        // Build offscreen command buffers: one per frame slot, not per swap chain image (a new swap chain can
        // have more images)
        m_OffscreenCmdBufs.resize(FrameSync::FramesInFlight);
        for (size_t i = 0; i < m_OffscreenCmdBufs.size(); ++i)
        {
            m_OffscreenCmdBufs[i] = new Fling::CommandBuffer(m_Device, m_CommandPool);
            assert(m_OffscreenCmdBufs[i] != nullptr);
        }
        m_RecordedDrawListVersions.resize(m_OffscreenCmdBufs.size(), 0);
        for (size_t i = 0; i < m_OffscreenCmdBufs.size(); ++i)
        {
            m_ShadowCmdBufs.push_back(new Fling::CommandBuffer(m_Device, m_CommandPool));
        }

        m_Uploader = std::make_unique<FrameUploader>(m_Device);

        // One buffer is enough: it is in GPU memory, and each frame's upload writes it after the
        // frame before has finished on the GPU
        m_FrameUboBuffer =
            new TypedBuffer<Engine::FlingFrame>(1,
                                                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        // Tell the Vulkan app that the draw command buffers need to WAIT on this offscreen semaphore
        PrepareAttachments();

        m_Occlusion = std::make_unique<OcclusionCuller>(m_Device, m_Uploader.get());
        SetOcclusionDepth();
    }

    OffscreenSubpass::~OffscreenSubpass()
    {
        m_Occlusion.reset();
        // Destroy any allocated semaphores
        for (size_t i = 0; i < m_OffscreenSemaphores.size(); ++i)
        {
            vkDestroySemaphore(m_Device->GetVkDevice(), m_OffscreenSemaphores[i], nullptr);
        }

        // Clean up command buffers we used
        for (CommandBuffer* CmdBuf : m_OffscreenCmdBufs)
        {
            delete CmdBuf;
            CmdBuf = nullptr;
        }
        m_OffscreenCmdBufs.clear();
        for (CommandBuffer* CmdBuf : m_ShadowCmdBufs)
        {
            delete CmdBuf;
        }
        m_ShadowCmdBufs.clear();

        vkDestroyCommandPool(m_Device->GetVkDevice(), m_CommandPool, nullptr);

        delete m_OffscreenFrameBuf;
        m_OffscreenFrameBuf = nullptr;

        delete m_FrameUboBuffer;
        m_FrameUboBuffer = nullptr;

        delete m_DrawCommands;
        m_DrawCommands = nullptr;

        delete m_WorldBuffer;
        m_WorldBuffer = nullptr;
    }

    void OffscreenSubpass::Draw(CommandBuffer& t_CmdBuf,
                                uint32 t_ActiveSwapImage,
                                const RenderSnapshot& t_Snapshot,
                                float DeltaTime)
    {
        // Don't use the given command buffer, instead build the OFFSCREEN command buffer
        CommandBuffer* OffscreenCmdBuf = m_OffscreenCmdBufs[FrameSync::Slot()];
        assert(OffscreenCmdBuf);

        FLING_PROFILE_SCOPE("Offscreen.Draw");
        m_Uploader->Begin();
        // The resources of destroyed meshes go when the frames that used them are done
        ReleaseRetiredMeshResources();

        const bool bOcclusion = OcclusionActive();
        if (m_Occlusion)
        {
            m_Occlusion->ReleaseRetired();
        }
        // Debug only (SetGpuCullStats): the GPU counted the meshes of a frame that finished (a few frames ago)
        const bool bReadStats = m_ReadGpuCullStats && bOcclusion;
        m_OccludedCount = bReadStats ? m_Occlusion->ReadOccludedCount() : 0;
        m_GpuFrustumCulled = bReadStats ? m_Occlusion->ReadFrustumCulledCount() : 0;
        if (bReadStats)
        {
            m_Occlusion->QueueStatsReadback();
        }
        const bool bGpuBlend = GpuBlendActive();
        // The culler leaves the meshes that the GPU blends to the GPU (it has no matrix for them)
        m_Culler.SetDeferBlended(bGpuBlend);
        if (bOcclusion != m_RecordedOcclusion)
        {
            // The recordings hold either one pass or the two phase passes
            InvalidateCommandBuffers();
            m_RecordedOcclusion = bOcclusion;
        }
        if (GpuProfiler::IsOn() != m_RecordedGpuTimes)
        {
            // The recordings hold the timestamps of a profile capture, or none
            InvalidateCommandBuffers();
            m_RecordedGpuTimes = GpuProfiler::IsOn();
        }

        {
            // Before the meshes, so that a new mesh finds its surface ready
            FLING_PROFILE_SCOPE("Offscreen.UpdateMaterials");
            UpdateMaterials();
        }

        // The meshes in this frame's snapshot: new ones get a proxy, gone ones release theirs
        {
            FLING_PROFILE_SCOPE("Offscreen.SyncProxies");
            SyncProxies(t_Snapshot);
        }

        MakeShadows(t_Snapshot);

        // The camera moves on most frames, but it is only one small write
        Engine::FlingFrame Frame;
        // Invert the project value to match the proper coordinate space compared to OpenGL
        Frame.projection = m_Camera->GetProjectionMatrix();
        Frame.projection[1][1] *= -1.0f;
        Frame.view = m_Camera->GetViewMatrix();
        Frame.time = glm::vec4(t_Snapshot.Time, 0.0f, 0.0f, 0.0f);
        for (uint32 i = 0; i < ShadowSetup::MaxViews; ++i)
        {
            Frame.shadowViews[i] = m_Shadows.Views[i];
        }
        std::memcpy(m_Uploader->Stage(*m_FrameUboBuffer, 0, sizeof(Frame)), &Frame, sizeof(Frame));

        // The view volume of exactly the matrices the shader uses this frame
        m_CameraViewProjection = Frame.projection * Frame.view;
        m_View = Frustum::FromViewProjection(m_CameraViewProjection);
        {
            FLING_PROFILE_SCOPE("Offscreen.ResolveWorlds");
            ResolveWorlds(t_Snapshot);
        }
        MakeEmissiveLights(t_Snapshot);
        {
            FLING_PROFILE_SCOPE("Offscreen.Cull");
            CullMeshes(t_Snapshot);
        }

        {
            FLING_PROFILE_SCOPE("Offscreen.UpdateUbos");
            UpdateMeshUniformBuffers(t_Snapshot);
        }
        if (bOcclusion)
        {
            FLING_PROFILE_SCOPE("Offscreen.OcclusionSlots");
            // The GPU writes the draw commands, from the slot data and this frame's camera
            m_Occlusion->SetWorlds(m_WorldBuffer);
            if (m_Occlusion->EnsureCapacity(m_DrawCommandCapacity, m_DrawCommands))
            {
                InvalidateCommandBuffers();
            }
            WriteOcclusionSlots(t_Snapshot);
            m_Occlusion->WriteParams(
                m_CameraViewProjection, m_View, static_cast<uint32>(m_GpuMeshes.size()), t_Snapshot.BlendAlpha);
        }
        else
        {
            FLING_PROFILE_SCOPE("Offscreen.WriteDrawCommands");
            WriteDrawCommands();
        }

        // The command buffer holds only draw calls and descriptor bindings, not
        // UBO data. Keep the last recording if the draw list did not change.
        if (m_RecordedDrawListVersions[FrameSync::Slot()] != m_DrawListVersion)
        {
            FLING_PROFILE_SCOPE("Offscreen.RecordCommands");
            SortDraws();
            BuildOffscreenCommandBuffer(*OffscreenCmdBuf);
            m_RecordedDrawListVersions[FrameSync::Slot()] = m_DrawListVersion;
        }

        m_UploadCmd = m_Uploader->Record();

        GatherTransparents(t_Snapshot);

        // A command buffer of their own: this function runs inside the render pass of the frame, and the shadow maps
        // have render passes of their own
        m_ShadowCmd = nullptr;
        if (m_Shadows.Any())
        {
            m_ShadowCmd = m_ShadowCmdBufs[FrameSync::Slot()];
            m_ShadowCmd->Begin();
            RecordShadows(*m_ShadowCmd, t_Snapshot);
            m_ShadowCmd->End();
        }
    }

    void OffscreenSubpass::SyncProxies(const RenderSnapshot& t_Snapshot)
    {
        MeshProxyTable::SyncResult Result = m_Proxies.Sync(t_Snapshot.Meshes);
        m_ItemSlots = std::move(Result.ItemSlots);
        m_GpuMeshes.resize(m_Proxies.Capacity());
        EnsureWorldCapacity(m_Proxies.Capacity());

        // Removed first: a removed slot can be used again by an added mesh
        for (const uint32 Slot : Result.Removed)
        {
            RetireGpuMesh(m_GpuMeshes[Slot]);
            m_Culler.ClearSlot(Slot);
        }

        auto Prepare = [&](const uint32 Slot)
        {
            GpuMesh& Mesh = m_GpuMeshes[Slot];
            const bool bHasAssets = ResolveMeshAssets(m_Proxies.At(Slot), Mesh);
            Mesh.Drawn = bHasAssets && Mesh.MeshMaterial->GetType() == Material::Type::Default;
            if (!Mesh.Drawn)
            {
                // Another pass draws it (a debug material), or there is no model
                RetireGpuMesh(Mesh);
                m_Culler.SetSlot(Slot, false, Aabb{});
                return;
            }

            if (Mesh.Ubo == nullptr)
            {
                Mesh.Ubo = new TypedBuffer<Engine::FlingObject>(1,
                                                                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                Mesh.Ubo->MapMemory();
            }
            // The slot never changes while the mesh lives: the vertex shader finds its matrix with it
            *Mesh.Ubo->Mapped() = {.slot = Slot};
            CreateMeshDescriptorSet(Mesh);
            Mesh.Shading = GetGpuMaterial(*Mesh.MeshMaterial);
            Mesh.UploadedVersion = 0;
            SetCullBounds(Slot);
        };

        for (const uint32 Slot : Result.Added)
        {
            Prepare(Slot);
        }
        for (const uint32 Slot : Result.Changed)
        {
            // The descriptor set may be in a recorded command buffer, so take a new one
            RetireGpuMesh(m_GpuMeshes[Slot]);
            Prepare(Slot);
        }

        if (Result.DrawListChanged())
        {
            InvalidateCommandBuffers();
        }
        EnsureDrawCommandCapacity();
    }

    GpuMaterial* OffscreenSubpass::GetGpuMaterial(const Material& t_Material)
    {
        std::unique_ptr<GpuMaterial>& Out = m_Materials[t_Material.GetAssetId()];
        if (!Out)
        {
            Out = std::make_unique<GpuMaterial>(&t_Material, m_Device->GetVkDevice());
            Out->Update(*m_Surfaces, *m_Uploader);
            m_MaxOffset = std::max(m_MaxOffset, Out->GetSurface()->MaxOffset);
#if WITH_SHADER_RELOAD
            if (m_Reloader != nullptr)
            {
                m_Reloader->WatchFile(t_Material.GetAssetPath().GetText());
            }
#endif
        }
        return Out.get();
    }

    void OffscreenSubpass::UpdateMaterials()
    {
        m_Surfaces->ReleaseRetired();
        bool bChanged = false;
        for (const auto& [Id, Each] : m_Materials)
        {
            bChanged |= Each->Update(*m_Surfaces, *m_Uploader);
        }
        if (!bChanged)
        {
            return;
        }
        m_MaxOffset = 0.0f;
        for (const auto& [Id, Each] : m_Materials)
        {
            m_MaxOffset = std::max(m_MaxOffset, Each->GetSurface()->MaxOffset);
        }
        for (uint32 Slot = 0; Slot < m_GpuMeshes.size(); ++Slot)
        {
            if (HasResources(m_GpuMeshes[Slot]))
            {
                SetCullBounds(Slot);
            }
        }
        InvalidateCommandBuffers();
    }

    void OffscreenSubpass::SetCullBounds(const uint32 t_Slot)
    {
        // The same test the recording uses, so the culler counts only what gets a draw call
        const GpuMesh& Mesh = m_GpuMeshes[t_Slot];
        m_Culler.SetSlot(
            t_Slot, IsDrawable(Mesh), Mesh.MeshModel->GetLocalBounds(), Mesh.Shading->GetSurface()->MaxOffset);
    }

    void OffscreenSubpass::GatherPrograms(std::vector<const ProgramDesc*>& t_Out) const
    {
        // The surfaces are watched when they load (SurfaceLibrary)
        for (const ProgramDesc* Each : m_Occlusion->Programs())
        {
            t_Out.push_back(Each);
        }
    }

    bool OffscreenSubpass::OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError)
    {
        if (t_Program.File.Desc.Name.ends_with(".surface"))
        {
            // The materials see the new version in the next Draw
            m_Surfaces->Replace(t_Program, t_OutError);
            return true;
        }
        if (m_Occlusion->Reload(t_Program, t_OutError))
        {
            InvalidateCommandBuffers();
            return true;
        }
        return false;
    }

    void OffscreenSubpass::RetireGpuMesh(GpuMesh& t_Mesh)
    {
        if (t_Mesh.Set != VK_NULL_HANDLE)
        {
            m_RetiredDescriptorSets.Add(t_Mesh.Set);
        }
        if (t_Mesh.Ubo != nullptr)
        {
            m_RetiredUniformBuffers.Add(t_Mesh.Ubo);
        }
        t_Mesh = GpuMesh{};
    }

    void OffscreenSubpass::ResolveWorlds(const RenderSnapshot& t_Snapshot)
    {
        // A mesh between two ticks has no matrix yet: make it from its two ends and this frame's factor
        // (With the GPU blend, the cull shader makes it: this keeps no matrix for that mesh.)
        const bool bGpuBlend = GpuBlendActive();
        m_Worlds.resize(t_Snapshot.Meshes.size());
        for (size_t i = 0; i < t_Snapshot.Meshes.size(); ++i)
        {
            const MeshDrawItem& Item = t_Snapshot.Meshes[i];
            if (bGpuBlend && Item.HasBlend)
            {
                continue;
            }
            m_Worlds[i] = Item.ResolveWorld(t_Snapshot.BlendAlpha);
        }
    }

    void OffscreenSubpass::MakeEmissiveLights(const RenderSnapshot& t_Snapshot)
    {
        FLING_PROFILE_SCOPE("Offscreen.EmissiveLights");
        m_EmissiveLights.clear();
        m_LightReach = 0.0f;
        for (size_t i = 0; i < t_Snapshot.Meshes.size() && i < m_ItemSlots.size(); ++i)
        {
            const GpuMesh& Mesh = m_GpuMeshes[m_ItemSlots[i]];
            if (!HasResources(Mesh) || !Mesh.MeshMaterial->GetLight().IsOn())
            {
                continue;
            }
            const EmissiveLight& Light = Mesh.MeshMaterial->GetLight();
            m_LightReach = std::max(m_LightReach, Light.Range + glm::length(Light.Offset));
            // Not m_Worlds: it has no matrix for a mesh that the GPU blends
            Light.AddLights(Mesh.MeshModel->GetLocalBounds(),
                            t_Snapshot.Meshes[i].ResolveWorld(t_Snapshot.BlendAlpha),
                            m_EmissiveLights);
        }
        // The number of lights has a limit, so do not spend it on light that no pixel can get
        std::erase_if(m_EmissiveLights,
                      [this](const PointLight& t_Light)
                      { return !m_View.IntersectsWorldBox(glm::vec3(t_Light.Pos), glm::vec3(t_Light.Range)); });
    }

    void OffscreenSubpass::MakeShadows(const RenderSnapshot& t_Snapshot)
    {
        m_Shadows = {};
        if (!m_ShadowsOn)
        {
            return;
        }

        const size_t DirCount =
            std::min<size_t>(t_Snapshot.DirectionalLights.size(), DeferredLightSettings::MaxDirectionalLights);
        for (size_t i = 0; i < DirCount && m_Shadows.Sun < 0; ++i)
        {
            m_Shadows.Sun = t_Snapshot.DirectionalLights[i].CastShadows ? static_cast<int32>(i) : -1;
        }
        if (m_Shadows.Sun >= 0)
        {
            // The shape of the view, from the projection (depth from 0 to 1)
            const glm::mat4 Projection = m_Camera->GetProjectionMatrix();
            const float Near = Projection[3][2] / Projection[2][2];
            const float Far = Projection[3][2] / (Projection[2][2] + 1.0f);
            const float FovY = 2.0f * std::atan(1.0f / std::abs(Projection[1][1]));
            const float Aspect = std::abs(Projection[1][1] / Projection[0][0]);
            const glm::vec3 Direction(t_Snapshot.DirectionalLights[m_Shadows.Sun].Direction);
            m_Shadows.Splits = ShadowMath::CascadeSplits(Near, std::min(ShadowDistance, Far));
            float Start = Near;
            for (uint32 i = 0; i < ShadowMath::CascadeCount; ++i)
            {
                const ShadowMath::Cascade Cascade = ShadowMath::MakeCascade(
                    m_Camera->GetViewMatrix(), FovY, Aspect, Start, m_Shadows.Splits[i], Direction, ShadowResolution);
                m_Shadows.Views[i] = Cascade.ViewProjection;
                m_Shadows.TexelSizes[i] = Cascade.TexelSize;
                Start = m_Shadows.Splits[i];
            }
        }

        // Only the lights that fit in the lighting data can be chosen
        const size_t PointCount =
            std::min<size_t>(t_Snapshot.PointLights.size(), DeferredLightSettings::MaxPointLights);
        m_Shadows.PointLights = ShadowMath::ChoosePointShadows(
            std::span(t_Snapshot.PointLights).first(PointCount), m_Camera->GetPosition(), ShadowSetup::MaxPointShadows);
        for (size_t k = 0; k < m_Shadows.PointLights.size(); ++k)
        {
            const PointLight& Light = t_Snapshot.PointLights[m_Shadows.PointLights[k]];
            const std::array<glm::mat4, 6> Faces = ShadowMath::PointViews(glm::vec3(Light.Pos), Light.Range);
            std::ranges::copy(Faces, m_Shadows.Views.begin() + ShadowMath::CascadeCount + k * 6);
        }
    }

    void OffscreenSubpass::RecordShadows(CommandBuffer& t_CmdBuf, const RenderSnapshot& t_Snapshot)
    {
        if (!m_Shadows.Any())
        {
            return;
        }
        FLING_PROFILE_SCOPE("Offscreen.RecordShadows");
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();

        struct Caster
        {
            const GpuMesh* Mesh;
            const Surface* Look;
            glm::mat4 World;
            uint32 Slot;
        };
        std::vector<Caster> Casters;
        for (size_t i = 0; i < t_Snapshot.Meshes.size() && i < m_ItemSlots.size(); ++i)
        {
            const uint32 Slot = m_ItemSlots[i];
            const GpuMesh& Mesh = m_GpuMeshes[Slot];
            if (!IsDrawable(Mesh) || !t_Snapshot.Meshes[i].CastShadows)
            {
                continue;
            }
            Casters.push_back(
                {&Mesh, Mesh.Shading->GetSurface(), t_Snapshot.Meshes[i].ResolveWorld(t_Snapshot.BlendAlpha), Slot});
        }
        // Each surface is bound once for each view
        std::ranges::sort(Casters,
                          [](const Caster& a, const Caster& b)
                          { return std::pair(a.Look, a.Slot) < std::pair(b.Look, b.Slot); });

        auto DrawView = [&](const uint32 t_View)
        {
            const Frustum View = Frustum::FromViewProjection(m_Shadows.Views[t_View]);
            m_ShadowPass->Begin(Cmd, t_View);
            const Surface* Bound = nullptr;
            for (const Caster& Each : Casters)
            {
                Model* Shape = Each.Mesh->MeshModel;
                if (!View.Intersects(Shape->GetLocalBounds(), Each.World, Each.Look->MaxOffset))
                {
                    continue;
                }
                if (Each.Look != Bound)
                {
                    Bound = Each.Look;
                    Bound->ShadowPipeline->Bind(Cmd);
                    // View 0 is the camera
                    Bound->Program->Push(Cmd, Engine::FlingPass{.view = t_View + 1});
                }
                Bound->Program->BindSet(Cmd, Each.Mesh->Set);
                if (Each.Mesh->Shading->GetSet() != VK_NULL_HANDLE)
                {
                    Bound->Program->BindSet(Cmd, Each.Mesh->Shading->GetSet(), 1);
                }
                const VkBuffer Vertices = Shape->GetVertexBuffer()->GetVkBuffer();
                const VkDeviceSize Offset = 0;
                vkCmdBindVertexBuffers(Cmd, 0, 1, &Vertices, &Offset);
                vkCmdBindIndexBuffer(Cmd, Shape->GetIndexBuffer()->GetVkBuffer(), 0, Shape->GetIndexType());
                vkCmdDrawIndexed(Cmd, Shape->GetIndexCount(), 1, 0, 0, 0);
            }
            vkCmdEndRenderPass(Cmd);
        };

        t_CmdBuf.BeginLabel("Shadows");
        if (m_Shadows.Sun >= 0)
        {
            for (uint32 i = 0; i < ShadowMath::CascadeCount; ++i)
            {
                DrawView(i);
            }
        }
        for (uint32 i = 0; i < m_Shadows.PointLights.size() * 6; ++i)
        {
            DrawView(ShadowMath::CascadeCount + i);
        }
        t_CmdBuf.EndLabel();
    }

    void OffscreenSubpass::GatherTransparents(const RenderSnapshot& t_Snapshot)
    {
        m_Transparents.clear();
        for (size_t i = 0; i < t_Snapshot.Meshes.size() && i < m_ItemSlots.size(); ++i)
        {
            const GpuMesh& Mesh = m_GpuMeshes[m_ItemSlots[i]];
            if (!HasResources(Mesh) || !Mesh.Shading->GetSurface()->Transparent)
            {
                continue;
            }
            const Surface* Look = Mesh.Shading->GetSurface();
            const glm::mat4 World = t_Snapshot.Meshes[i].ResolveWorld(t_Snapshot.BlendAlpha);
            const Aabb& Bounds = Mesh.MeshModel->GetLocalBounds();
            if (m_FrustumCulling && !m_View.Intersects(Bounds, World, Look->MaxOffset))
            {
                continue;
            }
            const glm::vec3 Local = Bounds.IsValid() ? (Bounds.Min + Bounds.Max) * 0.5f : glm::vec3(0.0f);
            m_Transparents.push_back({Look,
                                      Mesh.Set,
                                      Mesh.Shading->GetSet(),
                                      Mesh.MeshModel,
                                      glm::vec3(World * glm::vec4(Local, 1.0f)),
                                      t_Snapshot.Meshes[i].Key});
        }
    }

    void OffscreenSubpass::CullMeshes(const RenderSnapshot& t_Snapshot)
    {
        // A change of the visible set needs no new recording: WriteDrawCommands gives each
        // recorded indirect draw its instance count (0 or 1) for this frame
        const Frustum& View = m_View;
        m_Culler.Cull(t_Snapshot.Meshes, m_ItemSlots, m_Worlds, m_FrustumCulling ? &View : nullptr);
        // The next frame's Graphics.PublishSnapshot skips the blend of what is far outside this view. The light of a
        // mesh can come into the view from farther away than the mesh
        // A mesh outside the view can also throw a shadow into it
        const float ShadowReach = m_ShadowsOn ? ShadowDistance : 0.0f;
        PreCullView::Set(m_FrustumCulling ? &View : nullptr, std::max({m_MaxOffset, m_LightReach, ShadowReach}));
    }

    void OffscreenSubpass::WriteOcclusionSlots(const RenderSnapshot& t_Snapshot)
    {
        OcclusionSlot* Slots = m_Occlusion->StageSlots(m_GpuMeshes.size());
        const bool bGpuBlend = GpuBlendActive();
        for (uint32 Slot = 0; Slot < m_GpuMeshes.size(); ++Slot)
        {
            const GpuMesh& Mesh = m_GpuMeshes[Slot];
            // The staging memory holds an old frame's data: every field is written
            OcclusionSlot Empty;
            Empty.Info = glm::uvec4(IsDrawable(Mesh) ? Mesh.MeshModel->GetIndexCount() : 0u, 0u, 0u, 0u);
            Slots[Slot] = Empty;
        }
        for (size_t i = 0; i < t_Snapshot.Meshes.size() && i < m_ItemSlots.size(); ++i)
        {
            const uint32 Slot = m_ItemSlots[i];
            const GpuMesh& Mesh = m_GpuMeshes[Slot];
            if (!IsDrawable(Mesh))
            {
                continue;
            }
            const Aabb& Bounds = Mesh.MeshModel->GetLocalBounds();
            const MeshDrawItem& Item = t_Snapshot.Meshes[i];
            OcclusionSlot& Out = Slots[Slot];
            Out.BoundsMin = glm::vec4(Bounds.Min, 0.0f);
            Out.BoundsMax = glm::vec4(Bounds.Max, Mesh.Shading->GetSurface()->MaxOffset);
            uint32 Flags = Bounds.IsValid() ? OcclusionSlot::HasBounds : 0u;
            if (bGpuBlend && Item.HasBlend)
            {
                // The shader makes the matrix from the two ends and the factor, and with frustum culling on it
                // also finds out if the mesh is in the view (the CPU has no matrix for it)
                Flags |= OcclusionSlot::Blend;
                Flags |= m_FrustumCulling ? OcclusionSlot::TestFrustum : OcclusionSlot::InView;
                Out.FromPos = glm::vec4(Item.From.Position, 0.0f);
                Out.FromRot =
                    glm::vec4(Item.From.Rotation.x, Item.From.Rotation.y, Item.From.Rotation.z, Item.From.Rotation.w);
                Out.FromScale = glm::vec4(Item.From.Scale, 0.0f);
                Out.ToPos = glm::vec4(Item.To.Position, 0.0f);
                Out.ToRot = glm::vec4(Item.To.Rotation.x, Item.To.Rotation.y, Item.To.Rotation.z, Item.To.Rotation.w);
                Out.ToScale = glm::vec4(Item.To.Scale, 0.0f);
            }
            else if (m_Culler.IsVisible(Slot))
            {
                Flags |= OcclusionSlot::InView;
            }
            Out.Info.y = Flags;
        }
    }

    void OffscreenSubpass::SetOcclusionDepth()
    {
        FrameBufferAttachment* Depth = m_OffscreenFrameBuf->GetAttachmentAtIndex(DepthAttachment);
        assert(Depth);
        m_Occlusion->SetDepth(Depth->GetViewHandle(),
                              m_OffscreenFrameBuf->GetWidth(),
                              m_OffscreenFrameBuf->GetHeight(),
                              Depth->GetFormat());
    }

    void OffscreenSubpass::EnsureDrawCommandCapacity()
    {
        const size_t Needed = std::max<size_t>(m_GpuMeshes.size(), 1);
        if (m_DrawCommands != nullptr && m_DrawCommandCapacity >= Needed)
        {
            return;
        }
        // Grow by doubling. The recordings point at the old buffer, so they record again; it
        // is deleted with the retired UBOs, once the GPU is done with the frame that used it
        size_t Capacity = std::max<size_t>(m_DrawCommandCapacity, 64);
        while (Capacity < Needed)
        {
            Capacity *= 2;
        }
        if (m_DrawCommands != nullptr)
        {
            m_RetiredUniformBuffers.Add(m_DrawCommands);
        }
        m_DrawCommands = new OcclusionCuller::DrawBuffer(
            Capacity,
            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        m_Uploader->Fill(*m_DrawCommands, 0, m_DrawCommands->GetSize(), 0);
        m_DrawCommandCapacity = Capacity;
        InvalidateCommandBuffers();
    }

    void OffscreenSubpass::WriteDrawCommands()
    {
        // One buffer is enough: it is in GPU memory, and the frame's upload writes it after the frame
        // before has finished on the GPU (as with the camera UBO)
        auto* Commands = static_cast<VkDrawIndexedIndirectCommand*>(
            m_Uploader->Stage(*m_DrawCommands, 0, sizeof(VkDrawIndexedIndirectCommand) * m_GpuMeshes.size()));
        for (uint32 Slot = 0; Slot < m_GpuMeshes.size(); ++Slot)
        {
            const GpuMesh& Mesh = m_GpuMeshes[Slot];
            VkDrawIndexedIndirectCommand& Command = Commands[Slot];
            Command = {};
            if (IsDrawable(Mesh))
            {
                Command.indexCount = Mesh.MeshModel->GetIndexCount();
                Command.instanceCount = m_Culler.IsVisible(Slot) ? 1 : 0;
            }
        }
    }

    void OffscreenSubpass::UpdateMeshUniformBuffers(const RenderSnapshot& t_Snapshot)
    {
        const bool bGpuBlend = GpuBlendActive();
        for (size_t i = 0; i < t_Snapshot.Meshes.size() && i < m_ItemSlots.size(); ++i)
        {
            const MeshDrawItem& Item = t_Snapshot.Meshes[i];
            const uint32 Slot = m_ItemSlots[i];
            GpuMesh& Mesh = m_GpuMeshes[Slot];
            if (!Mesh.Drawn || Mesh.Ubo == nullptr || !HasResources(Mesh))
            {
                continue;
            }
            const bool bTransparent = Mesh.Shading->GetSurface()->Transparent;
            // A culled mesh keeps its last upload; its version shows that it is old when it is back in view. A mesh
            // outside the view can still throw a shadow
            if (!bTransparent && !m_Culler.IsVisible(Slot) && !(m_Shadows.Any() && Item.CastShadows))
            {
                continue;
            }
            // The cull shader makes the matrix of an opaque mesh that moves between two ticks
            if (bGpuBlend && Item.HasBlend && !bTransparent)
            {
                continue;
            }

            // Version 0 has no LocalToWorld yet, so its matrix can change on any frame
            if (Item.WorldVersion != 0 && Item.WorldVersion == Mesh.UploadedVersion)
            {
                continue;
            }

            // m_Worlds has no matrix for a mesh that the GPU blends
            const glm::mat4 World = bGpuBlend && Item.HasBlend ? Item.ResolveWorld(t_Snapshot.BlendAlpha) : m_Worlds[i];
            std::memcpy(m_Uploader->Stage(*m_WorldBuffer, sizeof(glm::mat4) * Slot, sizeof(glm::mat4)),
                        &World,
                        sizeof(glm::mat4));
            Mesh.UploadedVersion = Item.WorldVersion;
        }
    }

    void OffscreenSubpass::EnsureWorldCapacity(const size_t t_Slots)
    {
        if (m_WorldBuffer != nullptr && m_WorldCapacity >= t_Slots)
        {
            return;
        }
        size_t Capacity = std::max<size_t>(m_WorldCapacity, 64);
        while (Capacity < t_Slots)
        {
            Capacity *= 2;
        }
        // The descriptor sets of the meshes are written again below, and the frames in flight use them
        if (m_WorldBuffer != nullptr)
        {
            m_Device->WaitForIdle();
        }
        auto* Bigger = new OcclusionCuller::WorldBuffer(
            Capacity,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        m_Uploader->Fill(*Bigger, 0, Bigger->GetSize(), 0);
        if (m_WorldBuffer != nullptr)
        {
            // The GPU copies the matrices over: it is freed with the other retired buffers
            m_Uploader->Copy(*m_WorldBuffer, *Bigger, sizeof(glm::mat4) * m_WorldCapacity);
            m_RetiredUniformBuffers.Add(m_WorldBuffer);
        }
        m_WorldBuffer = Bigger;
        m_WorldCapacity = Capacity;

        // Every set that is made points at the buffer, so the ones that exist point at the new one
        for (const GpuMesh& Mesh : m_GpuMeshes)
        {
            if (Mesh.Set != VK_NULL_HANDLE)
            {
                m_Program->WriteOne(Mesh.Set, Engine::Ids::flingWorlds, *m_WorldBuffer);
            }
        }
        if (m_Occlusion)
        {
            m_Occlusion->SetWorlds(m_WorldBuffer);
        }
    }

    void OffscreenSubpass::SortDraws()
    {
        // Every drawable slot is recorded, in view or not: its indirect command's instance
        // count, written each frame, decides whether it draws
        m_DrawOrder.clear();
        m_HasEmissive = false;
        for (uint32 Slot = 0; Slot < m_GpuMeshes.size(); ++Slot)
        {
            if (IsDrawable(m_GpuMeshes[Slot]))
            {
                m_DrawOrder.push_back(Slot);
                m_HasEmissive |= m_GpuMeshes[Slot].Shading->GetSurface()->HasEmissive;
            }
        }
        const String& Default = m_Program->GetDesc().Name;
        auto KeyOf = [&](const uint32 t_Slot)
        {
            const String& Name = m_GpuMeshes[t_Slot].Shading->GetSurface()->Name;
            return std::pair(Name != Default, StringView(Name));
        };
        std::ranges::stable_sort(m_DrawOrder, {}, KeyOf);
    }

    void OffscreenSubpass::RecordDraws(CommandBuffer& t_CmdBuf, const Buffer& t_Commands)
    {
        VkDeviceSize offsets[1] = {0};
        const Surface* Bound = nullptr;

        for (const uint32 Slot : m_DrawOrder)
        {
            const GpuMesh& Mesh = m_GpuMeshes[Slot];
            Fling::Model* Model = Mesh.MeshModel;

            const Surface* Look = Mesh.Shading->GetSurface();
            if (Look != Bound)
            {
                Look->Pipeline->Bind(t_CmdBuf.GetHandle());
                Look->Program->Push(t_CmdBuf.GetHandle(), Engine::FlingPass{.view = 0});
                Bound = Look;
            }
            Look->Program->BindSet(t_CmdBuf.GetHandle(), Mesh.Set);
            if (Mesh.Shading->GetSet() != VK_NULL_HANDLE)
            {
                Look->Program->BindSet(t_CmdBuf.GetHandle(), Mesh.Shading->GetSet(), 1);
            }

            VkBuffer vertexBuffers[1] = {Model->GetVertexBuffer()->GetVkBuffer()};
            // Render the mesh
            vkCmdBindVertexBuffers(t_CmdBuf.GetHandle(), 0, 1, vertexBuffers, offsets);
            vkCmdBindIndexBuffer(
                t_CmdBuf.GetHandle(), Model->GetIndexBuffer()->GetVkBuffer(), 0, Model->GetIndexType());
            vkCmdDrawIndexedIndirect(t_CmdBuf.GetHandle(),
                                     t_Commands.GetVkBuffer(),
                                     sizeof(VkDrawIndexedIndirectCommand) * Slot,
                                     1,
                                     sizeof(VkDrawIndexedIndirectCommand));
        }
    }

    void OffscreenSubpass::BuildOffscreenCommandBuffer(CommandBuffer& t_CmdBuf)
    {
        // Set viewport and scissors to the offscreen frame buffer
        VkViewport viewport = Initializers::Viewport(static_cast<float>(m_OffscreenFrameBuf->GetWidth()),
                                                     static_cast<float>(m_OffscreenFrameBuf->GetHeight()),
                                                     0.0f,
                                                     1.0f);

        VkRect2D scissor = Initializers::Rect2D(m_OffscreenFrameBuf->GetWidth(),
                                                m_OffscreenFrameBuf->GetHeight(),
                                                /** offsetX */ 0,
                                                /** offsetY */ 0);

        auto BeginDraws = [&]()
        {
            t_CmdBuf.SetViewport(0, {viewport});
            t_CmdBuf.SetScissor(0, {scissor});
        };

        t_CmdBuf.Begin();
        t_CmdBuf.BeginLabel(DebugName());
        const bool bOcclusion = m_RecordedOcclusion && OcclusionActive();
        if (bOcclusion)
        {
            // Phase 0: what was visible last frame draws first
            t_CmdBuf.BeginLabel("Occlusion.Phase0");
            m_Occlusion->RecordFirstPhase(t_CmdBuf.GetHandle());
            t_CmdBuf.EndLabel();
        }

        t_CmdBuf.BeginRenderPass(*m_OffscreenFrameBuf, m_ClearValues);
        BeginDraws();
        RecordDraws(t_CmdBuf, *m_DrawCommands);
        t_CmdBuf.EndRenderPass();

        if (bOcclusion)
        {
            // Phase 1: test everything in view against the depth of the first draw, then draw
            // what it did not hide and was not drawn yet, over the same images
            t_CmdBuf.BeginLabel("Occlusion.Phase1");
            m_Occlusion->RecordSecondPhase(t_CmdBuf.GetHandle());
            t_CmdBuf.EndLabel();
            t_CmdBuf.BeginLoadRenderPass(*m_OffscreenFrameBuf);
            BeginDraws();
            RecordDraws(t_CmdBuf, *m_Occlusion->Draw2());
            t_CmdBuf.EndRenderPass();
        }

        t_CmdBuf.EndLabel();
        t_CmdBuf.End();
    }

    void OffscreenSubpass::CreateMeshDescriptorSet(GpuMesh& t_Mesh)
    {
        if (t_Mesh.Set == VK_NULL_HANDLE)
        {
            t_Mesh.Set = m_Program->AllocateSet(m_DescriptorPool);
            if (t_Mesh.Set == VK_NULL_HANDLE)
            {
                F_LOG_FATAL("Too many meshes: the descriptor pool of the G-buffer pass is full");
            }
        }

        m_Program->Write(t_Mesh.Set,
                         Engine::Bindings{.flingObject = *t_Mesh.Ubo,
                                          .flingFrame = *m_FrameUboBuffer,
                                          .flingWorlds = *m_WorldBuffer});
    }

    void OffscreenSubpass::PrepareAttachments()
    {
        assert(m_OffscreenFrameBuf == nullptr);

        VkExtent2D Extents = m_SwapChain->GetExtents();

        m_OffscreenFrameBuf = new FrameBuffer(m_Device, Extents.width, Extents.height);

        AttachmentCreateInfo attachmentInfo = {};

        // Six attachments (5 color, 1 depth). The size of a pixel is what this pass costs most: 28 bytes of color
        attachmentInfo.Width = Extents.width;
        attachmentInfo.Height = Extents.height;
        attachmentInfo.LayerCount = 1;
        attachmentInfo.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

        // Color attachments

        // Attachment 0: (World space) Positions. 32 bit: 16 bit steps are wider than a shadow texel a few units from
        // the origin
        attachmentInfo.Format = VK_FORMAT_R32G32B32A32_SFLOAT;
        m_OffscreenFrameBuf->AddAttachment(attachmentInfo);

        // Attachment 1: (World space) Normals
        attachmentInfo.Format = VK_FORMAT_R16G16B16A16_SFLOAT;
        m_OffscreenFrameBuf->AddAttachment(attachmentInfo);

        // Attachment 2: Albedo (color). The shaders write and read linear light; the image holds sRGB, which keeps
        // the dark colors apart
        attachmentInfo.Format = VK_FORMAT_R8G8B8A8_SRGB;
        m_OffscreenFrameBuf->AddAttachment(attachmentInfo);

        // Attachment 3: Metal (x) and roughness (y)
        attachmentInfo.Format = VK_FORMAT_R8G8B8A8_UNORM;
        m_OffscreenFrameBuf->AddAttachment(attachmentInfo);

        // Attachment 4: Emissive. A float format, because its light can be more than 1. The first has half the size,
        // and nearly every GPU can draw to it. Every GPU can draw to the second
        attachmentInfo.Format = GraphicsHelpers::FindSupportedFormat(
            {VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R16G16B16A16_SFLOAT},
            VK_IMAGE_TILING_OPTIMAL,
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
        m_OffscreenFrameBuf->AddAttachment(attachmentInfo);

        // Depth attachment
        // Find a suitable depth format
        VkFormat attDepthFormat;
        const PhysicalDevice* PhysDevice = m_Device->GetPhysicalDevice();
        assert(PhysDevice);

        PhysDevice->GetSupportedDepthFormat(&attDepthFormat);

        // Attachment 5: Depth
        attachmentInfo.Format = attDepthFormat;
        // Sampled, so that the occlusion culling pass can build a depth pyramid from it
        attachmentInfo.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        m_OffscreenFrameBuf->AddAttachment(attachmentInfo);

        // Create sampler to sample from the color attachments
        VK_CHECK_RESULT(m_OffscreenFrameBuf->CreateSampler(
            VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
        VK_CHECK_RESULT(m_OffscreenFrameBuf->CreateRenderPass());
        VK_CHECK_RESULT(m_OffscreenFrameBuf->CreateLoadRenderPass());
        F_LOG_TRACE("Offscreen render pass created...");

        // Before the pipelines: the passes that draw into the lit picture need its render pass
        m_Targets = std::make_unique<SceneTargets>(
            m_Device, attDepthFormat, m_OffscreenFrameBuf->GetAttachmentAtIndex(EmissiveAttachment)->GetFormat());
        ResizeTargets();

        // Create the descriptor pool for off screen things. Each mesh holds one set, so
        // MaxMeshSetsPerImage is also about how many meshes a scene can have
        static constexpr uint32 MaxMeshSetsPerImage = 5000;
        // Each mesh frees its set when it is destroyed (see ReleaseRetiredMeshResources)
        m_DescriptorPool = m_Program->CreatePool(MaxMeshSetsPerImage * m_SwapChain->GetImageViewCount(),
                                                 0,
                                                 VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT);
    }

    void OffscreenSubpass::CreateGraphicsPipeline()
    {
        assert(m_OffscreenFrameBuf);
        VkRenderPass RenderPass = m_OffscreenFrameBuf->GetRenderPassHandle();
        assert(RenderPass != VK_NULL_HANDLE);

        m_ShadowPass = std::make_unique<ShadowPass>(
            m_Device, ShadowResolution, PointShadowResolution, ShadowSetup::MaxPointShadows);
        m_Surfaces->SetRenderPasses(
            {.GBuffer = RenderPass, .Shadow = m_ShadowPass->GetRenderPass(), .Scene = m_Targets->GetScenePass()});
    }

    void OffscreenSubpass::ResizeTargets()
    {
        m_Targets->Resize({static_cast<uint32>(m_OffscreenFrameBuf->GetWidth()),
                           static_cast<uint32>(m_OffscreenFrameBuf->GetHeight())},
                          m_OffscreenFrameBuf->GetAttachmentAtIndex(DepthAttachment)->GetViewHandle(),
                          m_OffscreenFrameBuf->GetAttachmentAtIndex(EmissiveAttachment)->GetViewHandle());
    }

    void OffscreenSubpass::GatherPresentDependencies(std::vector<CommandBuffer*>& t_CmdBuffs,
                                                     std::vector<VkSemaphore>& t_Deps,
                                                     uint32 t_ActiveFrameIndex,
                                                     uint32 t_CurrentFrameInFlight)
    {
        // The upload goes first: it copies this frame's data, after the frame before has finished
        t_CmdBuffs.emplace_back(m_UploadCmd);
        t_CmdBuffs.emplace_back(m_OffscreenCmdBufs[FrameSync::Slot()]);
        // After the G-buffer pass, which blends the matrices of the meshes that move on the GPU
        if (m_ShadowCmd != nullptr)
        {
            t_CmdBuffs.emplace_back(m_ShadowCmd);
        }
        t_Deps.emplace_back(m_OffscreenSemaphores[t_CurrentFrameInFlight]);
    }

    void OffscreenSubpass::CleanUp()
    {
        assert(m_Device != nullptr);

        // Called after the device is idle, so nothing uses these now
        for (GpuMesh& Mesh : m_GpuMeshes)
        {
            RetireGpuMesh(Mesh);
        }
        m_GpuMeshes.clear();
        m_DrawOrder.clear();
        m_Materials.clear();
        m_Culler.Clear();
        m_Occlusion.reset();
        m_Proxies.Clear();
        m_ItemSlots.clear();
        ReleaseRetiredMeshResources(true);

        if (m_DescriptorPool != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorPool(m_Device->GetVkDevice(), m_DescriptorPool, nullptr);
            m_DescriptorPool = VK_NULL_HANDLE;
        }
    }

    void OffscreenSubpass::OnSwapchainResized()
    {
        const VkExtent2D NewSize = m_SwapChain->GetExtents();
        if (m_OffscreenFrameBuf)
        {
            m_OffscreenFrameBuf->ResizeAndRecreate(NewSize.width, NewSize.height);
            ResizeTargets();
            if (m_Occlusion)
            {
                // The depth image is new, so the pyramid is made again
                SetOcclusionDepth();
            }
            // The offscreen render pass is new. Rebuild the pipeline that uses it.
            CreateGraphicsPipeline();
        }

        // The old recordings use the old frame buffer and pipeline
        InvalidateCommandBuffers();
    }

    void OffscreenSubpass::ReleaseRetiredMeshResources(const bool t_All)
    {
        auto FreeSet = [this](const VkDescriptorSet t_Set)
        {
            if (m_DescriptorPool != VK_NULL_HANDLE)
            {
                VK_CHECK_RESULT(vkFreeDescriptorSets(m_Device->GetVkDevice(), m_DescriptorPool, 1, &t_Set));
            }
        };
        auto FreeBuffer = [](Buffer* t_Buffer)
        {
            delete t_Buffer;
        };
        if (t_All)
        {
            m_RetiredDescriptorSets.ReleaseAll(FreeSet);
            m_RetiredUniformBuffers.ReleaseAll(FreeBuffer);
        }
        else
        {
            m_RetiredDescriptorSets.Release(FreeSet);
            m_RetiredUniformBuffers.Release(FreeBuffer);
        }
    }
} // namespace Fling
