// How much of the light of the sun and of the point lights reaches a point. ShadowPass draws the maps. Scene.h
// includes this after flingCamera: it reads the view matrix.

// See ShadowSetup.h for the sizes, and GeometrySubpass::UpdateShadowUBO
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 2) uniform ShadowData
{
    mat4 cascadeViewProjection[3];
    mat4 pointViewProjection[24];
    // The view depth where each cascade ends
    vec4 cascadeSplits;
    // The size of a texel of each cascade, in world units
    vec4 cascadeTexel;
    // x: the index of the directional light with shadows, or -1
    ivec4 sun;
    // The indices of the point lights with shadows, or -1
    ivec4 pointLights;
} flingShadows;

layout(set = LIGHT_SET, binding = LIGHT_BINDING + 3) uniform sampler2DArrayShadow flingCascadeMap;
layout(set = LIGHT_SET, binding = LIGHT_BINDING + 4) uniform sampler2DArrayShadow flingPointMap;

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

float SunShadow(vec3 pos, vec3 n)
{
    float viewDepth = -(flingCamera.modelview * vec4(pos, 1.0)).z;
    for (int i = 0; i < 3; ++i)
    {
        if (viewDepth < flingShadows.cascadeSplits[i])
        {
            // Moved off the surface by about a texel, so that a surface does not shadow itself
            vec3 moved = pos + n * flingShadows.cascadeTexel[i] * 1.5;
            vec4 clip = flingShadows.cascadeViewProjection[i] * vec4(moved, 1.0);
            return FilteredShadow(flingCascadeMap, clip.xy * 0.5 + 0.5, float(i), clip.z);
        }
    }
    return 1.0;
}

// which: the index in flingShadows.pointLights
float PointShadow(int which, vec3 lightPos, vec3 pos, vec3 n)
{
    vec3 from = pos - lightPos;
    vec3 size = abs(from);
    // The face of the cube that the point is in: +x, -x, +y, -y, +z, -z
    int face = size.x >= size.y && size.x >= size.z ? (from.x > 0.0 ? 0 : 1)
               : size.y >= size.z                   ? (from.y > 0.0 ? 2 : 3)
                                                    : (from.z > 0.0 ? 4 : 5);
    float texel = 2.0 * max(size.x, max(size.y, size.z)) / float(textureSize(flingPointMap, 0).x);
    int layer = which * 6 + face;
    vec4 clip = flingShadows.pointViewProjection[layer] * vec4(pos + n * texel * 2.0, 1.0);
    return FilteredShadow(flingPointMap, clip.xy / clip.w * 0.5 + 0.5, float(layer), clip.z / clip.w);
}
