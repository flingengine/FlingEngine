#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_GOOGLE_cpp_style_line_directive : require

// The vertex shader of every surface (Skills/shaders.md). The build, or a running development build, puts the
// text of a .surface file in the place of "#pragma fling surface". Names that start with "fling" are the engine's.

// Vertex bindings, see @Vertex.h
layout(location = 0) in vec3 flingPos;
layout(location = 1) in vec3 flingColor;
layout(location = 3) in vec3 flingNormal;
layout(location = 4) in vec2 flingUV;

// Per object data: the object's slot, written once when the object is made
layout(set = 0, binding = 0) uniform FlingObject
{
    uint slot;
} flingObject;

// Data shared by every object, written once per frame. The same block is in Surface.frag.
layout(set = 0, binding = 1) uniform FlingFrame
{
    mat4 projection;
    mat4 view;
    // x: the time of this frame in seconds, from the tick and the blend point
    vec4 time;
    // The cameras of the shadow maps (ShadowPass)
    mat4 shadowViews[27];
} flingFrame;

// Which camera a draw is for: 0 the game's, else shadowViews[view - 1]
layout(push_constant) uniform FlingPass
{
    uint view;
} flingPass;

// The world matrix of every object, by slot. The CPU writes the matrix of an object that is
// still, or when the GPU blend is off; the cull compute shader writes the matrix of an object that
// moves between two ticks (Occlusion/cull.comp), before this shader runs.
layout(std430, set = 0, binding = 2) readonly buffer FlingWorlds
{
    mat4 worlds[];
} flingWorlds;

layout(location = 0) out vec3 flingOutNormal;
layout(location = 1) out vec2 flingOutUV;
layout(location = 2) out vec3 flingOutColor;
layout(location = 3) out vec3 flingOutWorldPos;

out gl_PerVertex
{
    vec4 gl_Position;
};

/** What Vertex can read. Everything is in world space, before the surface moves the vertex. */
struct VertexInput
{
    vec3 WorldPos;
    vec3 Normal;
    vec2 UV;
    vec3 Color;
    // Seconds. It stops when the simulation stops
    float Time;
};

/** What Vertex can change */
struct VertexOutput
{
    // How far to move the vertex. Its length is limited to #pragma fling max_offset
    vec3 WorldOffset;
    // The normal for the light. It starts as the normal of the vertex that did not move
    vec3 Normal;
};

#pragma fling surface

#if FLING_HAS_VERTEX
// Culling uses the box of the mesh, grown by the limit, so no vertex may leave that box
vec3 FlingLimitOffset(const vec3 offset)
{
    const float len = length(offset);
    if (isnan(len) || isinf(len))
    {
        return vec3(0.0);
    }
    return len > FLING_MAX_OFFSET ? offset * (FLING_MAX_OFFSET / len) : offset;
}
#endif

void main()
{
    // GL UV Coords to Vulkan coord space
    flingOutUV = flingUV;
    flingOutUV.t = 1.0 - flingOutUV.t;

    // Currently just vertex color
    flingOutColor = flingColor;

    const mat4 model = flingWorlds.worlds[flingObject.slot];
    flingOutWorldPos = (model * vec4(flingPos, 1.0)).rgb;
    flingOutNormal = mat3(model) * normalize(flingNormal);

#if FLING_HAS_VERTEX
    VertexOutput moved = VertexOutput(vec3(0.0), flingOutNormal);
    Vertex(VertexInput(flingOutWorldPos, flingOutNormal, flingOutUV, flingOutColor, flingFrame.time.x), moved);
    flingOutWorldPos += FlingLimitOffset(moved.WorldOffset);
    flingOutNormal = moved.Normal;
#endif

    gl_Position = flingPass.view == 0u
                      ? flingFrame.projection * flingFrame.view * vec4(flingOutWorldPos, 1.0)
                      : flingFrame.shadowViews[flingPass.view - 1u] * vec4(flingOutWorldPos, 1.0);
}
