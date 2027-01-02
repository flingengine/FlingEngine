# Application module: the top-level startup layer. Engine::Run starts every
# system, runs the main loop, and shuts down. It boots a game client, server,
# test, or editor application. Only a game's main() includes it. It must not
# include Editor headers: an editor is passed in as an IDebugUI.

fling_add_module(Application
	PUBLIC_DEPS
		AudioGame
		Engine
		Graphics
		Physics
)

# The physics provider that FLING_PHYSICS_PROVIDER picked (see FlingEngine/CMakeLists.txt)
target_link_libraries(Application PRIVATE Fling::DefaultPhysicsProvider)

# The server of --remote. Not in shipping builds
if(TARGET Remote)
	target_link_libraries(Application PRIVATE Fling::Remote)
endif()
