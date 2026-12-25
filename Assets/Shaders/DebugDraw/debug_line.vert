#version 450

// Wide lines for DebugLineSubpass. Each line is a quad (two triangles, six vertices) that this
// shader makes from gl_VertexIndex: a line primitive is one pixel wide on most GPUs.

// @see DebugLine in DebugDraw.h
struct DebugLine
{
	vec3 from;
	float width;
	vec3 to;
	float hiddenOpacity;
	vec4 color;
};

layout (std430, binding = 0) readonly buffer Lines
{
	DebugLine lines[];
} data;

// @see DebugLineSubpass::ViewUbo
layout (binding = 1) uniform ViewUBO
{
	mat4 viewProjection;
	vec2 viewport;	// in pixels
	vec2 depthToDistance;	// distance = y / (depth + x)
} view;

layout (location = 0) out vec4 outColor;
// The distance from the middle of the line, in pixels
layout (location = 1) noperspective out float outAcross;
layout (location = 2) flat out float outHalfWidth;
layout (location = 3) flat out float outHiddenOpacity;

out gl_PerVertex
{
	vec4 gl_Position;
};

// x: the end of the line (0: from, 1: to). y: the side of it
const vec2 CORNERS[6] = vec2[](
	vec2(0, -1), vec2(1, -1), vec2(1, 1),
	vec2(0, -1), vec2(1, 1), vec2(0, 1));

void main()
{
	const DebugLine line = data.lines[gl_VertexIndex / 6];
	const vec2 corner = CORNERS[gl_VertexIndex % 6];

	outColor = line.color;
	outHalfWidth = line.width * 0.5;
	outHiddenOpacity = line.hiddenOpacity;
	outAcross = 0.0;

	vec4 a = view.viewProjection * vec4(line.from, 1.0);
	vec4 b = view.viewProjection * vec4(line.to, 1.0);

	// Cut the line at the near plane before the divide: an end behind the camera has no place on
	// the screen. w is the distance in front of the camera
	const float near = 1.001 * view.depthToDistance.y / view.depthToDistance.x;
	if (a.w < near && b.w < near)
	{
		gl_Position = vec4(0.0, 0.0, -1.0, 1.0);
		return;
	}
	if (a.w < near)
	{
		a = mix(a, b, (near - a.w) / (b.w - a.w));
	}
	else if (b.w < near)
	{
		b = mix(b, a, (near - b.w) / (a.w - b.w));
	}

	const vec2 halfViewport = view.viewport * 0.5;
	const vec2 along = b.xy / b.w * halfViewport - a.xy / a.w * halfViewport;
	const float len = length(along);
	const vec2 direction = len > 1e-4 ? along / len : vec2(1.0, 0.0);
	const vec2 normal = vec2(-direction.y, direction.x);

	// One pixel more on each side, for the soft edge
	outAcross = corner.y * (outHalfWidth + 1.0);
	gl_Position = corner.x == 0.0 ? a : b;
	gl_Position.xy += normal * outAcross / halfViewport * gl_Position.w;
}
