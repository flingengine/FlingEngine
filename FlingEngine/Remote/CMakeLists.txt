# Remote module (dev tools): lets a program on the same computer read and change the
# running game, over a socket that only this computer can reach. The fling command line
# tool is such a program. It has the server, the client, the list of commands, and the
# commands for the world. It depends on Engine only: a module above it (Graphics)
# registers its own commands. Skills/remote-control.md has the rules.
#
# Not configured in shipping builds (WITH_DEV_TOOLS in Core/CMakeLists.txt).

fling_add_module(Remote
	PUBLIC_DEPS
		Core
		Resources	# Requests and replies are Json
		Engine
)

if(WIN32)
	target_link_libraries(Remote PRIVATE ws2_32)
endif()
