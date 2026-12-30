#version 450

// Fast approximate anti-aliasing (AntiAliasingSubpass): a post-process that softens the steps of an edge. It finds a
// pixel on an edge by the contrast of its neighbors. Then, for the method "fxaa", it walks along the edge to find where
// the step ends, and reads the picture a part of a pixel toward the other side of the edge. For "fxaa-fast" it blurs a
// little along the edge, from the pixels next to it only. See Skills/shaders.md.
//
// The picture is already in display colors (tone mapping and gamma are done), so the luma comes from it as it is. A
// pixel with little contrast around it keeps its exact value.

layout(set = 0, binding = 0) uniform sampler2D sceneColor;

layout(push_constant) uniform Settings
{
    // 0: fxaa, 1: fxaa-fast
    int fast;
}
settings;

layout(location = 0) out vec4 outColor;

// An edge needs at least this contrast: an absolute value, and a part of the brightest luma around the pixel
const float EdgeContrastMin = 0.0312;
const float EdgeContrastRelative = 0.125;
// How much a detail that is smaller than a pixel is softened, 0 to 1. Higher values blur textures
const float SubpixelAmount = 0.5;
// fxaa-fast: the longest blur along an edge, in pixels
const float FastSpan = 8.0;
// How far each step of the walk along an edge goes, in pixels. Longer steps at the end reach long, flat edges
const int WalkSteps = 12;
const float WalkStep[WalkSteps] = float[](1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);

float Luma(vec3 color)
{
    return dot(color, vec3(0.299, 0.587, 0.114));
}

float LumaAt(ivec2 pixel)
{
    return Luma(texelFetch(sceneColor, clamp(pixel, ivec2(0), textureSize(sceneColor, 0) - 1), 0).rgb);
}

bool LowContrast(float brightest, float darkest)
{
    return brightest - darkest < max(EdgeContrastMin, brightest * EdgeContrastRelative);
}

// The method "fxaa". m is the luma of center
vec3 SmoothToEdgeEnds(ivec2 pixel, vec3 center, float m)
{
    float n = LumaAt(pixel + ivec2(0, -1));
    float s = LumaAt(pixel + ivec2(0, 1));
    float w = LumaAt(pixel + ivec2(-1, 0));
    float e = LumaAt(pixel + ivec2(1, 0));

    float brightest = max(m, max(max(n, s), max(w, e)));
    float darkest = min(m, min(min(n, s), min(w, e)));
    if (LowContrast(brightest, darkest))
    {
        return center;
    }
    float contrast = brightest - darkest;

    float nw = LumaAt(pixel + ivec2(-1, -1));
    float ne = LumaAt(pixel + ivec2(1, -1));
    float sw = LumaAt(pixel + ivec2(-1, 1));
    float se = LumaAt(pixel + ivec2(1, 1));

    // A pixel that stands out from the average around it is a detail smaller than a pixel (a thin line, a dot)
    float average = (2.0 * (n + s + w + e) + nw + ne + sw + se) / 12.0;
    float subpixel = smoothstep(0.0, 1.0, clamp(abs(average - m) / contrast, 0.0, 1.0));
    subpixel = subpixel * subpixel * SubpixelAmount;

    float horizontalChange = abs(nw + sw - 2.0 * w) + 2.0 * abs(n + s - 2.0 * m) + abs(ne + se - 2.0 * e);
    float verticalChange = abs(nw + ne - 2.0 * n) + 2.0 * abs(w + e - 2.0 * m) + abs(sw + se - 2.0 * s);
    bool horizontal = horizontalChange >= verticalChange;

    // The edge is between this pixel and the neighbor across it that differs the most
    float before = horizontal ? n : w;
    float after = horizontal ? s : e;
    bool useBefore = abs(before - m) >= abs(after - m);
    vec2 across = (horizontal ? vec2(0.0, 1.0) : vec2(1.0, 0.0)) * (useBefore ? -1.0 : 1.0);
    vec2 along = horizontal ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
    float edgeLuma = 0.5 * ((useBefore ? before : after) + m);
    float endThreshold = 0.25 * max(abs(before - m), abs(after - m));

    // Walk both ways on the line between the two pixels, until the luma there is no longer that of the edge
    vec2 texel = 1.0 / vec2(textureSize(sceneColor, 0));
    vec2 start = vec2(pixel) + 0.5 + 0.5 * across;
    // How far each way got, and the luma there relative to the edge: x toward -along, y toward +along
    vec2 walked = vec2(0.0);
    vec2 endDelta = vec2(0.0);
    for (int side = 0; side < 2; ++side)
    {
        vec2 direction = side == 0 ? -along : along;
        for (int i = 0; i < WalkSteps; ++i)
        {
            walked[side] += WalkStep[i];
            vec2 position = start + direction * walked[side];
            endDelta[side] = Luma(textureLod(sceneColor, position * texel, 0.0).rgb) - edgeLuma;
            if (abs(endDelta[side]) >= endThreshold)
            {
                break;
            }
        }
    }

    // The nearer the end of the step, the more of the other side belongs in this pixel. Only on the side of the step
    // where the edge turns away from this pixel's luma
    int nearSide = walked.x < walked.y ? 0 : 1;
    float offset = 0.5 - walked[nearSide] / (walked.x + walked.y);
    if ((endDelta[nearSide] < 0.0) == (m - edgeLuma < 0.0))
    {
        offset = 0.0;
    }
    offset = max(offset, subpixel);

    vec2 uv = (vec2(pixel) + 0.5 + across * offset) * texel;
    return textureLod(sceneColor, uv, 0.0).rgb;
}

