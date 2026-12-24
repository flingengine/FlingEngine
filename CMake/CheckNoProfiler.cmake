# Fails when a binary has code of the profiler: a build with it compiled out (shipping) must have none.
# fling_check_no_profiler (FlingTargets.cmake) runs this after the link.
#
# -DBINARY=<exe> -DNM=<nm> -DCONFIG=<build type>

cmake_minimum_required( VERSION 3.21 )

if( CONFIG STREQUAL "Debug" )
	return()
endif()

execute_process( COMMAND "${NM}" -C "${BINARY}" OUTPUT_VARIABLE _symbols RESULT_VARIABLE _code ERROR_QUIET )
if( NOT _code EQUAL 0 OR NOT _symbols MATCHES "Fling::" )
	message( STATUS "Profiler check: ${BINARY} has no symbols to look at" )
	return()
endif()
string( REGEX MATCHALL "[^\n]*Fling::[A-Za-z:]*Profil[^\n]*" _found "${_symbols}" )
if( _found )
	list( JOIN _found "\n" _found )
	message( FATAL_ERROR "The profiler is compiled out (WITH_PROFILER=0), but ${BINARY} has:\n${_found}" )
endif()
message( STATUS "Profiler check: none in ${BINARY}" )
