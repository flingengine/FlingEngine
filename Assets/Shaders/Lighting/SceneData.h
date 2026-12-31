// The block that every pass that lights a surface reads, and the light clustering. The file that includes this says the
// descriptor set (LIGHT_SET) and, when its own bindings are in the same set, the first binding (LIGHT_BINDING).
// SceneLighting.cpp fills it, and writes each binding of the lights by its name.
#ifndef LIGHT_BINDING
#define LIGHT_BINDING 0
#endif

layout(std140, set = LIGHT_SET, binding = LIGHT_BINDING) uniform SceneData
{
    mat4 view;
    vec4 camPos;
    // x: near, y: far of the cluster slices, z: tan of half the vertical field of view, w: aspect ratio
    vec4 clusterParams;
    // x: width, y: height of the frame, in pixels
    vec4 screen;
    // x: directional lights, y: point lights, z: 1 to read the clusters, 0 to loop over every light
    uvec4 counts;
    // x: the directional light with the cascade shadows (-1: none), y: cascades
    ivec4 sun;
    // x: ambient strength, y: the last mip of the reflection map
    vec4 ambient;
    // Where each cascade ends, as a depth along the view axis
    vec4 cascadeSplits;
    // The size of one shadow texel of each cascade, in world units
    vec4 cascadeTexel;
    mat4 cascadeViewProjection[3];
    mat4 pointViewProjection[24];
    // The diffuse light of the sky as spherical harmonics (SphericalHarmonics.h)
    vec4 irradiance[9];
    DirLight dirLights[8];
} flingScene;
