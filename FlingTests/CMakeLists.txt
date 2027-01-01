project( "FlingTests" )

##################### Linking #################

# Only reached when FLING_BUILD_TESTS is ON (see the root CMakeLists.txt)
find_package(Catch2 3 REQUIRED)
include(Catch)

# One Catch2 executable per module that owns tests. Each links Catch2 and only
# that module; public dependencies come along transitively. An empty folder
# adds no target, so a module with no real tests stays out. Graphics
# tests use no GPU: they test the CPU side of the renderer.
# Extra libraries after MODULE are linked too (for example the physics provider).
function( fling_add_module_tests MODULE )
	file( GLOB _sources CONFIGURE_DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/${MODULE}/*.cpp"
	)
	if( NOT _sources )
		return()
	endif()

	set( _target "${MODULE}Tests" )
	add_executable( ${_target} ${_sources} )
	fling_configure_target( ${_target} )
	fling_set_bin_output( ${_target} )

	# Catch2WithMain is the only main. Test sources do not define CATCH_CONFIG_MAIN.
	target_link_libraries( ${_target} PRIVATE
		Catch2::Catch2WithMain
		Fling::${MODULE}
		${ARGN}
	)

	# PRE_TEST lists the tests when ctest runs instead of running the binary at
	# build time. Tests run from the repo root, the same as CI, so the engine
	# writes to ./Logs.
	catch_discover_tests( ${_target}
		DISCOVERY_MODE PRE_TEST
		WORKING_DIRECTORY "${FLING_ROOT_DIR}"
	)

	# Shipping builds resolve EngineConfigDir() to a relative "Config" path, and
	# ResourceManager::Init() chdirs to the executable directory. Keep TestConf.ini
	# next to ResourcesTests so those cases pass regardless of launch CWD.
	if( MODULE STREQUAL "Resources" )
		add_custom_command( TARGET ${_target} POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_directory
				"${FLING_ROOT_DIR}/Config"
				"$<TARGET_FILE_DIR:${_target}>/Config"
			COMMENT "Copying Config next to ${_target}"
		)
	endif()
endfunction()

fling_add_module_tests( Core )
target_compile_definitions( CoreTests PRIVATE "FLING_TEST_CMAKE=\"${CMAKE_COMMAND}\"" )
fling_add_module_tests( Resources )
fling_add_module_tests( Engine )

if( TARGET NetCore )
	fling_add_module_tests( NetCore )
endif()

# FlingProf is a program, not a module: its tests run it on captures that they write.
if( TARGET FlingProf )
	add_executable( FlingProfTests "${CMAKE_CURRENT_SOURCE_DIR}/FlingProf/FlingProfTests.cpp" )
	fling_configure_target( FlingProfTests )
	fling_set_bin_output( FlingProfTests )
	target_include_directories( FlingProfTests PRIVATE "${FLING_ROOT_DIR}/FlingEngine/Core/src" )
	target_compile_definitions( FlingProfTests PRIVATE "FLING_TEST_FLINGPROF=\"$<TARGET_FILE:FlingProf>\"" )
	target_link_libraries( FlingProfTests PRIVATE Catch2::Catch2WithMain Fling::Core )
	add_dependencies( FlingProfTests FlingProf )
	catch_discover_tests( FlingProfTests
		DISCOVERY_MODE PRE_TEST
		WORKING_DIRECTORY "${FLING_ROOT_DIR}"
	)
endif()

# Remote control: the server and the world commands in process, and the fling tool as a program
if( TARGET fling )
	fling_add_module_tests( Remote )
	target_compile_definitions( RemoteTests PRIVATE "FLING_TEST_CLI=\"$<TARGET_FILE:fling>\"" )
	add_dependencies( RemoteTests fling )
endif()

# Tests of an example game system, not of the engine: the Sandbox look camera
# (Plans/improve-input.md, late look) and stasis (Docs/tutorial-systems-and-camera.md).
# Its sources use the Engine module only, so they build here, headless, without the rest
# of the Sandbox. No engine test target compiles Sandbox code.
add_executable( SandboxExampleTests
	"${CMAKE_CURRENT_SOURCE_DIR}/SandboxExample/LookCameraTests.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/SandboxExample/LookRig.h"
	"${CMAKE_CURRENT_SOURCE_DIR}/SandboxExample/StasisTests.cpp"
	"${FLING_ROOT_DIR}/Sandbox/Gameplay/src/Systems/CameraStatusSystem.cpp"
	"${FLING_ROOT_DIR}/Sandbox/Gameplay/src/Systems/LookCameraSystem.cpp"
	"${FLING_ROOT_DIR}/Sandbox/Gameplay/src/Systems/LookCameraViewSystem.cpp"
	"${FLING_ROOT_DIR}/Sandbox/Gameplay/src/Systems/StasisSystem.cpp"
)
fling_configure_target( SandboxExampleTests )
fling_set_bin_output( SandboxExampleTests )
target_include_directories( SandboxExampleTests PRIVATE "${FLING_ROOT_DIR}/Sandbox/Gameplay/inc" )
target_link_libraries( SandboxExampleTests PRIVATE Catch2::Catch2WithMain Fling::Engine )
catch_discover_tests( SandboxExampleTests
	DISCOVERY_MODE PRE_TEST
	WORKING_DIRECTORY "${FLING_ROOT_DIR}"
)
fling_add_module_tests( Graphics Fling::ShaderReflect Vulkan::Headers )
# These tests also reach private Graphics code that needs no device: the load check of shader programs, the
# vertex inputs, and the generated headers
target_include_directories( GraphicsTests PRIVATE $<TARGET_PROPERTY:Graphics,INCLUDE_DIRECTORIES> )
target_compile_definitions( GraphicsTests PRIVATE
	VK_NO_PROTOTYPES
	"FLING_GLSLANG_VALIDATOR=\"${FLING_GLSLANG_VALIDATOR}\""
	"FLING_TEST_SHADER_DIR=\"${FLING_SHADER_OUTPUT_DIR}\""
	"FLING_TEST_SHADER_SOURCE_DIR=\"${FLING_ENGINE_SHADER_DIR}\""
	WITH_SHADER_RELOAD=$<IF:$<BOOL:${DEFINE_SHIPPING}>,0,1>
)

fling_add_module_tests( ShaderReflect )
target_compile_definitions( ShaderReflectTests PRIVATE
	"FLING_GLSLANG_VALIDATOR=\"${FLING_GLSLANG_VALIDATOR}\""
	"FLING_TEST_SHADER_SOURCE_DIR=\"${FLING_ENGINE_SHADER_DIR}\""
	"FLING_TEST_GOLDEN_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/ShaderReflect/Golden\""
)

# The generated shader headers: a binding that is not set, or that has the wrong type, must not compile.
# The Good case must build and run, so the others fail for the right reason.
find_package( Vulkan REQUIRED )
function( fling_add_shader_binding_check CASE )
	set( _target "ShaderBindings_${CASE}" )
	add_executable( ${_target} EXCLUDE_FROM_ALL ShaderBindingChecks/ShaderBindingChecks.cpp )
	target_link_libraries( ${_target} PRIVATE Fling::Graphics Vulkan::Headers )
	target_include_directories( ${_target} PRIVATE $<TARGET_PROPERTY:Graphics,INCLUDE_DIRECTORIES> )
	target_compile_definitions( ${_target} PRIVATE VK_NO_PROTOTYPES "FLING_SHADER_CASE_${CASE}" )
	fling_configure_target( ${_target} )
	fling_set_bin_output( ${_target} )
	set_target_properties( ${_target} PROPERTIES FOLDER "FlingTests/ShaderBindings" )
	add_test( NAME "Shader binding check: ${CASE}"
		COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target ${_target} --config $<CONFIG>
	)
	set_tests_properties( "Shader binding check: ${CASE}" PROPERTIES RESOURCE_LOCK "fling-engine-build" )
	if( CASE STREQUAL "Good" )
		add_test( NAME "Shader binding check: the good case runs" COMMAND ${_target} )
		set_tests_properties( "Shader binding check: Good" PROPERTIES FIXTURES_SETUP "shader-binding-good" )
		set_tests_properties( "Shader binding check: the good case runs" PROPERTIES
			FIXTURES_REQUIRED "shader-binding-good" )
	else()
		set_tests_properties( "Shader binding check: ${CASE}" PROPERTIES WILL_FAIL TRUE )
	endif()
endfunction()
fling_add_shader_binding_check( Good )
fling_add_shader_binding_check( MissingBuffer )
fling_add_shader_binding_check( MissingTexture )
fling_add_shader_binding_check( WrongStruct )
fling_add_shader_binding_check( TextureForBuffer )
fling_add_shader_binding_check( BufferForTexture )
fling_add_module_tests( Physics Fling::DefaultPhysicsProvider )
fling_add_module_tests( AudioCore )
# The tests also use the private headers: the mixer, and the device interface, to put fake devices in place of the real ones
target_include_directories( AudioCoreTests PRIVATE "${FLING_ROOT_DIR}/FlingEngine/AudioCore/src" )
target_compile_definitions( AudioCoreTests PRIVATE
	"FLING_TEST_AUDIO_DATA_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/AudioCore/Data\""
)
fling_add_module_tests( AudioGame )
# The pan and falloff math is private to the module
target_include_directories( AudioGameTests PRIVATE "${FLING_ROOT_DIR}/FlingEngine/AudioGame/src" )
fling_add_module_tests( Application )
if( WITH_EDITOR_FLAG )
	# The editor panels with ImGui input, no window and no renderer
	fling_add_module_tests( Editor )
endif()

# Module isolation tests. Each one builds IsolationCheck.cpp with one header,
# linked against one module only:
#   VISIBLE: the header must compile (proves the module's public headers are
#            enough on their own).
#   HIDDEN:  the build must fail because the header is not found (proves the
#            module cannot reach a module it does not depend on).
function( fling_add_isolation_test NAME MODULE HEADER EXPECT )
	set( _target "Isolation_${NAME}" )
	add_executable( ${_target} EXCLUDE_FROM_ALL Isolation/IsolationCheck.cpp )
	target_link_libraries( ${_target} PRIVATE ${MODULE} )
	target_compile_definitions( ${_target} PRIVATE "FLING_ISOLATION_HEADER=\"${HEADER}\"" )
	fling_configure_target( ${_target} )
	set_target_properties( ${_target} PROPERTIES FOLDER "FlingTests/Isolation" )

	add_test( NAME "Isolation: ${NAME}"
		COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target ${_target} --config $<CONFIG>
	)
	# Each test runs cmake --build on this build tree. Do not run two at the same time.
	set_tests_properties( "Isolation: ${NAME}" PROPERTIES RESOURCE_LOCK "fling-engine-build" )
	if( EXPECT STREQUAL "HIDDEN" )
		# Pass only on a "header not found" error (GCC, Clang, MSVC wording),
		# not on any build error: the failed command line also names the header.
		string( REPLACE "." "\\." _h "${HEADER}" )
		set_tests_properties( "Isolation: ${NAME}" PROPERTIES PASS_REGULAR_EXPRESSION
			"${_h}: No such file or directory;'${_h}' file not found;Cannot open include file: '${_h}'"
		)
	endif()
endfunction()

fling_add_isolation_test( CoreHeaders              Fling::Core      "Logger.h"          VISIBLE )
fling_add_isolation_test( CoreCannotSeeResources   Fling::Core      "ResourceManager.h" HIDDEN )
if( TARGET NetCore )
	fling_add_isolation_test( NetCoreHeaders           Fling::NetCore   "NetTransport.h"    VISIBLE )
	fling_add_isolation_test( NetCoreCannotSeeEngine   Fling::NetCore   "World.h"           HIDDEN )
	fling_add_isolation_test( NetCoreCannotSeeResources Fling::NetCore  "ResourceManager.h" HIDDEN )
	fling_add_isolation_test( NetCoreCannotSeeGraphics Fling::NetCore   "VulkanApp.h"       HIDDEN )
	fling_add_isolation_test( ApplicationCannotSeeNetCore Fling::Application "NetTransport.h" HIDDEN )
endif()
fling_add_isolation_test( ResourcesHeaders         Fling::Resources "ResourceManager.h" VISIBLE )
fling_add_isolation_test( ResourcesCannotSeeEngine Fling::Resources "World.h"           HIDDEN )
fling_add_isolation_test( EngineHeaders            Fling::Engine    "World.h"           VISIBLE )
fling_add_isolation_test( EngineCannotSeeGraphics  Fling::Engine   "VulkanApp.h"       HIDDEN )
fling_add_isolation_test( EngineCannotSeeApplication Fling::Engine "FlingEngine.h"     HIDDEN )
if( TARGET Remote )
	fling_add_isolation_test( RemoteHeaders           Fling::Remote   "RemoteServer.h"    VISIBLE )
	fling_add_isolation_test( RemoteCannotSeeGraphics Fling::Remote   "VulkanApp.h"       HIDDEN )
	fling_add_isolation_test( RemoteCannotSeePhysics  Fling::Remote   "Physics.h"         HIDDEN )
	fling_add_isolation_test( GraphicsCannotSeeRemote Fling::Graphics "RemoteServer.h"    HIDDEN )
endif()
fling_add_isolation_test( PhysicsHeaders           Fling::Physics   "Physics.h"         VISIBLE )
fling_add_isolation_test( PhysicsCannotSeeGraphics Fling::Physics   "VulkanApp.h"       HIDDEN )
fling_add_isolation_test( PhysicsCannotSeeBullet   Fling::Physics   "btBulletDynamicsCommon.h" HIDDEN )
fling_add_isolation_test( PhysicsCannotSeeJolt     Fling::Physics   "Jolt/Jolt.h"       HIDDEN )
# The engine finds physics providers by searching folders, including a provider
# outside the engine (FlingTests/PhysicsProviderExample)
add_test( NAME "Physics: providers are found"
	COMMAND ${CMAKE_COMMAND} -DFLING_ROOT_DIR=${FLING_ROOT_DIR}
		-P "${CMAKE_CURRENT_SOURCE_DIR}/PhysicsProviderExample/FindProvidersTest.cmake"
)

# A provider links its physics library PRIVATE, so the game never sees it,
# whichever provider is selected
fling_add_isolation_test( ApplicationCannotSeeJolt   Fling::Application "Jolt/Jolt.h"              HIDDEN )
fling_add_isolation_test( ApplicationCannotSeeBullet Fling::Application "btBulletDynamicsCommon.h" HIDDEN )
fling_add_isolation_test( GraphicsHeaders          Fling::Graphics  "VulkanApp.h"       VISIBLE )
fling_add_isolation_test( AudioCoreHeaders         Fling::AudioCore "AudioEngine.h"     VISIBLE )
fling_add_isolation_test( AudioCoreCannotSeeEngine Fling::AudioCore "World.h"           HIDDEN )
fling_add_isolation_test( AudioCoreHidesMixer      Fling::AudioCore "AudioMixer.h"      HIDDEN )
fling_add_isolation_test( AudioCoreHidesDrLibs     Fling::AudioCore "dr_wav.h"          HIDDEN )
fling_add_isolation_test( AudioGameHeaders         Fling::AudioGame "AudioComponents.h" VISIBLE )
fling_add_isolation_test( AudioGameCannotSeeGraphics Fling::AudioGame "VulkanApp.h"     HIDDEN )
fling_add_isolation_test( EngineCannotSeeAudio     Fling::Engine    "AudioEngine.h"     HIDDEN )
fling_add_isolation_test( GraphicsCannotSeeAudio   Fling::Graphics  "AudioEngine.h"     HIDDEN )
fling_add_isolation_test( ShaderReflectHeaders     Fling::ShaderReflect "ShaderReflect.h" VISIBLE )
fling_add_isolation_test( ShaderReflectCannotSeeGraphics Fling::ShaderReflect "VulkanApp.h" HIDDEN )
fling_add_isolation_test( ShaderReflectHidesSpirvCross Fling::ShaderReflect "spirv_cross.hpp" HIDDEN )
fling_add_isolation_test( GraphicsCannotSeeSpirvCross Fling::Graphics "spirv_cross.hpp" HIDDEN )
fling_add_isolation_test( GraphicsCannotSeeApplication Fling::Graphics "FlingEngine.h"  HIDDEN )
fling_add_isolation_test( GraphicsCannotSeeEditor  Fling::Graphics  "BaseEditor.h"      HIDDEN )
fling_add_isolation_test( ApplicationHeaders       Fling::Application "FlingEngine.h"   VISIBLE )
fling_add_isolation_test( ApplicationCannotSeeEditor Fling::Application "BaseEditor.h"  HIDDEN )
if( WITH_EDITOR_FLAG )
	fling_add_isolation_test( EditorHeaders        Fling::Editor    "BaseEditor.h"      VISIBLE )
endif()

# A shipping build has a NetCore target only with FLING_WITH_NETWORKING. Other builds always have it, for Remote.
# Fling::GameStack never links it. In every build, so CI checks each case that it builds.
function( fling_collect_links TARGET OUTPUT )
	set( _seen ${${OUTPUT}} )
	get_target_property( _alias ${TARGET} ALIASED_TARGET )
	if( _alias )
		set( TARGET ${_alias} )
	endif()
	if( NOT "${TARGET}" IN_LIST _seen )
		list( APPEND _seen ${TARGET} )
		foreach( _property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES )
			get_target_property( _libs ${TARGET} ${_property} )
			foreach( _lib IN LISTS _libs )
				# A private library of a static one is $<LINK_ONLY:...>
				string( REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" _lib "${_lib}" )
				if( TARGET "${_lib}" )
					fling_collect_links( ${_lib} _seen )
				endif()
			endforeach()
		endforeach()
	endif()
	set( ${OUTPUT} ${_seen} PARENT_SCOPE )
endfunction()
# Not through Remote: it is a dev tool, it is not in shipping builds, and it links NetCore PRIVATE
set( _stack_links Remote )
fling_collect_links( FlingGameStack _stack_links )
list( JOIN _stack_links "," _stack_links )
add_test( NAME "Networking: only built when it is asked for"
	COMMAND ${CMAKE_COMMAND}
		-DWITH_NETWORKING=$<OR:$<BOOL:${FLING_WITH_NETWORKING}>,$<NOT:$<BOOL:${DEFINE_SHIPPING}>>>
		-DHAS_NETCORE=$<TARGET_EXISTS:NetCore>
		-DHAS_NETCORE_TESTS=$<TARGET_EXISTS:NetCoreTests>
		-DGAME_STACK=${_stack_links}
		-P "${CMAKE_CURRENT_SOURCE_DIR}/NetCoreChecks/CheckNetworkingOption.cmake"
)

# The public headers of NetCore include no OS header. The isolation tests check the modules
add_test( NAME "NetCore headers include no OS header"
	COMMAND ${CMAKE_COMMAND} -DSOURCE_ROOT=${FLING_ROOT_DIR}
		-P "${CMAKE_CURRENT_SOURCE_DIR}/NetCoreChecks/CheckOsHeaders.cmake"
)
add_test( NAME "NetCore header check finds OS headers"
	COMMAND ${CMAKE_COMMAND} -DSELF_TEST=ON -P "${CMAKE_CURRENT_SOURCE_DIR}/NetCoreChecks/CheckOsHeaders.cmake"
)

# The TLS server is a Python script: the engine has no TLS of its own, and must not get one for a test
if( TARGET NetCoreTests )
	find_package( Python3 COMPONENTS Interpreter )
	if( Python3_Interpreter_FOUND )
		add_test( NAME "HTTP: a server with a bad certificate gets no request"
			COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/NetCoreChecks/CheckHttpCertificate.py"
				${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:NetCoreTests>
		)
	else()
		message( WARNING "No Python 3: the test of HTTP certificates is left out" )
	endif()
endif()

# ECS compile checks: the function and the list of cases, shared with every build of the tests
include( EcsCompileFail/EcsCompileChecks.cmake )

# Every first-party vk* call must be named in VulkanFunctions.inl.
add_test(NAME "Vulkan calls are listed"
	COMMAND ${CMAKE_COMMAND}
		-DSOURCE_ROOT=${FLING_ROOT_DIR}
		-P "${CMAKE_CURRENT_SOURCE_DIR}/VulkanLoad/CheckVulkanCalls.cmake"
)

# Simulation code calls no math that the platform's C library rounds its own way
# (SimMath.h). The self test checks the patterns of the check.
add_test(NAME "Simulation math is the same on every platform"
	COMMAND ${CMAKE_COMMAND}
		-DSOURCE_ROOT=${FLING_ROOT_DIR}
		-P "${CMAKE_CURRENT_SOURCE_DIR}/SimMath/CheckSimMath.cmake"
)
add_test(NAME "Simulation math check finds banned calls"
	COMMAND ${CMAKE_COMMAND} -DSELF_TEST=ON -P "${CMAKE_CURRENT_SOURCE_DIR}/SimMath/CheckSimMath.cmake"
)

# Unattended crash tests. CrashProbe crashes on purpose after
# CrashHandler::InstallUnattended. Each test passes only if the process exits
# with code 2 and prints a stack trace. A modal dialog makes the test time out.
if( WITH_CRASH_HANDLER_FLAG )
	add_executable( CrashProbe CrashProbe/CrashProbe.cpp )
	fling_configure_target( CrashProbe )
	fling_set_bin_output( CrashProbe )
	target_link_libraries( CrashProbe PRIVATE Fling::Core )

	foreach( _mode abort assert segv overflow thread-overflow throw )
		add_test( NAME "Unattended crash: ${_mode}"
			COMMAND ${CMAKE_COMMAND}
				-DPROBE=$<TARGET_FILE:CrashProbe>
				-DMODE=${_mode}
				-P "${CMAKE_CURRENT_SOURCE_DIR}/CrashProbe/ExpectCrash.cmake"
		)
		set_tests_properties( "Unattended crash: ${_mode}" PROPERTIES TIMEOUT 90 )
	endforeach()
endif()
