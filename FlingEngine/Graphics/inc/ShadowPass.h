#pragma once

#include "FlingTypes.h"
#include "FlingVulkan.h"

#include <vector>

namespace Fling
{
    class LogicalDevice;

    /**
     * The shadow maps: one layer of depth for each cascade of the sun, and six for each point light with a shadow.
     * The mesh pass draws into them, with the vertex shader of each surface, so a surface that moves its vertices
     * throws the shadow of the moved shape.
     */
    class ShadowPass
    {
    public:
        static constexpr VkFormat Format = VK_FORMAT_D32_SFLOAT;

        ShadowPass(const LogicalDevice* t_Device, uint32 t_CascadeSize, uint32 t_PointSize, uint32 t_PointCount);
        ~ShadowPass();
        ShadowPass(const ShadowPass&) = delete;
        ShadowPass& operator=(const ShadowPass&) = delete;

        VkRenderPass GetRenderPass() const { return m_RenderPass; }

        /**
         * Start the depth pass of one view: views 0 to CascadeCount - 1 are the cascades, then six for each point
         * light
         */
        void Begin(VkCommandBuffer t_Cmd, uint32 t_View) const;

        VkImageView GetCascadeView() const { return m_Cascades.View; }
        VkImageView GetPointView() const { return m_Points.View; }
        VkSampler GetSampler() const { return m_Sampler; }

    private:
        struct Map
        {
            VkImage Image = VK_NULL_HANDLE;
            VkDeviceMemory Memory = VK_NULL_HANDLE;
            /** All layers, for the lighting */
            VkImageView View = VK_NULL_HANDLE;
            std::vector<VkImageView> Layers;
            std::vector<VkFramebuffer> Frames;
            uint32 Size = 0;
        };

        void Make(Map& t_Map, uint32 t_Size, uint32 t_Layers) const;
        void Destroy(Map& t_Map) const;

        const LogicalDevice* m_Device;
        VkRenderPass m_RenderPass = VK_NULL_HANDLE;
        VkSampler m_Sampler = VK_NULL_HANDLE;
        Map m_Cascades;
        Map m_Points;
    };
} // namespace Fling
