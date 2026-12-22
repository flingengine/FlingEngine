#version 450

layout (location = 0) in vec4 inColor;
layout (location = 1) noperspective in float inAcross;
layout (location = 2) flat in float inHalfWidth;
layout (location = 3) flat in float inHiddenOpacity;

layout (binding = 1) uniform ViewUBO
{
	mat4 viewProjection;
	vec2 viewport;
	vec2 depthToDistance;
} view;

// The depth of the G-buffer: the final render pass has no scene depth of its own
layout (binding = 2) uniform sampler2D samplerDepth;

layout (location = 0) out vec4 outFragcolor;

float DistanceOf(float depth)
{
	return view.depthToDistance.y / (depth + view.depthToDistance.x);
}

float SceneDepth(ivec2 pixel)
{
	return texelFetch(samplerDepth, clamp(pixel, ivec2(0), textureSize(samplerDepth, 0) - 1), 0).r;
}

void main()
{
	const float coverage = clamp(inHalfWidth + 0.5 - abs(inAcross), 0.0, 1.0);

	// A shape often lies exactly on a mesh (a box collider on a cube). The line is wider than the
	// edge it is on, so compare with the farthest depth near the pixel, and with a small bias:
	// the line is then solid along the whole edge and does not flicker
	const ivec2 pixel = ivec2(gl_FragCoord.xy);
	const int reach = int(ceil(inHalfWidth)) + 1;
	float scene = SceneDepth(pixel);
	scene = max(scene, SceneDepth(pixel + ivec2(reach, 0)));
	scene = max(scene, SceneDepth(pixel - ivec2(reach, 0)));
	scene = max(scene, SceneDepth(pixel + ivec2(0, reach)));
	scene = max(scene, SceneDepth(pixel - ivec2(0, reach)));

	const bool hidden = DistanceOf(gl_FragCoord.z) > DistanceOf(scene) * 1.002 + 0.002;
	outFragcolor = vec4(inColor.rgb, inColor.a * coverage * (hidden ? inHiddenOpacity : 1.0));
}
