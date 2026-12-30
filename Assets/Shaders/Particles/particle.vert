#version 450

// One camera facing square for each particle (ParticleSim.h makes the particles).

struct Particle
{
    // xyz: center, w: half of the width
    vec4 PosSize;
    vec4 Color;
    // rgb: the light it gives by itself, a: how far from a surface it starts to fade
    vec4 Emissive;
};

layout(std430, set = 0, binding = 0) readonly buffer Particles { Particle particles[]; };

layout(std140, set = 0, binding = 1) uniform View
{
    mat4 view;
    mat4 projection;
} camera;

layout(location = 0) out vec2 outCorner;
layout(location = 1) out vec4 outColor;
layout(location = 2) out vec4 outEmissive;
layout(location = 3) out float outViewDepth;

out gl_PerVertex
{
    vec4 gl_Position;
};

void main()
{
    const Particle p = particles[gl_InstanceIndex];
    // Two triangles
    const vec2 corners[6] =
        vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
    outCorner = corners[gl_VertexIndex];
    vec4 viewPos = camera.view * vec4(p.PosSize.xyz, 1.0);
    viewPos.xy += outCorner * p.PosSize.w;
    outViewDepth = -viewPos.z;
    outColor = p.Color;
    outEmissive = p.Emissive;
    gl_Position = camera.projection * viewPos;
}
