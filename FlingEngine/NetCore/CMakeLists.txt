# NetCore module: sockets, transports, the packet protocol, streams and the serializer. It moves
# bytes between machines and depends on Core only: it does not know what an entity, a component or
# a sim frame is. A shipping build has it only with FLING_WITH_NETWORKING. Design: Plans/net-core.md.

fling_add_module(NetCore
	PUBLIC_DEPS Core
)

if(WIN32)
	target_link_libraries(NetCore PRIVATE ws2_32 bcrypt winhttp)
endif()
