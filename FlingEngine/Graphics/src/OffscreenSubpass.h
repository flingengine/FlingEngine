#pragma once

#include "FlingMath.h"
#include "FrameSync.h"
#include "FrameUploader.h"
#include "Frustum.h"
#include "GpuMesh.h"
#include "MeshCuller.h"
#include "MeshProxyTable.h"
#include "OcclusionCuller.h"
#include "SceneTargets.h"
#include "Shaders/Materials/Default.h"
#include "ShadowPass.h"
#include "ShadowSetup.h"
#include "Subpass.h"
#include "SurfaceLibrary.h"

#include <map>
#include <memory>
#include <vector>

namespace Fling
{
    class CommandBuffer;
    class LogicalDevice;
    class FrameBuffer;
    class Swapchain;
    class FirstPersonCamera;

    class ShaderReloader;

    /** One mesh with a transparent surface in this frame, which GeometrySubpass draws */
    struct TransparentDraw
    {
        const Surface* Look = nullptr;
        /** Set 0, and set 1 of the material (null when it has none) */
        VkDescriptorSet MeshSet = VK_NULL_HANDLE;
        VkDescriptorSet MaterialSet = VK_NULL_HANDLE;
        Model* Mesh = nullptr;
        glm::vec3 Center{0.0f};
        uint64 Key = 0;
    };

    /**
     * Draws the meshes into the G-buffer. Each mesh is drawn with the surface of its material (Skills/shaders.md).
     * Every surface has the same descriptor set 0, which this pass makes for each mesh, and a set 1 with the values
     * and textures of the material (GpuMaterial).
     */
    class OffscreenSubpass : public Subpass
    {
    public:
        /**
         * @param t_Program   The program of the default surface
         * @param t_Reloader  Compiles the shaders, surfaces and materials that change. Null: nothing is watched
         */
        OffscreenSubpass(const LogicalDevice* t_Dev,
                         const Swapchain* t_Swap,
                         FirstPersonCamera* t_Cam,
                         std::shared_ptr<ShaderProgram> t_Program,
                         ShaderReloader* t_Reloader = nullptr);

        virtual ~OffscreenSubpass();

        FrameBuffer* GetOffscreenFrameBuffer() const { return m_OffscreenFrameBuf; }

        /** The image of the lit picture, which the later passes draw into. It resizes with the G-buffer */
        const SceneTargets& GetTargets() const { return *m_Targets; }

        RenderStage Stage() const override { return RenderStage::Prepare; }

        /** The meshes with a transparent surface that are in view. Made in Draw */
        const std::vector<TransparentDraw>& GetTransparents() const { return m_Transparents; }

        const ShadowPass& GetShadowPass() const { return *m_ShadowPass; }

        /** The shadows of this frame. Made in Draw */
        const ShadowSetup& GetShadows() const { return m_Shadows; }

        /** RunSettings::Shadows, from the next frame on */
        void SetShadows(const bool t_On) { m_ShadowsOn = t_On; }

        /** The index of the image with SurfaceOutput.Emissive in the offscreen frame buffer */
        static constexpr uint32 EmissiveAttachment = 4;
        static constexpr uint32 DepthAttachment = 5;

        /**
         * The lights that the emissive meshes of this frame throw (EmissiveLight), without those that reach nothing
         * in the view. Made in Draw.
         */
        const std::vector<PointLight>& GetEmissiveLights() const { return m_EmissiveLights; }

        /** True when a mesh of the scene has a surface that can give light (Surface::HasEmissive), in view or not */
        bool HasEmissive() const { return m_HasEmissive; }

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveSwapImage,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override final;

        void PrepareAttachments() override final;

        const char* DebugName() const override { return "G-buffer"; }

        bool DrawsInFrameCommands() const override { return false; }

        void CreateGraphicsPipeline() override final;

        void GatherPrograms(std::vector<const ProgramDesc*>& t_Out) const override final;

        bool OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError) override final;

        void GatherPresentDependencies(std::vector<CommandBuffer*>& t_CmdBuffs,
                                       std::vector<VkSemaphore>& t_Deps,
                                       uint32 t_ActiveFrameIndex,
                                       uint32 t_CurrentFrameInFlight) override final;

