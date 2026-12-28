// Everything that lights a surface: the lights, their shadows and the light of the sky. A pass includes this with
// LIGHT_SET set to the descriptor set for it. The deferred pass and transparent surfaces use the same code.

#include "Brdf.h"
#include "Clusters.h"
#include "SceneData.h"

layout(std430, set = LIGHT_SET, binding = LIGHT_BINDING + 1) readonly buffer flingPointLights { PointLight pointLights[]; };
layout(std430, set = LIGHT_SET, binding = LIGHT_BINDING + 2) readonly buffer flingClusters { uint clusterData[]; };
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 3) uniform sampler2DArrayShadow flingCascadeMap;
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 4) uniform sampler2DArrayShadow flingPointMap;
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 5) uniform samplerCube flingReflectionMap;
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 6) uniform sampler2D flingBrdfTable;

// The part of the light that reaches a point, from 0 (in shadow) to 1: 3x3 samples, each filtered by the sampler
float FilteredShadow(sampler2DArrayShadow map, vec2 uv, float layer, float depth)
{
    vec2 texel = 1.0 / vec2(textureSize(map, 0).xy);
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            sum += texture(map, vec4(uv + vec2(x, y) * texel, layer, depth));
        }
    }
    return sum / 9.0;
}

float SunShadow(vec3 pos, vec3 n, float viewDepth)
{
    for (int i = 0; i < flingScene.sun.y; ++i)
    {
        if (viewDepth < flingScene.cascadeSplits[i])
        {
            // Moved off the surface by about a texel, so that a surface does not shadow itself
            vec3 moved = pos + n * flingScene.cascadeTexel[i] * 1.5;
            vec4 clip = flingScene.cascadeViewProjection[i] * vec4(moved, 1.0);
            return FilteredShadow(flingCascadeMap, clip.xy * 0.5 + 0.5, float(i), clip.z);
        }
    }
    return 1.0;
}

float PointShadow(PointLight light, vec3 pos, vec3 n)
{
    vec3 from = pos - light.Pos.xyz;
    vec3 size = abs(from);
    // The face of the cube that the point is in: +x, -x, +y, -y, +z, -z
    int face = size.x >= size.y && size.x >= size.z ? (from.x > 0.0 ? 0 : 1)
               : size.y >= size.z                   ? (from.y > 0.0 ? 2 : 3)
                                                    : (from.z > 0.0 ? 4 : 5);
    float texel = 2.0 * max(size.x, max(size.y, size.z)) / float(textureSize(flingPointMap, 0).x);
    int layer = light.ShadowLayer + face;
    vec4 clip = flingScene.pointViewProjection[layer] * vec4(pos + n * texel * 2.0, 1.0);
    return FilteredShadow(flingPointMap, clip.xy / clip.w * 0.5 + 0.5, float(layer), clip.z / clip.w);
}

vec3 Irradiance(vec3 n)
{
    // The cosine lobe is already in the coefficients (SphericalHarmonics::FromCubemap)
    vec3 sum = flingScene.irradiance[0].rgb + flingScene.irradiance[1].rgb * n.y + flingScene.irradiance[2].rgb * n.z +
               flingScene.irradiance[3].rgb * n.x + flingScene.irradiance[4].rgb * (n.x * n.y) +
               flingScene.irradiance[5].rgb * (n.y * n.z) + flingScene.irradiance[6].rgb * (3.0 * n.z * n.z - 1.0) +
               flingScene.irradiance[7].rgb * (n.x * n.z) + flingScene.irradiance[8].rgb * (n.x * n.x - n.y * n.y);
    return max(sum, vec3(0.0));
}

