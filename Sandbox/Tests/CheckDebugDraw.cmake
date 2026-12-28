# Renders one blend point of the physics test level offscreen, without and with
# --draw-colliders on, and fails unless:
#   - the collider wireframes change the picture,
#   - the picture with them is the same in every exec mode,
#   - every tick is the same with and without them (--dump-ticks): debug shapes are not
#     simulation state (Docs/debug-draw.md).
# Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no display.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckDebugDraw.cmake needs -D${_var}=..." )
	endif()
endforeach()

file( REMOVE_RECURSE "${OUT}" )
file( MAKE_DIRECTORY "${OUT}" )
# name|exec|draw colliders
foreach( _variant "off|direct|off" "on|direct|on" "on-inline|inline|on" "on-threaded|threaded|on" )
	string( REPLACE "|" ";" _parts "${_variant}" )
	list( GET _parts 0 _name )
	list( GET _parts 1 _exec )
	list( GET _parts 2 _draw )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 320x180 --unattended --seed 1 --exec ${_exec}
			--frames 30 --level Levels/PhysicsTest.json --draw-colliders ${_draw}
			--screenshot "${OUT}/${_name}.png" --screenshot-blend 20:0.5 --dump-ticks "${OUT}/${_name}.txt"
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _output
		ERROR_VARIABLE _output
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "${_name}: exit code ${_code}\n${_output}" )
	endif()
	if( _output MATCHES "this build has no debug shapes" )
		message( STATUS "This build has no debug shapes (WITH_DEBUG_DRAW is 0)" )
		return()
	endif()
	foreach( _ext png txt )
		if( NOT EXISTS "${OUT}/${_name}.${_ext}" )
			message( FATAL_ERROR "${_name}: no ${_name}.${_ext}\n${_output}" )
		endif()
		file( SHA256 "${OUT}/${_name}.${_ext}" _${_ext}_${_name} )
	endforeach()
	if( NOT _txt_${_name} STREQUAL _txt_off )
		message( FATAL_ERROR "The ticks of ${_name}.txt and off.txt differ in ${OUT}" )
	endif()
endforeach()

if( _png_on STREQUAL _png_off )
	message( FATAL_ERROR "--draw-colliders on drew nothing: on.png and off.png are the same in ${OUT}" )
endif()
foreach( _name on-inline on-threaded )
	if( NOT _png_${_name} STREQUAL _png_on )
		message( FATAL_ERROR "The debug shapes of ${_name}.png and on.png differ in ${OUT}" )
	endif()
endforeach()
message( STATUS "Debug shapes are drawn and do not change the simulation" )