        void CleanUp() override final;

        virtual void OnSwapchainResized() override final;

        /**
         * Frustum culling on or off (RunSettings::FrustumCulling). On: a mesh whose bounds are
         * outside the camera's view is not drawn and its uniform buffer is not written. Takes
         * effect on the next Draw. The pass holds the renderer's only copy: VulkanApp passes the
         * value on, and Engine::Present sets it before every frame from RunControls.
         */
        void SetFrustumCulling(const bool t_On) { m_FrustumCulling = t_On; }

        /**
         * Occlusion culling on or off (RunSettings::OcclusionCulling). Takes effect on the next
         * Draw. The pass turns it off by itself when it cannot run (see OcclusionCuller).
         */
        void SetOcclusionCulling(const bool t_On) { m_OcclusionCulling = t_On; }

        /**
         * Blend the meshes that move between two ticks on the GPU (on) or on the CPU (off). On needs
         * the occlusion culling pass to run: with that off, or not supported, the CPU blends. Takes
         * effect on the next Draw. See Plans/gpu-blend.md.
         */
        void SetGpuBlend(const bool t_On) { m_GpuBlend = t_On; }

        /**
         * Debug only: read the GPU's counts of hidden and out of view meshes back to the CPU. Off by
         * default, since a readback costs time. Off: GetCullStats holds only what the CPU counted.
         */
        void SetGpuCullStats(const bool t_On) { m_ReadGpuCullStats = t_On; }

        /** What the last Draw drew and culled. */
        CullStats GetCullStats() const
        {
            CullStats Stats = m_Culler.Stats();
            Stats.Occluded = m_OccludedCount;
            // The meshes that the GPU tested for the view are counted by it, one frame late
            Stats.Culled += m_GpuFrustumCulled;
            return Stats;
        }

    private:
        /**
         * Match the proxies to the snapshot: release the resources of meshes that are
         * gone, and make them for new meshes and meshes whose paths changed.
         */
        void SyncProxies(const RenderSnapshot& t_Snapshot);

        /** Retire the resources of one proxy. ReleaseRetiredMeshResources frees them when the frames that used them are
         * done. */
        void RetireGpuMesh(GpuMesh& t_Mesh);

        /**
         * Free the descriptor sets and UBOs of destroyed meshes whose frames are finished on the GPU
         * (t_All: free all of them, the device is idle)
         */
        void ReleaseRetiredMeshResources(bool t_All = false);

        /** The GPU side of a material, made the first time */
        GpuMaterial* GetGpuMaterial(const Material& t_Material);

        /** Send the changes of the materials and their surfaces to the GPU, and update the bounds that they grow */
        void UpdateMaterials();

        /** Give the culler the bounds of a mesh, and how far its surface can move a vertex */
        void SetCullBounds(uint32 t_Slot);

        /**
         * Make m_DrawOrder: every drawable slot, by surface (the default surface first, then by path), then by slot.
         * Also sets m_HasEmissive.
         */
        void SortDraws();

        void CreateMeshDescriptorSet(GpuMesh& t_Mesh);

        /** Write the UBO of each mesh whose world matrix changed since its last upload */
        void UpdateMeshUniformBuffers(const RenderSnapshot& t_Snapshot);

        /** Make m_Worlds: the world matrix of each item of the snapshot this frame */
        void ResolveWorlds(const RenderSnapshot& t_Snapshot);

        /**
         * Find the meshes in the camera's view (m_Culler), from this frame's camera and the
         * snapshot's world matrices. A change of the visible set does not record again.
         */
        void CullMeshes(const RenderSnapshot& t_Snapshot);

        /** Give the image of the lit picture the size of the G-buffer */
        void ResizeTargets();

        /** Make m_Shadows: which lights cast, and their cameras */
        void MakeShadows(const RenderSnapshot& t_Snapshot);

        /** Draw the shadow maps into the frame's command buffer, after the meshes have their matrices */
        void RecordShadows(CommandBuffer& t_CmdBuf, const RenderSnapshot& t_Snapshot);

