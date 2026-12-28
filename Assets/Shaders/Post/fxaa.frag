#version 450

// Fast approximate anti-aliasing (Lottes, FXAA 3.11, the short form): blur along an edge that the brightness shows.
// It reads the tone mapped picture, with its brightness in alpha (Post/tonemap.frag).

layout(set = 0, binding = 0) uniform sampler2D source;

layout(push_constant) uniform Settings
{
    // 0: copy the picture as it is
    uint enabled;
} settings;

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

void main()
{
    const vec4 middle = textureLod(source, inUV, 0.0);
    if (settings.enabled == 0u)
    {
        outColor = vec4(middle.rgb, 1.0);
        return;
    }
    const vec2 t = 1.0 / vec2(textureSize(source, 0));
    const float nw = textureLod(source, inUV + t * vec2(-0.5, -0.5), 0.0).a;
    const float ne = textureLod(source, inUV + t * vec2(0.5, -0.5), 0.0).a;
    const float sw = textureLod(source, inUV + t * vec2(-0.5, 0.5), 0.0).a;
    const float se = textureLod(source, inUV + t * vec2(0.5, 0.5), 0.0).a;
    const float low = min(middle.a, min(min(nw, ne), min(sw, se)));
    const float high = max(middle.a, max(max(nw, ne), max(sw, se)));
    // A flat part stays sharp, and so does noise in the dark
    if (high - low < max(0.0312, high * 0.125))
    {
        outColor = vec4(middle.rgb, 1.0);
        return;
    }
    vec2 along = vec2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
    const float reduce = max((nw + ne + sw + se) * 0.25 * 0.125, 1.0 / 128.0);
    along = clamp(along / (min(abs(along.x), abs(along.y)) + reduce), vec2(-8.0), vec2(8.0)) * t;

    const vec4 near2 = 0.5 * (textureLod(source, inUV + along * (1.0 / 3.0 - 0.5), 0.0) +
                              textureLod(source, inUV + along * (2.0 / 3.0 - 0.5), 0.0));
    const vec4 wide = 0.5 * near2 + 0.25 * (textureLod(source, inUV - along * 0.5, 0.0) +
                                            textureLod(source, inUV + along * 0.5, 0.0));
    // The wide blur left the edge: use the narrow one
    outColor = vec4((wide.a < low || wide.a > high) ? near2.rgb : wide.rgb, 1.0);
}
