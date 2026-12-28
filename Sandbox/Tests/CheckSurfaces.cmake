# Renders Levels/SurfaceTest.json at fixed blend points with culling on and off and in each exec mode, then fails
# unless every run gave the same pictures. A surface that moves its vertices must not lose a mesh to culling, and its
# time comes from the ticks. Two blend points must differ: the waves move.
#
# It also fails when a run logs an error, for example a surface that does not compile.
#
# Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no display.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckSurfaces.cmake needs -D${_var}=..." )
	endif()
endforeach()

set( _runs
	"base|--exec direct"
	"no-occlusion|--exec direct --occlusion-culling off"
	"no-frustum|--exec direct --frustum-culling off"
	"no-culling|--exec direct --occlusion-culling off --frustum-culling off"
	"inline|--exec inline"
	"threaded|--exec threaded"
)

file( REMOVE_RECURSE "${OUT}" )
foreach( _run IN LISTS _runs )
	string( REPLACE "|" ";" _parts "${_run}" )
	list( GET _parts 0 _name )
	list( GET _parts 1 _flags )
	separate_arguments( _flags )
	file( MAKE_DIRECTORY "${OUT}/${_name}" )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 480x270 --unattended --frames 30 --seed 1
			--level Levels/SurfaceTest.json --screenshot-blend 10:0.5,20:0.25,25:0.75
			--screenshot "${OUT}/${_name}/{tick}.png" ${_flags}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _out
		ERROR_VARIABLE _out
	)
	if( NOT _code EQUAL 0 OR _out MATCHES "\\[E\\]" )
		message( FATAL_ERROR "The run ${_name} exited with ${_code}, or logged an error:\n${_out}" )
	endif()
	file( GLOB _pictures RELATIVE "${OUT}/${_name}" "${OUT}/${_name}/*.png" )
	list( LENGTH _pictures _count )
	if( NOT _count EQUAL 3 )
		message( FATAL_ERROR "The run ${_name} wrote ${_count} pictures, not 3:\n${_out}" )
	endif()
	set( _hashes "" )
	foreach( _picture IN LISTS _pictures )
		file( SHA256 "${OUT}/${_name}/${_picture}" _hash )
		list( APPEND _hashes "${_hash}" )
	endforeach()
	if( NOT DEFINED _first )
		set( _first "${_hashes}" )
		list( GET _hashes 0 _one )
		list( GET _hashes 1 _two )
		if( _one STREQUAL _two )
			message( FATAL_ERROR "The waves do not move: two blend points have the same picture" )
		endif()
	elseif( NOT _hashes STREQUAL _first )
		message( FATAL_ERROR "The pictures of ${_name} are not the pictures of the first run (see ${OUT})" )
	endif()
endforeach()

message( STATUS "Surfaces are the same with and without culling, and in every exec mode" )
