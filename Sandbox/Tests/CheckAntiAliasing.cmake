# Anti-aliasing (--anti-aliasing), rendered offscreen. Fails unless:
#
#   1. off, fxaa and fxaa-fast draw different pictures, and the default is fxaa;
#   2. with each method, the same blend points give the same bytes in every exec mode and at several frame rates;
#   3. off draws the bytes of Sandbox/Tests/Golden/*.png, which the renderer wrote before it had
#      anti-aliasing or shadows.
#
# Every run has shadows off: they are slow on a software driver, and CheckShadows.cmake is their test.
#
# A golden image holds for one driver only, so check 3 is skipped, with a message, on any other. To write the images
# again after a change that is meant to change the picture, run this script with -DUPDATE_GOLDEN=ON.
#
# Needs a Vulkan driver (a software one, such as llvmpipe, is enough) but no display.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder> [-DUPDATE_GOLDEN=ON]

# For IN_LIST
cmake_policy( SET CMP0057 NEW )

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckAntiAliasing.cmake needs -D${_var}=..." )
	endif()
endforeach()

file( REMOVE_RECURSE "${OUT}" )
file( MAKE_DIRECTORY "${OUT}" )

# Runs the Sandbox. The output goes to _output in the caller
function( run_sandbox )
	execute_process(
		COMMAND "${SANDBOX}" --offscreen --resolution 320x180 --unattended --seed 1 --shadows off ${ARGN}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _out
		ERROR_VARIABLE _out
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "${ARGN}: exit code ${_code}\n${_out}" )
	endif()
	set( _output "${_out}" PARENT_SCOPE )
endfunction()

function( require_same _first _second _why )
	file( SHA256 "${_first}" _a )
	file( SHA256 "${_second}" _b )
	if( NOT _a STREQUAL _b )
		message( FATAL_ERROR "${_why}: ${_first} and ${_second} differ" )
	endif()
endfunction()

# Exec modes and frame rates, for each method
set( _points 20:0.5,31:0.5,45:0.25 )
set( _ticks 20 31 45 )
set( _input Sandbox/Tests/Input/toggle_rotate_and_lights.input.jsonl )
foreach( _aa off fxaa fxaa-fast )
	foreach( _variant "direct|1" "inline|2" "threaded|4" )
		string( REPLACE "|" ";" _parts "${_variant}" )
		list( GET _parts 0 _exec )
		list( GET _parts 1 _fpt )
		math( EXPR _frames "60 * ${_fpt}" )
		run_sandbox( --anti-aliasing ${_aa} --exec ${_exec} --frames ${_frames} --frames-per-tick ${_fpt}
			--replay-input ${_input} --screenshot "${OUT}/${_aa}-${_exec}-{tick}.png" --screenshot-blend ${_points} )
		foreach( _tick ${_ticks} )
			require_same( "${OUT}/${_aa}-direct-${_tick}.png" "${OUT}/${_aa}-${_exec}-${_tick}.png"
				"Anti-aliasing ${_aa} depends on the exec mode or the frame rate" )
		endforeach()
	endforeach()
endforeach()
foreach( _tick ${_ticks} )
	set( _hashes "" )
	foreach( _aa off fxaa fxaa-fast )
		file( SHA256 "${OUT}/${_aa}-direct-${_tick}.png" _hash )
		if( _hash IN_LIST _hashes )
			message( FATAL_ERROR "Anti-aliasing ${_aa} draws the same as another method at tick ${_tick}" )
		endif()
		list( APPEND _hashes "${_hash}" )
	endforeach()
endforeach()

# Off against the golden images, and the default against fxaa. SurfaceTest has glow and emissive surfaces
set( _golden_dir "${ROOT}/Sandbox/Tests/Golden" )
foreach( _level LightingTest SurfaceTest )
	set( _name "no-aa-${_level}.png" )
	set( _run --level Levels/${_level}.json --frames 30 )
	run_sandbox( ${_run} --anti-aliasing off --screenshot "${OUT}/${_name}" )
	if( NOT _output MATCHES "Render device: ([^\r\n]*) \\(offscreen\\)" )
		message( FATAL_ERROR "No render device in the log:\n${_output}" )
	endif()
	set( _device "${CMAKE_MATCH_1}" )

	if( UPDATE_GOLDEN )
		file( COPY "${OUT}/${_name}" DESTINATION "${_golden_dir}" )
		file( WRITE "${_golden_dir}/device.txt" "${_device}\n" )
		continue()
	endif()

	file( STRINGS "${_golden_dir}/device.txt" _golden_device LIMIT_COUNT 1 )
	if( _device STREQUAL _golden_device )
		require_same( "${_golden_dir}/${_name}" "${OUT}/${_name}" "Anti-aliasing off does not draw the old pixels" )
	else()
		message( STATUS "Golden images skipped: they are from '${_golden_device}', this is '${_device}'" )
	endif()

	run_sandbox( ${_run} --screenshot "${OUT}/default-${_level}.png" )
	run_sandbox( ${_run} --anti-aliasing fxaa --screenshot "${OUT}/fxaa-${_level}.png" )
	require_same( "${OUT}/default-${_level}.png" "${OUT}/fxaa-${_level}.png" "The default is not fxaa" )
endforeach()

message( STATUS "Anti-aliasing captures are as expected" )