        /** Make m_Transparents */
        void GatherTransparents(const RenderSnapshot& t_Snapshot);

        /** True if the mesh has what a draw of it needs */
        static bool HasResources(const GpuMesh& t_Mesh)
        {
            // A model that did not load, or that has no triangle, has no buffers
            return t_Mesh.Drawn && t_Mesh.MeshModel != nullptr && t_Mesh.MeshModel->GetVertexBuffer() != nullptr &&
                   t_Mesh.Shading != nullptr && t_Mesh.Set != VK_NULL_HANDLE;
        }

        /** Make m_EmissiveLights and m_LightReach */
        void MakeEmissiveLights(const RenderSnapshot& t_Snapshot);

        /** True if this frame blends the moving meshes on the GPU (the setting is on and the cull pass runs) */
        bool GpuBlendActive() const { return m_GpuBlend && OcclusionActive(); }

        /** Make m_WorldBuffer hold t_Slots matrices. A new buffer keeps the old contents and is written into every set.
         */
        void EnsureWorldCapacity(size_t t_Slots);

        /** True if this frame runs the occlusion passes (the setting is on and the device can) */
        bool OcclusionActive() const { return m_OcclusionCulling && m_Occlusion && m_Occlusion->IsSupported(); }

        /** Point the occlusion passes at the depth image of the frame buffer, and make the pyramid for its size */
        void SetOcclusionDepth();

        /** Write each slot's data for the cull shader (m_Occlusion), from the snapshot and the frustum test */
        void WriteOcclusionSlots(const RenderSnapshot& t_Snapshot);

        /** Record the indirect draws of m_DrawOrder, from t_Commands. Binds each surface once. */
        void RecordDraws(CommandBuffer& t_CmdBuf, const Buffer& t_Commands);

        /** Make m_DrawCommands hold one command per slot. A new buffer makes the recordings out of date. */
        void EnsureDrawCommandCapacity();

        /** Write each slot's indirect draw for this frame: its index count, and 1 instance if visible, else 0 */
        void WriteDrawCommands();

        /** True if the pass records a G-buffer draw for the mesh: it has its GPU resources and is opaque */
        static bool IsDrawable(const GpuMesh& t_Mesh)
        {
            return HasResources(t_Mesh) && !t_Mesh.Shading->GetSurface()->Transparent;
        }

        /**
         * Record an indirect draw for every drawable proxy, visible or not, into the given
         * command buffer. The recording changes only with the draw list, not with the camera.
         */
        void BuildOffscreenCommandBuffer(CommandBuffer& t_CmdBuf);

        /** Make each offscreen command buffer record again on its next use */
        inline void InvalidateCommandBuffers() { ++m_DrawListVersion; }

        std::unique_ptr<SceneTargets> m_Targets;
        std::unique_ptr<ShadowPass> m_ShadowPass;
        ShadowSetup m_Shadows;
        bool m_ShadowsOn = true;
        std::vector<TransparentDraw> m_Transparents;

        /** Sends the data that the CPU makes each frame to the GPU buffers of this pass and of the occlusion passes */
        std::unique_ptr<FrameUploader> m_Uploader;

        /** The upload command buffer of the current frame, which goes first in the submission. Set by Draw. */
        CommandBuffer* m_UploadCmd = nullptr;

        /** The shadow maps of this frame, recorded each frame. Null when no light casts */
        CommandBuffer* m_ShadowCmd = nullptr;
        std::vector<CommandBuffer*> m_ShadowCmdBufs;

        // We need an offscreen semaphore for each possible frame in flight because the swap chain
        // presentation will depend on this command buffer being complete
        std::vector<VkSemaphore> m_OffscreenSemaphores;

        VkCommandPool m_CommandPool = VK_NULL_HANDLE;

        // Offscreen command buffers for populating the GBuffer
        std::vector<CommandBuffer*> m_OffscreenCmdBufs;

        FrameBuffer* m_OffscreenFrameBuf = nullptr;

        const FirstPersonCamera* m_Camera;

        VkDescriptorPool m_DescriptorPool = VK_NULL_HANDLE;

