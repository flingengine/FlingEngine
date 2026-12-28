# ShaderReflect module: reads the interface of compiled shaders (SPIR-V) with SPIRV-Cross, writes the C++
# header of a program, and puts surface files together with the engine's templates. FlingShaderGen uses it in
# the build, and Graphics uses it in development builds to load a changed shader. It has no Vulkan calls.
# The only first-party code that includes SPIRV-Cross. The plain data it makes is in Resources (ShaderInterface.h),
# so a shipped game does not link this module.

fling_add_module(ShaderReflect
	PUBLIC_DEPS
		Core
		Resources
	PRIVATE_LIBS
		spirv-cross-core
)
