#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_GOOGLE_cpp_style_line_directive : require

// The fragment shader of a transparent surface (#pragma fling transparent): it lights the pixel itself and blends it
// over what is behind. GeometrySubpass draws these after the deferred lighting. See Surface.vert.

#define LIGHT_SET 2
#include "Lighting/Scene.h"

layout(location = 0) in vec3 flingNormal;
layout(location = 1) in vec2 flingUV;
layout(location = 2) in vec3 flingColor;
layout(location = 3) in vec3 flingWorldPos;

// The same block as in Surface.vert
layout(set = 0, binding = 1) uniform FlingFrame
{
    mat4 projection;
    mat4 view;
    vec4 time;
    mat4 shadowViews[27];
} flingFrame;

// True on a CPU driver: see the loop counts in Lighting/Scene.h
layout(constant_id = 0) const bool CPU_DRIVER = false;

// Premultiplied: the color to add, and how much of what is behind it covers
layout(location = 0) out vec4 flingOutColor4;

#include "Surface/SurfaceInterface.h"

#pragma fling surface

void main()
{
    const SurfaceInput i =
        SurfaceInput(flingUV, flingWorldPos, normalize(flingNormal), flingColor, flingFrame.time.x);
    SurfaceOutput o = SurfaceOutput(vec3(1.0), i.Normal, 0.0, 0.5, vec3(0.0), 1.0);
    Surface(i, o);

    const float alpha = clamp(o.Alpha, 0.0, 1.0);
    // A clear surface still reflects: only the diffuse light fades with alpha
    const vec3 lit = ShadeScene(
        flingWorldPos,
        normalize(o.Normal),
        o.Albedo * alpha,
        mix(F0_NON_METAL.rrr, o.Albedo, o.Metal),
        o.Metal,
        o.Roughness,
        CPU_DRIVER);
    flingOutColor4 = vec4(lit + max(o.Emissive, vec3(0.0)), alpha);
}
