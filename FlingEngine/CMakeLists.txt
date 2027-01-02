# Engine modules, added bottom-up so each module's dependencies exist first.
# See Plans/module-split-plan.md for the module graph.
add_subdirectory( Core )

# Not part of Fling::GameStack: a multiplayer game links it itself. Remote, a dev tool, uses its sockets
if( FLING_WITH_NETWORKING OR NOT DEFINE_SHIPPING )
    add_subdirectory( NetCore )
endif()

add_subdirectory( Resources )
add_subdirectory( AudioCore )
add_subdirectory( Engine )
add_subdirectory( Physics )
add_subdirectory( AudioGame )

# Remote control of a running game, and the fling command line tool (Skills/remote-control.md).
# Before the modules that register commands with it. Not in shipping builds.
if( NOT DEFINE_SHIPPING )
    add_subdirectory( Remote )
    add_subdirectory( FlingCli )
endif()

# The physics provider that FLING_PHYSICS_PROVIDER selects, and
# Fling::DefaultPhysicsProvider. Other providers are not configured or compiled.
# See CMake/FlingPhysicsProvider.cmake.
fling_add_selected_physics_provider()

# Reads compiled shaders. FlingShaderGen, the tool that writes the C++ headers of Graphics' shaders, uses it
add_subdirectory( ShaderReflect )
if( NOT FLING_SHADER_GEN )
    add_subdirectory( "${FLING_ROOT_DIR}/Tools/ShaderGen" "${CMAKE_BINARY_DIR}/Tools/ShaderGen" )
endif()

add_subdirectory( Graphics )
add_subdirectory( Application )

# Editor is a leaf. Only editor applications link it.
if( WITH_EDITOR_FLAG )
    add_subdirectory( Editor )
endif()

# The command line tool that reads profile captures (Skills/profiling.md)
if( FLING_PROFILER_ENABLED )
    add_subdirectory( FlingProf )
endif()

# What a game links: everything except the editor
add_library( FlingGameStack INTERFACE )
add_library( Fling::GameStack ALIAS FlingGameStack )
target_link_libraries( FlingGameStack INTERFACE Fling::Application )

# What an editor links: the game stack plus the editor
if( WITH_EDITOR_FLAG )
    add_library( FlingEditorStack INTERFACE )
    add_library( Fling::EditorStack ALIAS FlingEditorStack )
    target_link_libraries( FlingEditorStack INTERFACE Fling::GameStack Fling::Editor )
endif()
