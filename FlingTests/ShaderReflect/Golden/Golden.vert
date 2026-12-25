#version 450

// Golden.vert and Golden.frag make Golden.h (GeneratedHeaderTests.cpp). Together they use each kind of member,
// binding, input and constant that the header writer knows.

layout(constant_id = 3) const float SCALE = 1.5;
layout(constant_id = 1) const int OFFSET = -2;

layout(location = 1) in vec2 inUV;
layout(location = 0) in vec3 inPosition;
layout(location = 4) in uvec2 inIds;

struct Item
{
    vec3 position;
    float weight;
    mat4 world;
    vec2 pair;
};

layout(binding = 0) uniform Frame
{
    mat4 projection;
    vec3 eye;
    vec3 sun;
    float time;
    // A C++ word, and a name that the header uses
    int friend;
    uint Bits;
} frame;

// No variable name: the binding is Items
layout(std430, binding = 2) readonly buffer Items
{
    Item items[];
};

layout(push_constant) uniform Push
{
    mat3x4 rows;
    ivec2 cell;
} push;

layout(location = 0) out vec2 outUV;
layout(location = 1) flat out uint outId;

void main()
{
    const Item item = items[inIds.x + uint(push.cell.x + OFFSET + frame.friend) + frame.Bits];
    outUV = inUV * SCALE;
    outId = inIds.y;
    const vec4 local = push.rows * inPosition;
    gl_Position = frame.projection * item.world * local + vec4(item.position * item.weight + frame.eye + frame.sun, frame.time);
}
