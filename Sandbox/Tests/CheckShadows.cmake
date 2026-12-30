# Shadows (--shadows), rendered offscreen. Fails unless:
#
#   1. on and off draw different pictures, and the default is on;
#   2. with shadows on, the same blend points give the same bytes in every exec mode, and with frustum and occlusion
#      culling off: a mesh outside the view still throws its shadow into it.
#
# Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no display.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckShadows.cmake needs -D${_var}=..." )
	endif()
endforeach()

file( REMOVE_RECURSE "${OUT}" )
file( MAKE_DIRECTORY "${OUT}" )

# Meshes that move between ticks, and surfaces that move their vertices: the shadows are of the moved shapes
set( _points 20:0.5,45:0.25 )
set( _ticks 20 45 )
function( capture _name )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 320x180 --unattended --seed 1 --level Levels/SurfaceTest.json
			--screenshot "${OUT}/${_name}-{tick}.png" --screenshot-blend ${_points} ${ARGN}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _out
		ERROR_VARIABLE _out
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "${ARGN}: exit code ${_code}\n${_out}" )
	endif()
endfunction()

capture( default --exec direct --frames 60 --frames-per-tick 1 )
capture( on --shadows on --exec direct --frames 60 --frames-per-tick 1 )
capture( off --shadows off --exec direct --frames 60 --frames-per-tick 1 )
capture( inline --exec inline --frames 120 --frames-per-tick 2 )
capture( threaded --exec threaded --frames 240 --frames-per-tick 4 )
capture( noculling --frustum-culling off --occlusion-culling off --exec direct --frames 60 --frames-per-tick 1 )

foreach( _tick ${_ticks} )
	file( SHA256 "${OUT}/default-${_tick}.png" _default )
	file( SHA256 "${OUT}/off-${_tick}.png" _off )
	if( _default STREQUAL _off )
		message( FATAL_ERROR "Shadows off draws the same as on at tick ${_tick}" )
	endif()
	foreach( _name on inline threaded noculling )
		file( SHA256 "${OUT}/${_name}-${_tick}.png" _hash )
		if( NOT _hash STREQUAL _default )
			message( FATAL_ERROR "${OUT}/${_name}-${_tick}.png differs from default-${_tick}.png" )
		endif()
	endforeach()
endforeach()

message( STATUS "Shadows are the same in every exec mode and with culling on or off" )
