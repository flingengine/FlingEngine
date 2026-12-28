#version 450
#extension GL_ARB_separate_shader_objects : enable
#extension GL_GOOGLE_include_directive: require

// Light the G-buffer. The result is linear light in a float image: Post/tonemap.frag makes the display color.

#define LIGHT_SET 0
// The G-buffer has the bindings below this
#define LIGHT_BINDING 8
#include "Lighting/Scene.h"

// The G-Buffer samplers that we get from the MRT frame buffer
layout (set = 0, binding = 1) uniform sampler2D samplerposition;
layout (set = 0, binding = 2) uniform sampler2D samplerNormal;
layout (set = 0, binding = 3) uniform sampler2D samplerAlbedo;
layout (set = 0, binding = 4) uniform sampler2D samplerMetalRoughness;
layout (set = 0, binding = 5) uniform sampler2D samplerEmissive;

// True on a CPU driver such as llvmpipe (VK_PHYSICAL_DEVICE_TYPE_CPU): see the loop counts in Lighting/Scene.h
layout (constant_id = 0) const bool CPU_DRIVER = false;

// In UV from the vertex shader
layout (location = 0) in vec2 inUV;

// Linear light
layout (location = 0) out vec4 outFragcolor;

void main()
{
	// Get G-Buffer values
	vec4 position = texture(samplerposition, inUV);

	// The offscreen pass writes alpha 1 for geometry and clears to 0. Keep what is
	// already in the frame (the skybox, if there is one) where there is no geometry.
	if (position.a == 0.0)
	{
		discard;
	}

	vec3 normal = normalize(texture(samplerNormal, inUV).rgb);
	vec3 albedo = texture(samplerAlbedo, inUV).rgb;
	vec2 metalRoughness = texture(samplerMetalRoughness, inUV).xy;

	Lit lit = ShadeSurface(
		position.rgb, normal, albedo, metalRoughness.x, metalRoughness.y, gl_FragCoord.xy, CPU_DRIVER);

	// The light that the surface gives by itself. GlowSubpass adds the glow around it
	outFragcolor = vec4(lit.diffuse + lit.specular + texture(samplerEmissive, inUV).rgb, 1.0);
}
