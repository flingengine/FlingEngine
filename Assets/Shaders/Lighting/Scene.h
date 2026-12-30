// The lights of a frame and their shadows. The deferred pass and the transparent surfaces use the same code.
//
// A file that includes this sets LIGHT_SET, the descriptor set for it, and LIGHT_BINDING when the set also has other
// bindings. GeometrySubpass fills the buffers, and writes each binding by its name.

#ifndef LIGHT_BINDING
#define LIGHT_BINDING 0
#endif

#include "Deferred/LightingCalc.h"

layout(set = LIGHT_SET, binding = LIGHT_BINDING) uniform LightingData
{
    uint DirLightCount;
    uint PointLightCount;

    DirLight DirLights[8];
    PointLight PointLights[128];
} flingLights;

layout(set = LIGHT_SET, binding = LIGHT_BINDING + 1) uniform FlingCamera
{
    mat4 projection;
    mat4 modelview;
    vec4 camPos;
} flingCamera;

#include "Lighting/Shadows.h"

// The light that comes from all around (SkyLight)
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 5) uniform FlingSky
{
    // Spherical harmonics (SphericalHarmonics.h)
    vec4 irradiance[9];
    // x: ambient strength, y: the last mip of the reflection map
    vec4 ambient;
} flingSky;
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 6) uniform samplerCube flingReflectionMap;
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 7) uniform sampler2D flingBrdfTable;

vec3 Irradiance(vec3 n)
{
    // The cosine lobe is already in the coefficients (SphericalHarmonics::FromCubemap)
    vec3 sum = flingSky.irradiance[0].rgb + flingSky.irradiance[1].rgb * n.y + flingSky.irradiance[2].rgb * n.z +
               flingSky.irradiance[3].rgb * n.x + flingSky.irradiance[4].rgb * (n.x * n.y) +
               flingSky.irradiance[5].rgb * (n.y * n.z) + flingSky.irradiance[6].rgb * (3.0 * n.z * n.z - 1.0) +
               flingSky.irradiance[7].rgb * (n.x * n.z) + flingSky.irradiance[8].rgb * (n.x * n.x - n.y * n.y);
    return max(sum, vec3(0.0));
}

// The light of the sky, or of the ambient color in a level with no sky, that a surface reflects
vec3 AmbientLight(vec3 n, vec3 toCam, vec3 diffuseColor, vec3 specColor, float metal, float roughness)
{
    float NdotV = clamp(dot(n, toCam), 0.0, 1.0);
    vec3 F = specColor + (max(vec3(1.0 - roughness), specColor) - specColor) * pow(1.0 - NdotV, 5.0);
    vec3 diffuse = Irradiance(n) * diffuseColor * (1.0 - F) * (1.0 - metal);
    vec3 reflected = textureLod(flingReflectionMap, reflect(-toCam, n), roughness * flingSky.ambient.y).rgb;
    vec2 table = textureLod(flingBrdfTable, vec2(NdotV, roughness), 0.0).rg;
    return (diffuse + reflected * (specColor * table.x + table.y)) * flingSky.ambient.x;
}

/**
 * The light that a surface reflects toward the camera, from every light and from all around.
 *
 * @param diffuseColor  The color that scatters light. A transparent surface has less of it
 * @param specColor     The color of the highlights
 * @param cpuDriver     True on a CPU driver such as llvmpipe (VK_PHYSICAL_DEVICE_TYPE_CPU)
 */
vec3 ShadeScene(vec3 pos, vec3 normal, vec3 diffuseColor, vec3 specColor, float metal, float roughness, bool cpuDriver)
{
    // The loop counts. On a CPU driver only (cpuDriver), the min with a value only the GPU knows (the size of a
    // texture, never 0) changes nothing, but keeps the driver from compiling the shader again for each count:
    // llvmpipe's uniform inlining does that for loop bounds read from a uniform buffer, and its code for these two
    // loops reads a null pointer (a crash on CPU rendering). A GPU driver removes the branch when it specializes the
    // shader, so it pays nothing
    uint dirCount = flingLights.DirLightCount;
    uint pointCount = flingLights.PointLightCount;
    if (cpuDriver)
    {
        const uint NotInlined = uint(textureSize(flingCascadeMap, 0).x) + 128u;
        dirCount = min(dirCount, NotInlined);
        pointCount = min(pointCount, NotInlined);
    }

    vec3 total = AmbientLight(
        normal, normalize(flingCamera.camPos.xyz - pos), diffuseColor, specColor, metal, roughness);
    for (uint i = 0; i < dirCount; i++)
    {
        float reaches = int(i) == flingShadows.sun.x ? SunShadow(pos, normal) : 1.0;
        total += reaches * DirLightPBR(
            flingLights.DirLights[i],
            normal,
            pos,
            flingCamera.camPos.xyz,
            roughness,
            metal,
            diffuseColor,
            specColor);
    }

    for (uint i = 0; i < pointCount; i++)
    {
        const vec3 lightPos = flingLights.PointLights[i].Pos.xyz;
        // Only calculate lights that are in the range of this light
        if (length(lightPos - pos) < flingLights.PointLights[i].Range)
        {
            float reaches = 1.0;
            for (int k = 0; k < 4; ++k)
            {
                if (int(i) == flingShadows.pointLights[k])
                {
                    reaches = PointShadow(k, lightPos, pos, normal);
                }
            }
            total += reaches * CalculatePointLight(
                flingLights.PointLights[i],
                normal,
                pos,
                flingCamera.camPos.xyz,
                roughness,
                metal,
                diffuseColor,
                specColor);
        }
    }
    return total;
}
