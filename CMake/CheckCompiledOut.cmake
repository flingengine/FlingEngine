# Fails when a binary has code of a feature that is compiled out (the profiler, debug shapes).
# fling_check_compiled_out (FlingTargets.cmake) runs this after the link.
#
# -DBINARY=<exe> -DNM=<nm> -DCONFIG=<build type> -DDEFINE=<the define that is 0> -DPATTERN=<regex of its symbols>
# -DENABLED=<1 when the build defines it as 1: there is nothing to check>

cmake_minimum_required( VERSION 3.21 )

if( ENABLED OR CONFIG STREQUAL "Debug" )
	return()
endif()

execute_process( COMMAND "${NM}" -C "${BINARY}" OUTPUT_VARIABLE _symbols RESULT_VARIABLE _code ERROR_QUIET )
if( NOT _code EQUAL 0 OR NOT _symbols MATCHES "Fling::" )
	message( STATUS "${DEFINE} check: ${BINARY} has no symbols to look at" )
	return()
endif()
string( REGEX MATCHALL "[^\n]*${PATTERN}[^\n]*" _found "${_symbols}" )
if( _found )
	list( JOIN _found "\n" _found )
	message( FATAL_ERROR "${DEFINE} is 0, but ${BINARY} has:\n${_found}" )
endif()
message( STATUS "${DEFINE} check: none in ${BINARY}" )
