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

/** What Surface can read about its pixel */
struct SurfaceInput
{
    vec2 UV;
    vec3 WorldPos;
    // The normal of the shape in world space, with length 1
    vec3 Normal;
    // The vertex color
    vec3 Color;
    // Seconds. It stops when the simulation stops
    float Time;
};

/** What Surface gives. Each field has a default, so a surface sets only what it needs. */
struct SurfaceOutput
{
    vec3 Albedo;
    vec3 Normal;
    float Metal;
    float Roughness;
    // The light that the pixel gives by itself, also in the dark. It can be more than 1: that glows (GlowSubpass)
    vec3 Emissive;
};

/**
 * Turn the normal of a normal map (from -1 to 1) into a world normal for SurfaceOutput.Normal.
 * See http://www.thetenthplanet.de/archives/1180
 */
vec3 PerturbNormal(const SurfaceInput i, const vec3 tangentNormal)
{
    vec3 q1 = dFdx(i.WorldPos);
    vec3 q2 = dFdy(i.WorldPos);
    vec2 st1 = dFdx(i.UV);
    vec2 st2 = dFdy(i.UV);

    vec3 N = i.Normal;
    // A mesh with no texture coordinates has the same UV at each corner, so it has no tangent frame
    if (st1.s * st2.t - st2.s * st1.t == 0.0)
    {
        return normalize(N);
    }
    vec3 T = normalize(q1 * st2.t - q2 * st1.t);
    vec3 B = -normalize(cross(N, T));
    mat3 TBN = mat3(T, B, N);

    return normalize(TBN * tangentNormal);
}

#pragma fling surface

void main()
{
    const SurfaceInput i =
        SurfaceInput(flingUV, flingWorldPos, normalize(flingNormal), flingColor, flingFrame.time.x);
    SurfaceOutput o = SurfaceOutput(vec3(1.0), i.Normal, 0.0, 0.5, vec3(0.0));
    Surface(i, o);

    // Alpha 1 marks a pixel that has geometry (Deferred/deferred.frag)
    flingOutPosition = vec4(flingWorldPos, 1.0);
    flingOutNormal = vec4(o.Normal, 1.0);
    flingOutAlbedo = vec4(o.Albedo, 1.0);
    flingOutMetalRoughness = vec4(o.Metal, o.Roughness, 0.0, 1.0);
    // The glow spreads this over other pixels, so it must stay in the range of its format (at most 64512)
    flingOutEmissive = vec4(clamp(o.Emissive, 0.0, 60000.0), 1.0);
}
