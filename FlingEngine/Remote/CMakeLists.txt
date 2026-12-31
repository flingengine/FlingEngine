# Remote module (dev tools): lets a program on the same computer call the commands of the
# running game's dev tools, over a socket that only this computer can reach. The fling command
# line tool is such a program. It has the server, the client and the protocol. It has no
# commands of its own: a module or a game adds them with a DevTool (Engine).
# Skills/remote-control.md has the rules.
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
