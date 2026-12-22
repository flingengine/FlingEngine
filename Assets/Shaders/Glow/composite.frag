#version 450
#extension GL_GOOGLE_include_directive : require

#include "../Deferred/LightingCalc.h"

// Puts the glow over the picture (GlowSubpass). The picture is already in display colors, so the glow gets the same
// tone mapping as the light in Deferred/deferred.frag. The blend then brings the picture nearer to white by it: where
// there is no glow, the picture stays exactly as it was.

layout(set = 0, binding = 0) uniform sampler2D glow;

layout(push_constant) uniform Settings
{
    // The strength, the exposure of the camera, and 1 / the number of images that glow is the sum of
    float scale;
    float gamma;
} settings;

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

void main()
{
    vec3 color = Uncharted2Tonemap(texture(glow, inUV).rgb * settings.scale);
    color = color / Uncharted2Tonemap(vec3(11.2));
    // The curve goes a little over 1 for a very bright color, and rounding can take 0 below 0
    outColor = vec4(pow(clamp(color, 0.0, 1.0), vec3(1.0 / settings.gamma)), 1.0);
}