// The light that comes from all around: the sky, or the ambient color of a level with no sky
Lit AmbientLight(vec3 n, vec3 toCam, vec3 albedo, float metal, float roughness)
{
    vec3 f0 = mix(vec3(F0_NON_METAL), albedo, metal);
    float NdotV = clamp(dot(n, toCam), 0.0, 1.0);
    vec3 F = f0 + (max(vec3(1.0 - roughness), f0) - f0) * pow(1.0 - NdotV, 5.0);
    vec3 diffuse = Irradiance(n) * albedo * (1.0 - F) * (1.0 - metal);
    vec3 reflected = textureLod(flingReflectionMap, reflect(-toCam, n), roughness * flingScene.ambient.y).rgb;
    vec2 table = textureLod(flingBrdfTable, vec2(NdotV, roughness), 0.0).rg;
    vec3 specular = reflected * (f0 * table.x + table.y);
    return Lit(diffuse * flingScene.ambient.x, specular * flingScene.ambient.x);
}

// All the light that a surface reflects toward the camera
Lit ShadeSurface(vec3 pos, vec3 n, vec3 albedo, float metal, float roughness, vec2 pixel, bool cpuDriver)
{
    vec3 toCam = normalize(flingScene.camPos.xyz - pos);
    float viewDepth = -(flingScene.view * vec4(pos, 1.0)).z;
    Lit total = AmbientLight(n, toCam, albedo, metal, roughness);

    // The loop counts. On a CPU driver only (cpuDriver), the min with a value only the GPU knows (the size of a
    // texture, never 0) changes nothing, but keeps the driver from compiling the shader again for each count:
    // llvmpipe's uniform inlining does that for loop bounds read from a uniform buffer, and its code for such a loop
    // can read a null pointer (a crash on CPU rendering)
    uint dirCount = flingScene.counts.x;
    uint pointCount = flingScene.counts.y;
    bool clustered = flingScene.counts.z != 0u;
    uint first = 0u;
    if (clustered)
    {
        vec2 tile = clamp(pixel / flingScene.screen.xy, vec2(0.0), vec2(0.999999)) * vec2(CLUSTER_X, CLUSTER_Y);
        float slice = log(max(viewDepth, flingScene.clusterParams.x) / flingScene.clusterParams.x) /
                      log(flingScene.clusterParams.y / flingScene.clusterParams.x) * float(CLUSTER_Z);
        uint z = uint(clamp(slice, 0.0, float(CLUSTER_Z - 1)));
        first = ((z * CLUSTER_Y + uint(tile.y)) * CLUSTER_X + uint(tile.x)) * CLUSTER_STRIDE;
        pointCount = clusterData[first];
    }
    if (cpuDriver)
    {
        uint notInlined = uint(textureSize(flingBrdfTable, 0).x) + 1024u;
        dirCount = min(dirCount, notInlined);
        pointCount = min(pointCount, notInlined);
    }

    for (uint i = 0; i < dirCount; i++)
    {
        DirLight light = flingScene.dirLights[i];
        vec3 toLight = normalize(-light.Direction.rgb);
        Lit lit = ShadeDirection(
            n, toLight, toCam, albedo, metal, roughness, light.DiffuseColor.rgb * light.Intensity);
        float reaches = int(i) == flingScene.sun.x ? SunShadow(pos, n, viewDepth) : 1.0;
        total.diffuse += lit.diffuse * reaches;
        total.specular += lit.specular * reaches;
    }

    for (uint i = 0; i < pointCount; i++)
    {
        PointLight light = pointLights[clustered ? clusterData[first + 1u + i] : i];
        vec3 toLight = light.Pos.xyz - pos;
        float dist = length(toLight);
        // Only calculate lights that are in the range of this light
        if (dist < light.Range)
        {
            vec3 radiance = light.Color.rgb * light.Intensity * Attenuate(light.Range, dist);
            if (light.ShadowLayer >= 0)
            {
                radiance *= PointShadow(light, pos, n);
            }
            Lit lit = ShadeDirection(n, toLight / dist, toCam, albedo, metal, roughness, radiance);
            total.diffuse += lit.diffuse;
            total.specular += lit.specular;
        }
    }
    return total;
}
