# Light culling (--light-culling), rendered offscreen. Fails unless a level with many point lights draws the same bytes
# with it on and off.
#
# Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no display.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckLightCulling.cmake needs -D${_var}=..." )
	endif()
endforeach()

file( REMOVE_RECURSE "${OUT}" )
file( MAKE_DIRECTORY "${OUT}" )

# 128 point lights that move
foreach( _name on off )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 320x180 --unattended --seed 1 --level Levels/LightingTest.json
			--shadows off --light-culling ${_name} --frames 30 --frames-per-tick 1 --screenshot "${OUT}/${_name}.png"
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _out
		ERROR_VARIABLE _out
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "--light-culling ${_name}: exit code ${_code}\n${_out}" )
	endif()
	file( SHA256 "${OUT}/${_name}.png" _${_name} )
endforeach()

if( NOT _on STREQUAL _off )
	message( FATAL_ERROR "${OUT}/on.png differs from off.png" )
endif()
message( STATUS "Light culling changes no pixel" )
