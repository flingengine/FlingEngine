#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_GOOGLE_cpp_style_line_directive : require

// The fragment shader of every surface: it writes the G-buffer. See Surface.vert.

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

// The G-buffer
layout(location = 0) out vec4 flingOutPosition;
layout(location = 1) out vec4 flingOutNormal;
layout(location = 2) out vec4 flingOutAlbedo;
// x: metal, y: roughness
layout(location = 3) out vec4 flingOutMetalRoughness;
layout(location = 4) out vec4 flingOutEmissive;

#include "Surface/SurfaceInterface.h"

#pragma fling surface

void main()
{
    const SurfaceInput i =
        SurfaceInput(flingUV, flingWorldPos, normalize(flingNormal), flingColor, flingFrame.time.x);
    SurfaceOutput o = SurfaceOutput(vec3(1.0), i.Normal, 0.0, 0.5, vec3(0.0), 1.0);
    Surface(i, o);
#ifdef FLING_ALPHA_CUTOFF
    // #pragma fling alpha_cutoff: a hole in the surface, for leaves and fences. No sorting is needed
    if (o.Alpha < FLING_ALPHA_CUTOFF)
    {
        discard;
    }
#endif

    // Alpha 1 marks a pixel that has geometry (Deferred/deferred.frag)
    flingOutPosition = vec4(flingWorldPos, 1.0);
    flingOutNormal = vec4(o.Normal, 1.0);
    flingOutAlbedo = vec4(o.Albedo, 1.0);
    flingOutMetalRoughness = vec4(o.Metal, o.Roughness, 0.0, 1.0);
    // The glow spreads this over other pixels, so it must stay in the range of its format (at most 64512)
    flingOutEmissive = vec4(clamp(o.Emissive, 0.0, 60000.0), 1.0);
}
