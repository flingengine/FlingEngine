#version 450
#extension GL_ARB_separate_shader_objects : enable
#extension GL_GOOGLE_include_directive: require

// The G-Buffer samplers that we get from the MRT frame buffer
layout (binding = 1) uniform sampler2D samplerposition;
layout (binding = 2) uniform sampler2D samplerNormal;
layout (binding = 3) uniform sampler2D samplerAlbedo;
layout (binding = 4) uniform sampler2D samplerMetalRoughness;
layout (binding = 5) uniform sampler2D samplerEmissive;

// In UV from the vertex shader
// True on a CPU driver such as llvmpipe (VK_PHYSICAL_DEVICE_TYPE_CPU): see the loop counts in Lighting/Scene.h
layout (constant_id = 0) const bool CPU_DRIVER = false;

layout (location = 0) in vec2 inUV;

// The light of the pixel, linear
layout (location = 0) out vec4 outFragcolor;

// The lights, at bindings 6 to 10 of set 0
#define LIGHT_SET 0
#define LIGHT_BINDING 6
#include "Lighting/Scene.h"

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

	vec3 fragPos = position.rgb;
	vec3 normal = normalize(texture(samplerNormal, inUV).rgb);
	vec4 albedo = texture(samplerAlbedo, inUV);
	vec2 metalRoughness = texture(samplerMetalRoughness, inUV).xy;
	float metal = metalRoughness.x;
	float roughness = metalRoughness.y;
    vec3 specColor = mix( F0_NON_METAL.rrr, albedo.rgb, metal );

    // Use these to calculate shading and lighting in screen space,
    // so that calculations only have to be done for visible fragments
    // independent of no. of lights.
	vec3 LightColor = ShadeScene(fragPos, normal, albedo.rgb, specColor, metal, roughness, CPU_DRIVER);

    // The light that the surface gives by itself. GlowSubpass adds the glow around it
    LightColor += texture(samplerEmissive, inUV).rgb;

    // Linear light: TonemapPass makes the display color
    outFragcolor = vec4(LightColor, 1.0);

	// Uncomment to see the different G-Buffers
	//outFragcolor = vec4(fragPos, 1.0);	
	//outFragcolor = vec4(normal, 1.0);	
	//outFragcolor = albedo;
}