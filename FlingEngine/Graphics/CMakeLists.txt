# Graphics module: the Vulkan renderer, window, GLFW input backends, GPU
# resources (Texture, HDRImage), and render components (MeshRenderer, lights).
# Depends on Core, Resources, and Engine. It must not include Editor or
# Application headers: developer UI plugs in through IDebugUI.

find_package(Vulkan REQUIRED)

fling_add_module(Graphics
	PUBLIC_DEPS
		Core
		Resources
		Engine
	# Public headers do not include Vulkan, GLFW, SPIRV-Cross, or stb.
	# tinyobjloader and ImGui stay private as well.
	PRIVATE_LIBS
		Vulkan::Headers
		glfw
		FlingExt::stb
		FlingExt::tinyobjloader
)

if(WITH_IMGUI_FLAG)
	target_link_libraries(Graphics PRIVATE ImGui)
endif()

# Engine shaders. C++ uses a program through its generated header, for example
# "Shaders/Deferred/deferred.h" (Skills/shaders.md).
fling_add_shaders(Graphics
	BASE_DIR "${FLING_ENGINE_SHADER_DIR}"
	SOURCES
		"${FLING_ENGINE_SHADER_DIR}/CubeMapReflections.vert"
		"${FLING_ENGINE_SHADER_DIR}/CubeMapReflections.frag"
		"${FLING_ENGINE_SHADER_DIR}/PBRDefault.vert"
		"${FLING_ENGINE_SHADER_DIR}/PBRDefault.frag"
		"${FLING_ENGINE_SHADER_DIR}/DebugDraw/debug_line.vert"
		"${FLING_ENGINE_SHADER_DIR}/DebugDraw/debug_line.frag"
		"${FLING_ENGINE_SHADER_DIR}/Deferred/deferred.vert"
		"${FLING_ENGINE_SHADER_DIR}/Deferred/deferred.frag"
		"${FLING_ENGINE_SHADER_DIR}/Ibl/brdf.comp"
		"${FLING_ENGINE_SHADER_DIR}/Ibl/prefilter.comp"
		"${FLING_ENGINE_SHADER_DIR}/Lighting/cluster.comp"
		"${FLING_ENGINE_SHADER_DIR}/Particles/particle.vert"
		"${FLING_ENGINE_SHADER_DIR}/Particles/particle.frag"
		"${FLING_ENGINE_SHADER_DIR}/Glow/glow_down.comp"
		"${FLING_ENGINE_SHADER_DIR}/Glow/glow_up.comp"
		"${FLING_ENGINE_SHADER_DIR}/Occlusion/cull.comp"
		"${FLING_ENGINE_SHADER_DIR}/Occlusion/hiz_downsample.comp"
		"${FLING_ENGINE_SHADER_DIR}/imgui/ui.vert"
		"${FLING_ENGINE_SHADER_DIR}/imgui/ui.frag"
		"${FLING_ENGINE_SHADER_DIR}/skybox/skybox.vert"
		"${FLING_ENGINE_SHADER_DIR}/skybox/skybox.frag"
)

# The tone map pass: one full screen triangle with the vertex shader of the deferred pass
fling_add_shaders(Graphics
	BASE_DIR "${FLING_ENGINE_SHADER_DIR}"
	PROGRAM Post/tonemap
	SOURCES
		"${FLING_ENGINE_SHADER_DIR}/Deferred/deferred.vert"
		"${FLING_ENGINE_SHADER_DIR}/Post/tonemap.frag"
)

# The anti-aliasing of the lit picture, on the same full screen triangle
fling_add_shaders(Graphics
	BASE_DIR "${FLING_ENGINE_SHADER_DIR}"
	PROGRAM PostProcess/fxaa
	SOURCES
		"${FLING_ENGINE_SHADER_DIR}/Deferred/deferred.vert"
		"${FLING_ENGINE_SHADER_DIR}/PostProcess/fxaa.frag"
)

# The surface of a material that names none, and the one that is drawn when a surface does not compile.
# The header of the default surface has the set 0 that every surface shares.
fling_add_surfaces(Graphics
	BASE_DIR "${FLING_ROOT_DIR}/Assets"
	SOURCES "${FLING_ROOT_DIR}/Assets/Materials/Default.surface"
	HEADER
)
fling_add_surfaces(Graphics
	BASE_DIR "${FLING_ROOT_DIR}/Assets"
	SOURCES "${FLING_ROOT_DIR}/Assets/Materials/Fallback.surface"
)

# A development build compiles shaders and surfaces that change while it runs (ShaderReloader). A shipping build
# has no compiler, and does not link SPIRV-Cross.
if(DEFINE_SHIPPING)
	target_compile_definitions(Graphics PRIVATE WITH_SHADER_RELOAD=0)
else()
	target_link_libraries(Graphics PRIVATE Fling::ShaderReflect)
	target_compile_definitions(Graphics PRIVATE
		WITH_SHADER_RELOAD=1
		"FLING_GLSLANG_VALIDATOR=\"${FLING_GLSLANG_VALIDATOR}\""
		"FLING_SHADER_SOURCE_DIR=\"${FLING_ENGINE_SHADER_DIR}\""
	)
endif()

# The camera and screenshot commands of remote control (RegisterGraphicsCommands)
if(TARGET Remote)
	target_link_libraries(Graphics PRIVATE Fling::Remote)
endif()

# Keep prototypes off even when a file includes vulkan.h before FlingVulkan.h.
# The loader is opened at runtime. Do not link Vulkan::Vulkan.
target_compile_definitions(Graphics PRIVATE VK_NO_PROTOTYPES)

set_source_files_properties(src/VulkanFunctions.inl PROPERTIES HEADER_FILE_ONLY TRUE)
