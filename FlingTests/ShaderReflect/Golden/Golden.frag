#version 450

layout(constant_id = 0) const bool FAST = true;
layout(constant_id = 3) const float SCALE = 1.5;

// The same name as in Golden.vert, with another layout (std140)
struct Item
{
    vec3 position;
    vec2 pair;
};

layout(binding = 1) uniform Lights
{
    Item items[2];
    vec4 colors[3];
} Lights_1;
layout(binding = 3) uniform sampler2D base;
layout(binding = 4) uniform samplerCube sky;
layout(binding = 5) buffer Count
{
    uint value;
} count;
layout(binding = 6) buffer Numbers
{
    float numbers[];
};

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in uint inId;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec2 outMore;

void main()
{
    outColor = texture(base, inUV) * Lights_1.colors[inId % 3];
    if (!FAST)
    {
        outColor += texture(sky, Lights_1.items[inId % 2].position) * numbers[0];
        atomicAdd(count.value, 1);
    }
    outMore = Lights_1.items[0].pair * SCALE;
}
