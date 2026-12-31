# fling: a command line tool that reads and changes a running game (--remote). It is a host
# tool, not a module: no game links it. The protocol and the client are in the Remote module.
add_executable( fling main.cpp )
fling_configure_target( fling )
fling_set_bin_output( fling )
target_link_libraries( fling PRIVATE Fling::Remote )
if( WIN32 )
	# CommandLineToArgvW
	target_link_libraries( fling PRIVATE shell32 )
endif()
