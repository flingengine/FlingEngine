# FlingProf: a command line tool that reads profile captures (.flingprof). It is a host
# tool, not a module: no game links it. The code that reads and compares captures is in Core
# (Profiling/ProfileCapture.h), so other tools and the tests use the same.
add_executable( FlingProf main.cpp )
fling_configure_target( FlingProf )
fling_set_bin_output( FlingProf )
target_link_libraries( FlingProf PRIVATE Fling::Core )
