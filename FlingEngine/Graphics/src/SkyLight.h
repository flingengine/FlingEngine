#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"
#include "FlingVulkan.h"
#include "SphericalHarmonics.h"

namespace Fling
{
    class Cubemap;
    class LogicalDevice;

    /**
     * The light that comes from all around, for Lighting/Scene.h: the diffuse part as spherical harmonics, the sky
     * blurred by roughness for reflections, and the table of the split sum. Made once, from the sky or from one color.
     */
    class SkyLight
    {
    public:
        /** The last mip of the reflection map, which is for a roughness of 1 */
        static constexpr uint32 ReflectionMips = 6;

        /**
         * @param t_Sky    The skybox. Null: the light has one color everywhere
         * @param t_Color  That color, in linear light
         */
        SkyLight(const LogicalDevice* t_Device, const Cubemap* t_Sky, const glm::vec3& t_Color);
        ~SkyLight();
        SkyLight(const SkyLight&) = delete;
        SkyLight& operator=(const SkyLight&) = delete;

        const SphericalHarmonics& GetIrradiance() const { return m_Irradiance; }
        VkImageView GetReflectionView() const { return m_Reflection.View; }
        VkImageView GetBrdfTableView() const { return m_BrdfTable.View; }
        VkSampler GetSampler() const { return m_Sampler; }

    private:
        struct Image
        {
            VkImage Handle = VK_NULL_HANDLE;
            VkDeviceMemory Memory = VK_NULL_HANDLE;
            VkImageView View = VK_NULL_HANDLE;
        };

        const LogicalDevice* m_Device;
        SphericalHarmonics m_Irradiance;
        Image m_Reflection;
        Image m_BrdfTable;
        VkSampler m_Sampler = VK_NULL_HANDLE;
    };
} // namespace Fling
