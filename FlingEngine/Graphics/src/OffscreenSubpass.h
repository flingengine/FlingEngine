#pragma once

#include "FlingMath.h"
#include "FrameSync.h"
#include "FrameUploader.h"
#include "Frustum.h"
#include "GpuMesh.h"
#include "MeshCuller.h"
#include "MeshProxyTable.h"
#include "OcclusionCuller.h"
#include "Subpass.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace Fling
{
    class CommandBuffer;
    class LogicalDevice;
    class FrameBuffer;
    class Swapchain;
    class FirstPersonCamera;

    class Buffer;

    /**
     * UBO for mesh data: the slot of the mesh, written once when the mesh is made. The std140 layout of
     * mrt.vert's UBO. The world matrix is in the world matrix buffer, by slot (m_WorldBuffer).
     */
    struct alignas(16) OffscreenUBO
    {
        uint32 Slot = 0;
        /** std140 rounds the block to 16 bytes */
        uint32 Padding[3] = {};
    };
    static_assert(offsetof(OffscreenUBO, Slot) == 0 && sizeof(OffscreenUBO) == 16);

    /** UBO for camera data. All meshes share one, written once per frame. */
    struct alignas(16) OffscreenCameraUBO
    {
        glm::mat4 Projection;
        glm::mat4 View;
    };
    static_assert(offsetof(OffscreenCameraUBO, View) == 64 && sizeof(OffscreenCameraUBO) == 128);

    // Uses the MRT shaders (mulitple render targets)
    class OffscreenSubpass : public Subpass
    {
    public:
        /** The index of the depth in GetOffscreenFrameBuffer, after the five color attachments. */
        static constexpr uint32 DepthAttachment = 5;

        OffscreenSubpass(const LogicalDevice* t_Dev,
                         const Swapchain* t_Swap,
                         FirstPersonCamera* t_Cam,
                         std::shared_ptr<Fling::Shader> t_Vert,
                         std::shared_ptr<Fling::Shader> t_Frag,
                         std::shared_ptr<Fling::Shader> t_HizDownsample = nullptr,
                         std::shared_ptr<Fling::Shader> t_HizCull = nullptr);

        virtual ~OffscreenSubpass();

        FrameBuffer* GetOffscreenFrameBuffer() const { return m_OffscreenFrameBuf; }

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveSwapImage,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override final;

        void PrepareAttachments() override final;

        const char* DebugName() const override { return "G-buffer"; }

        bool DrawsInFrameCommands() const override { return false; }

        void CreateGraphicsPipeline() override final;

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

        /** Record the indirect draws of every drawable slot, from t_Commands, with the pipeline already bound */
        void RecordDraws(CommandBuffer& t_CmdBuf, const Buffer& t_Commands);

        /** Make m_DrawCommands hold one command per slot. A new buffer makes the recordings out of date. */
        void EnsureDrawCommandCapacity();

        /** Write each slot's indirect draw for this frame: its index count, and 1 instance if visible, else 0 */
        void WriteDrawCommands();

        /** True if the pass records a draw for the mesh: the pass draws it and it has its GPU resources */
        static bool IsDrawable(const GpuMesh& t_Mesh)
        {
            return t_Mesh.Drawn && t_Mesh.MeshModel != nullptr && t_Mesh.Set != VK_NULL_HANDLE;
        }

        /**
         * Record an indirect draw for every drawable proxy, visible or not, into the given
         * command buffer. The recording changes only with the draw list, not with the camera.
         */
        void BuildOffscreenCommandBuffer(CommandBuffer& t_CmdBuf);

        /** Make each offscreen command buffer record again on its next use */
        inline void InvalidateCommandBuffers() { ++m_DrawListVersion; }

        /** Sends the data that the CPU makes each frame to the GPU buffers of this pass and of the occlusion passes */
        std::unique_ptr<FrameUploader> m_Uploader;

        /** The upload command buffer of the current frame, which goes first in the submission. Set by Draw. */
        CommandBuffer* m_UploadCmd = nullptr;

        // We need an offscreen semaphore for each possible frame in flight because the swap chain
        // presentation will depend on this command buffer being complete
        std::vector<VkSemaphore> m_OffscreenSemaphores;

        VkCommandPool m_CommandPool = VK_NULL_HANDLE;

        // Offscreen command buffers for populating the GBuffer
        std::vector<CommandBuffer*> m_OffscreenCmdBufs;

        FrameBuffer* m_OffscreenFrameBuf = nullptr;

        const FirstPersonCamera* m_Camera;

        VkDescriptorPool m_DescriptorPool = VK_NULL_HANDLE;

        /** Camera UBO that every mesh descriptor set points to. In GPU memory: m_Uploader writes it each frame. */
        Buffer* m_CameraUboBuffer = nullptr;

        /** Projection * view of this frame's camera UBO, for culling */
        glm::mat4 m_CameraViewProjection{1.0f};

        /**
         * One VkDrawIndexedIndirectCommand per proxy slot, which the recorded draws read. The
         * CPU writes the instance counts each frame (WriteDrawCommands), so culling a mesh or
         * bringing it back needs no new recording.
         */
        Buffer* m_DrawCommands = nullptr;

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
        Buffer* m_WorldBuffer = nullptr;
        size_t m_WorldCapacity = 0;

        /** @see SetOcclusionCulling */
        bool m_OcclusionCulling = true;

        /** The GPU occlusion passes. Null when the shaders were not given. */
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