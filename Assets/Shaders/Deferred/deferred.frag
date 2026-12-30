#version 450
#extension GL_ARB_separate_shader_objects : enable
#extension GL_GOOGLE_include_directive: require

#include "LightingCalc.h"

// The G-Buffer samplers that we get from the MRT frame buffer
layout (binding = 1) uniform sampler2D samplerposition;
layout (binding = 2) uniform sampler2D samplerNormal;
layout (binding = 3) uniform sampler2D samplerAlbedo;
layout (binding = 4) uniform sampler2D samplerMetalRoughness;
layout (binding = 5) uniform sampler2D samplerEmissive;

// In UV from the vertex shader
// True on a CPU driver such as llvmpipe (VK_PHYSICAL_DEVICE_TYPE_CPU): see the loop counts in main
layout (constant_id = 0) const bool CPU_DRIVER = false;

layout (location = 0) in vec2 inUV;

// Final screen color 
layout (location = 0) out vec4 outFragcolor;

// Lighting data Uniform buffer
layout (binding = 6) uniform LightingData 
{
    uint DirLightCount;
    uint PointLightCount;

	DirLight DirLights[8];  // see @GeometrySubpass.h for the defintions of this
    PointLight PointLights[128];
} lights;

// Camera info UBO that we will use for PBR
layout (binding = 7) uniform UBO 
{
	mat4 projection;
	mat4 modelview;
	vec4 camPos;
    float gamma;
    float exposure;
} ubo;

#include "Shadows.h"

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

	// The loop counts. On a CPU driver only (CPU_DRIVER, set by GeometrySubpass), the min with
	// a value only the GPU knows (the G-buffer size, never 0) changes nothing, but keeps the
	// driver from compiling the shader again for each count: llvmpipe's uniform inlining does
	// that for loop bounds read from a uniform buffer, and its code for these two loops reads
	// a null pointer (a crash on CPU rendering). A GPU driver removes the branch when it
	// specializes the shader, so it pays nothing
	uint DirLightCount = lights.DirLightCount;
	uint PointLightCount = lights.PointLightCount;
	if (CPU_DRIVER)
	{
		const uint NotInlined = uint(textureSize(samplerposition, 0).x) + 128u;
		DirLightCount = min(DirLightCount, NotInlined);
		PointLightCount = min(PointLightCount, NotInlined);
	}

	// Ambient part
	vec3 LightColor  = vec3(0.0, 0.0, 0.0);   
	// Directional lights -------------------------
    for(uint i = 0; i < DirLightCount; i++)
    {
        float reaches = int(i) == shadows.sun.x ? SunShadow(fragPos, normal) : 1.0;
        LightColor += reaches * DirLightPBR( 
            lights.DirLights[i],
            normal, 
            fragPos, 
            ubo.camPos.xyz, 
            roughness, 
            metal, 
            albedo.rgb, 
            specColor 
        );
    }

	// Point lights -------------------------
    for(uint i = 0; i < PointLightCount; i++)
    {
        // Vector to light
		vec3 L = lights.PointLights[i].Pos.xyz - fragPos;
		// Distance from light to fragment position
		float dist = length(L);

        // Only calculate lights that are in the range of this light
        if(dist < lights.PointLights[i].Range)
        {
            float reaches = 1.0;
            for (int k = 0; k < 4; ++k)
            {
                if (int(i) == shadows.pointLights[k])
                {
                    reaches = PointShadow(k, lights.PointLights[i].Pos.xyz, fragPos, normal);
                }
            }
            LightColor += reaches * CalculatePointLight( 
                lights.PointLights[ i ], 
                normal, 
                fragPos,
                ubo.camPos.xyz, 
                roughness,
                metal, 
                albedo.rgb,
                specColor 
            );
        }
    }

    // The light that the surface gives by itself. GlowSubpass adds the glow around it
    LightColor += texture(samplerEmissive, inUV).rgb;

    // Tone mapping
	LightColor = Uncharted2Tonemap(LightColor * ubo.exposure);
	LightColor = LightColor * (1.0f / Uncharted2Tonemap(vec3(11.2f)));	

	// Gamma correction
    vec3 gammaCorrect = vec3( pow( LightColor, vec3(1.0 / ubo.gamma) ) );
  	outFragcolor = vec4(gammaCorrect, 1.0);	

	// Uncomment to see the different G-Buffers
	//outFragcolor = vec4(fragPos, 1.0);	
	//outFragcolor = vec4(normal, 1.0);	
	//outFragcolor = albedo;
}