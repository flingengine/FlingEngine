# Renders Levels/RenderingTest.json (shadows, glass, holes, particles and many lights) at a fixed blend point, then
# fails unless:
#  - the clusters give the picture that a loop over every light gives,
#  - culling and the exec mode do not change the picture,
#  - turning shadows or anti-aliasing off does change it.
#
# It also fails when a run logs an error.
#
# Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no display.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckRendering.cmake needs -D${_var}=..." )
	endif()
endforeach()

set( _same
	"base|--exec direct"
	"no-light-culling|--exec direct --graphics LightCulling=off"
	"no-culling|--exec direct --occlusion-culling off --frustum-culling off"
	"threaded|--exec threaded"
)
set( _different
	"no-shadows|--exec direct --graphics Shadows=off"
	"no-anti-aliasing|--exec direct --anti-aliasing off"
)

file( REMOVE_RECURSE "${OUT}" )

function( render _run _hash_out )
	string( REPLACE "|" ";" _parts "${_run}" )
	list( GET _parts 0 _name )
	list( GET _parts 1 _flags )
	separate_arguments( _flags )
	file( MAKE_DIRECTORY "${OUT}/${_name}" )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 480x270 --unattended --frames 30 --seed 1
			--level Levels/RenderingTest.json --screenshot-blend 25:0.5
			--screenshot "${OUT}/${_name}/{tick}.png" ${_flags}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _out
		ERROR_VARIABLE _out
	)
	if( NOT _code EQUAL 0 OR _out MATCHES "\\[E\\]" )
		message( FATAL_ERROR "The run ${_name} exited with ${_code}, or logged an error:\n${_out}" )
	endif()
	file( GLOB _pictures "${OUT}/${_name}/*.png" )
	list( LENGTH _pictures _count )
	if( NOT _count EQUAL 1 )
		message( FATAL_ERROR "The run ${_name} wrote ${_count} pictures, not 1:\n${_out}" )
	endif()
	file( SHA256 "${_pictures}" _hash )
	set( ${_hash_out} "${_hash}" PARENT_SCOPE )
endfunction()

foreach( _run IN LISTS _same )
	render( "${_run}" _hash )
	if( NOT DEFINED _first )
		set( _first "${_hash}" )
	elseif( NOT _hash STREQUAL _first )
		message( FATAL_ERROR "The picture of '${_run}' is not the picture of the first run (see ${OUT})" )
	endif()
endforeach()
foreach( _run IN LISTS _different )
	render( "${_run}" _hash )
	if( _hash STREQUAL _first )
		message( FATAL_ERROR "The run '${_run}' changes nothing (see ${OUT})" )
	endif()
endforeach()

message( STATUS "The lighting is the same with and without clusters and culling, and in every exec mode" )
