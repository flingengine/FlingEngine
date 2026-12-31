# Transparent and cutout surfaces and particles, rendered offscreen. Fails unless the same blend points give the same bytes in every
# exec mode, and with frustum and occlusion culling off.
#
# Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no display.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckTransparency.cmake needs -D${_var}=..." )
	endif()
endforeach()

file( REMOVE_RECURSE "${OUT}" )
file( MAKE_DIRECTORY "${OUT}" )

# A transparent cube and a cutout cube that fall, so both move between ticks, and a campfire
set( _points 10:0.5,45:0.25 )
set( _ticks 10 45 )
function( capture _name )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 320x180 --unattended --seed 1
			--level Levels/TransparencyTest.json --screenshot "${OUT}/${_name}-{tick}.png"
			--screenshot-blend ${_points} ${ARGN}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _out
		ERROR_VARIABLE _out
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "${ARGN}: exit code ${_code}\n${_out}" )
	endif()
endfunction()

capture( direct --exec direct --frames 60 --frames-per-tick 1 )
capture( inline --exec inline --frames 120 --frames-per-tick 2 )
capture( threaded --exec threaded --frames 240 --frames-per-tick 4 )
capture( noculling --frustum-culling off --occlusion-culling off --exec direct --frames 60 --frames-per-tick 1 )

foreach( _tick ${_ticks} )
	file( SHA256 "${OUT}/direct-${_tick}.png" _direct )
	foreach( _name inline threaded noculling )
		file( SHA256 "${OUT}/${_name}-${_tick}.png" _hash )
		if( NOT _hash STREQUAL _direct )
			message( FATAL_ERROR "${OUT}/${_name}-${_tick}.png differs from direct-${_tick}.png" )
		endif()
	endforeach()
endforeach()

message( STATUS "Transparent and cutout surfaces are the same in every exec mode and with culling on or off" )