        /** The camera and the time, which every mesh descriptor set points to. In GPU memory: m_Uploader writes it each
         * frame. */
        TypedBuffer<Shaders::Materials::Default::FlingFrame>* m_FrameUboBuffer = nullptr;

        /** Projection * view of this frame, for culling */
        glm::mat4 m_CameraViewProjection{1.0f};

        /**
         * One VkDrawIndexedIndirectCommand per proxy slot, which the recorded draws read. The
         * CPU writes the instance counts each frame (WriteDrawCommands), so culling a mesh or
         * bringing it back needs no new recording.
         */
        OcclusionCuller::DrawBuffer* m_DrawCommands = nullptr;

        /** The number of commands m_DrawCommands holds */
        size_t m_DrawCommandCapacity = 0;

        /**
         * Goes up by one each time the draw list changes. A command buffer records
         * again only when its recorded version is different from this value.
         */
        uint64 m_DrawListVersion = 1;

        /** The m_DrawListVersion that each offscreen command buffer holds. 0 means not recorded. */
        std::vector<uint64> m_RecordedDrawListVersions;

        /** One proxy for each mesh in the snapshot */
        MeshProxyTable m_Proxies;

        /** The GPU side of each proxy, indexed by slot */
        std::vector<GpuMesh> m_GpuMeshes;

        std::unique_ptr<SurfaceLibrary> m_Surfaces;

        /** One for each material of a mesh, by the id of the .mat file */
        std::map<AssetId, std::unique_ptr<GpuMaterial>> m_Materials;

        /** Null when no files are watched */
        ShaderReloader* m_Reloader;

        /** @see SortDraws */
        std::vector<uint32> m_DrawOrder;

        /** @see GetEmissiveLights */
        std::vector<PointLight> m_EmissiveLights;

        /** The farthest that the light of a material in use goes from its mesh */
        float m_LightReach = 0.0f;

        /** @see HasEmissive */
        bool m_HasEmissive = false;

        /** The farthest that a surface in use moves a vertex */
        float m_MaxOffset = 0.0f;

        /** The proxy slot of each snapshot mesh, from the last SyncProxies */
        std::vector<uint32> m_ItemSlots;

        /** The world matrix of each snapshot item this frame (ResolveWorlds), in the order of the items */
        std::vector<glm::mat4> m_Worlds;

        /** Which slots are in the camera's view, indexed by slot like m_GpuMeshes */
        MeshCuller m_Culler;

        /** @see SetFrustumCulling */
        bool m_FrustumCulling = true;
        bool m_GpuBlend = true;
        /** @see SetGpuCullStats */
        bool m_ReadGpuCullStats = false;

        /** The view volume of the last CullMeshes */
        Frustum m_View;

        /**
         * The world matrix of every slot (a mat4 each), read by the vertex shader and the cull shader. In GPU
         * memory: the cull shader writes the matrices of the meshes that move, and m_Uploader the others.
         */
        OcclusionCuller::WorldBuffer* m_WorldBuffer = nullptr;
        size_t m_WorldCapacity = 0;

        /** @see SetOcclusionCulling */
        bool m_OcclusionCulling = true;

        /** The GPU occlusion passes */
        std::unique_ptr<OcclusionCuller> m_Occlusion;

        /** Whether the recordings hold the two phase draw (OcclusionActive when they were made) */
        bool m_RecordedOcclusion = false;

        /** Whether the recordings hold timestamps (GpuProfiler::IsOn when they were made) */
        bool m_RecordedGpuTimes = false;

        /** Meshes the GPU found hidden in the previous frame */
        uint32 m_OccludedCount = 0;

        /** The meshes that the GPU found outside the view in the previous frame (the ones that move between ticks) */
        uint32 m_GpuFrustumCulled = 0;

        /**
         * Descriptor sets of meshes that are gone. A frame in flight can still use them, so they are
         * freed when the frames up to the one that retired them are done.
         */
        RetireList<VkDescriptorSet> m_RetiredDescriptorSets;

        /**
         * UBOs of destroyed meshes, and buffers that were replaced by a larger one. Freed at the
         * same time as m_RetiredDescriptorSets.
         */
        RetireList<Buffer*> m_RetiredUniformBuffers;
    };
} // namespace Fling
