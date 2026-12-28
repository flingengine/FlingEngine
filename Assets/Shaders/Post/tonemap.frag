#version 450

// The one place where linear light becomes display color: add the glow, apply the exposure, tone map, and encode with
// the gamma. Alpha gets the brightness of the result, for Post/fxaa.frag.

layout(set = 0, binding = 0) uniform sampler2D scene;
layout(set = 0, binding = 1) uniform sampler2D glow;

layout(push_constant) uniform Settings
{
    float exposure;
    float gamma;
    // The strength of the glow divided by the number of images that it is the sum of. 0: there is no glow
    float glowScale;
} settings;

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

// From Sascha's: https://github.com/SaschaWillems/Vulkan
vec3 Uncharted2Tonemap(vec3 x)
{
    float A = 0.15;
    float B = 0.50;
    float C = 0.10;
    float D = 0.20;
    float E = 0.02;
    float F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

void main()
{
    vec3 light = texture(scene, inUV).rgb;
    if (settings.glowScale > 0.0)
    {
        light += texture(glow, inUV).rgb * settings.glowScale;
    }
    vec3 color = Uncharted2Tonemap(light * settings.exposure) / Uncharted2Tonemap(vec3(11.2));
    color = pow(clamp(color, 0.0, 1.0), vec3(1.0 / settings.gamma));
    outColor = vec4(color, dot(color, vec3(0.299, 0.587, 0.114)));
}
