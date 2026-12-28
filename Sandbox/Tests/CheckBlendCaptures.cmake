# Renders the same blend points (--screenshot-blend: tick N - 1 blended toward tick N by a
# factor) offscreen in every exec mode and at several frame rates, then fails unless every
# run wrote the same bytes. The picture of two ticks at one factor depends on nothing else:
# not on the frames before it, the frame rate, or the threads (Docs/time-and-ticks.md, "The
# blend factor"). Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no
# display. GPU blend (the default) is the reference; --gpu-blend off is checked against itself.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckBlendCaptures.cmake needs -D${_var}=..." )
	endif()
endforeach()

# Ticks 30 to 36 are one frame apart in the variants with 1 frame per tick: each file must have its own
# frame, also when all staging buffers of the capturer are in use
set( _points 20:0.5,30:0.5,31:0.5,32:0.5,33:0.5,34:0.5,35:0.5,36:0.5,45:0.25 )
set( _ticks 20 30 31 32 33 34 35 36 45 )
set( _input Sandbox/Tests/Input/toggle_rotate_and_lights.input.jsonl )
# name|exec|frames per tick|more flags
set( _variants
	"direct-1|direct|1|"
	"direct-3|direct|3|"
	"inline-2|inline|2|"
	"threaded-1|threaded|1|"
	"threaded-4|threaded|4|"
	"cpu-direct-1|direct|1|--gpu-blend off"
	"cpu-threaded-3|threaded|3|--gpu-blend off" )

file( REMOVE_RECURSE "${OUT}" )
file( MAKE_DIRECTORY "${OUT}" )
foreach( _variant ${_variants} )
	string( REPLACE "|" ";" _parts "${_variant}" )
	list( GET _parts 0 _name )
	list( GET _parts 1 _exec )
	list( GET _parts 2 _fpt )
	# A trailing empty field is not a list item
	set( _more "" )
	list( LENGTH _parts _count )
	if( _count GREATER 3 )
		list( GET _parts 3 _more )
	endif()
	separate_arguments( _more UNIX_COMMAND "${_more}" )
	math( EXPR _frames "60 * ${_fpt}" )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 320x180 --unattended --seed 1 --exec ${_exec}
			--frames ${_frames} --frames-per-tick ${_fpt} --replay-input ${_input}
			--screenshot "${OUT}/${_name}-{tick}.png" --screenshot-blend ${_points} ${_more}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _output
		ERROR_VARIABLE _output
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "${_name}: exit code ${_code}\n${_output}" )
	endif()
	foreach( _tick ${_ticks} )
		if( NOT EXISTS "${OUT}/${_name}-${_tick}.png" )
			message( FATAL_ERROR "${_name}: no capture of tick ${_tick}\n${_output}" )
		endif()
	endforeach()
endforeach()

# Every GPU blend run against direct-1, every CPU blend run against cpu-direct-1
foreach( _variant ${_variants} )
	string( REGEX MATCH "^[^|]+" _name "${_variant}" )
	set( _reference direct-1 )
	if( _name MATCHES "^cpu-" )
		set( _reference cpu-direct-1 )
	endif()
	foreach( _tick ${_ticks} )
		file( SHA256 "${OUT}/${_reference}-${_tick}.png" _want )
		file( SHA256 "${OUT}/${_name}-${_tick}.png" _got )
		if( NOT _want STREQUAL _got )
			message( FATAL_ERROR "The blend point of tick ${_tick} differs: ${_name} and ${_reference} "
				"(${OUT}/${_name}-${_tick}.png, ${OUT}/${_reference}-${_tick}.png)" )
		endif()
	endforeach()
endforeach()
message( STATUS "Blend points are the same in every exec mode and at every frame rate" )
