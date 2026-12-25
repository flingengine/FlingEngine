#pragma once

#include "Buffer.h"
#include "FlingVulkan.h"
#include "FrameSync.h"
#include "Material.h"
#include "SurfaceLibrary.h"

#include <memory>

namespace Fling
{
    class FrameUploader;

    /**
     * The GPU side of one Material: descriptor set 1 of its surface, with its parameters and textures. All meshes with
     * the material use it. Main (render) thread only.
     */
    class GpuMaterial
    {
    public:
        GpuMaterial(const Material* t_Material, VkDevice t_Device) : m_Material(t_Material), m_Device(t_Device) {}
        ~GpuMaterial();
        GpuMaterial(const GpuMaterial&) = delete;
        GpuMaterial& operator=(const GpuMaterial&) = delete;

        /**
         * Follow the changes of the material and of its surface. Call it at the start of each frame.
         *
         * @return True when the set, the pipeline or the bounds are new, so command buffers must be recorded again
         */
        bool Update(SurfaceLibrary& t_Surfaces, FrameUploader& t_Uploader);

        /** Never null after the first Update */
        const Surface* GetSurface() const { return m_Surface; }

        /** Set 1, or null when the surface has no parameters and no textures */
        VkDescriptorSet GetSet() const { return m_Set; }

    private:
        /** Make the set and the parameter buffer for the current surface and textures */
        void MakeSet();
        void UploadParams(FrameUploader& t_Uploader);
        VkDescriptorImageInfo TextureFor(StringView t_Name) const;

        const Material* m_Material;
        VkDevice m_Device;
        const Surface* m_Surface = nullptr;
        uint32 m_SurfaceVersion = 0;
        uint32 m_BindingVersion = 0;
        uint32 m_ParamVersion = 0;

        VkDescriptorPool m_Pool = VK_NULL_HANDLE;
        VkDescriptorSet m_Set = VK_NULL_HANDLE;
        std::unique_ptr<Buffer> m_Params;
        /** What the log says is wrong with the values, so that it says it once */
        String m_Problems;

        RetireList<VkDescriptorPool> m_RetiredPools;
        RetireList<std::unique_ptr<Buffer>> m_RetiredBuffers;
    };
} // namespace Fling
