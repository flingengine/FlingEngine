#version 450

// A soft round dot that fades where it meets the geometry behind it. The output is premultiplied: the color covers by
// alpha, and the light of the particle is added.

layout(std140, set = 0, binding = 1) uniform View
{
    mat4 view;
    mat4 projection;
} camera;

// The world position of the opaque geometry (alpha 0: there is none)
layout(set = 0, binding = 2) uniform sampler2D positions;

layout(push_constant) uniform Settings
{
    // 1: write only the light, into the emissive image, for the glow
    uint glowOnly;
} settings;

layout(location = 0) in vec2 inCorner;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec4 inEmissive;
layout(location = 3) in float inViewDepth;

layout(location = 0) out vec4 outColor;

void main()
{
    float cover = clamp(1.0 - dot(inCorner, inCorner), 0.0, 1.0);
    const vec4 behind = texelFetch(positions, ivec2(gl_FragCoord.xy), 0);
    if (behind.a != 0.0 && inEmissive.a > 0.0)
    {
        const float gap = -(camera.view * vec4(behind.xyz, 1.0)).z - inViewDepth;
        cover *= clamp(gap / inEmissive.a, 0.0, 1.0);
    }
    const float alpha = inColor.a * cover;
    const vec3 light = inEmissive.rgb * cover;
    outColor = settings.glowOnly != 0u ? vec4(light, 0.0) : vec4(inColor.rgb * alpha + light, alpha);
}