vec3 ColorAt(vec2 uv)
{
    return textureLod(sceneColor, uv, 0.0).rgb;
}

// The method "fxaa-fast". m is the luma of center
vec3 SmoothNearPixel(ivec2 pixel, vec3 center, float m)
{
    vec2 texel = 1.0 / vec2(textureSize(sceneColor, 0));
    vec2 uv = (vec2(pixel) + 0.5) * texel;
    // Each of the four corners of the pixel reads the average of the four pixels around it
    float nw = Luma(ColorAt(uv + vec2(-0.5, -0.5) * texel));
    float ne = Luma(ColorAt(uv + vec2(0.5, -0.5) * texel));
    float sw = Luma(ColorAt(uv + vec2(-0.5, 0.5) * texel));
    float se = Luma(ColorAt(uv + vec2(0.5, 0.5) * texel));

    float brightest = max(m, max(max(nw, ne), max(sw, se)));
    float darkest = min(m, min(min(nw, ne), min(sw, se)));
    if (LowContrast(brightest, darkest))
    {
        return center;
    }

    // Along the edge, which is across the direction in which the luma changes
    vec2 direction = vec2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
    float scale = 1.0 / (min(abs(direction.x), abs(direction.y)) + max((nw + ne + sw + se) / 32.0, 1.0 / 128.0));
    direction = clamp(direction * scale, -FastSpan, FastSpan) * texel;

    vec3 inner = 0.5 * (ColorAt(uv - direction / 6.0) + ColorAt(uv + direction / 6.0));
    vec3 outer = 0.5 * inner + 0.25 * (ColorAt(uv - 0.5 * direction) + ColorAt(uv + 0.5 * direction));
    // A longer blur that reads past the edge takes in a luma that is not around the pixel
    float outerLuma = Luma(outer);
    return outerLuma < darkest || outerLuma > brightest ? inner : outer;
}

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 center = texelFetch(sceneColor, pixel, 0);
    float m = Luma(center.rgb);
    vec3 color = settings.fast != 0 ? SmoothNearPixel(pixel, center.rgb, m) : SmoothToEdgeEnds(pixel, center.rgb, m);
    outColor = vec4(color, center.a);
}
