# Records profile captures of the Sandbox in every exec mode and checks what is in them:
# each file is whole, FlingProf check-order finds the systems in the declared order, and the
# summary has the systems, the entity counts and the allocations. Then the profile key (F9, from an input
# file) starts and stops a capture. Skills/profiling.md
#
# -DSANDBOX=<exe> -DFLINGPROF=<exe> -DROOT=<repo root> -DOUT=<folder>
# Optional: -DOFFSCREEN=ON renders with Vulkan, and the capture must have the GPU passes too.
# Optional: -DMEMORY=OFF does not look for allocations (the sanitizers have their own operator new).
# Optional: -DHOT_RELOAD=ON also records a run that reloads the game library (Docs/hot-reload.md).
# Optional: -DREPLAY=OFF leaves out the key (no input replay in shipping builds).

cmake_minimum_required( VERSION 3.21 )

foreach( _var SANDBOX FLINGPROF ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckProfileCapture.cmake needs -D${_var}=..." )
	endif()
endforeach()

set( _render --null-render )
set( _modes direct inline threaded )
set( _frames 60 )
set( _expected Tick Tick.FlushCommands Engine.Transform Physics.Step Sandbox.Rotator Graphics.PublishSnapshot
	Ecs.Entities Component.Transform )
if( OFFSCREEN )
	set( _render --offscreen --resolution 320x180 )
	set( _modes threaded )
	set( _frames 8 )
	list( APPEND _expected G-buffer Upload Lighting Render.MeshesDrawn )
	# The summary has the 40 largest scopes. With the renderer there are more, and this one is among the smallest
	list( REMOVE_ITEM _expected Sandbox.Rotator )
else()
	# What the game added itself (Sandbox/Gameplay/src/Systems/MotionProbeSystem.cpp)
	list( APPEND _expected Sandbox.MotionProbe.Measure Sandbox.ProbedMeshes )
endif()

file( MAKE_DIRECTORY "${OUT}" )

function( run_sandbox _output )
	execute_process(
		COMMAND "${SANDBOX}" ${_render} --unattended --seed 1 ${ARGN}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _text
		ERROR_VARIABLE _text
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "Sandbox ${ARGN} exited with ${_code}:\n${_text}" )
	endif()
	set( ${_output} "${_text}" PARENT_SCOPE )
endfunction()

# The summary has a whole capture with this many frames, and every expected name
function( check_summary _file _frame_count )
	execute_process( COMMAND "${FLINGPROF}" summary "${_file}" --json
		RESULT_VARIABLE _code OUTPUT_VARIABLE _json ERROR_VARIABLE _error )
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "FlingProf summary ${_file} --json exited with ${_code}:\n${_error}" )
	endif()
	string( JSON _complete GET "${_json}" complete )
	string( JSON _dropped GET "${_json}" droppedEvents )
	string( JSON _errors GET "${_json}" order errorCount )
	string( JSON _checked GET "${_json}" order checked )
	if( NOT _complete OR NOT _dropped EQUAL 0 OR NOT _errors EQUAL 0 OR _checked EQUAL 0 )
		message( FATAL_ERROR "${_file}: complete ${_complete}, ${_dropped} dropped, order: ${_errors} errors in ${_checked}" )
	endif()
	string( JSON _count GET "${_json}" frames count )
	if( _frame_count AND NOT _count EQUAL _frame_count )
		message( FATAL_ERROR "${_file} has ${_count} frames, expected ${_frame_count}" )
	endif()
	foreach( _name IN LISTS _expected )
		string( FIND "${_json}" "\"name\": \"${_name}\"" _at )
		if( _at EQUAL -1 )
			message( FATAL_ERROR "${_file} does not have ${_name}" )
		endif()
	endforeach()
	if( NOT DEFINED MEMORY OR MEMORY )
		# The hook (fling_profile_memory) is in the game: a frame allocates and frees
		string( JSON _allocations GET "${_json}" threads 0 allocations )
		string( JSON _frees GET "${_json}" threads 0 frees )
		if( _allocations EQUAL 0 OR _frees EQUAL 0 )
			message( FATAL_ERROR "${_file} has ${_allocations} allocations and ${_frees} frees: is the memory hook linked?" )
		endif()
	endif()
	if( OFFSCREEN )
		string( JSON _gpu GET "${_json}" gpuFrames count )
		if( NOT _gpu EQUAL _count )
			message( FATAL_ERROR "${_file} has ${_gpu} GPU frames, expected ${_count}" )
		endif()
	endif()
endfunction()

foreach( _exec IN LISTS _modes )
	set( _capture "${OUT}/${_exec}.flingprof" )
	file( REMOVE "${_capture}" )
	# Frames 3 to 6. The game thread does not run in step with the frames, so the threaded run records every frame
	set( _range --profile-frames 3:6 )
	set( _count 4 )
	if( _exec STREQUAL "threaded" )
		set( _range "" )
		set( _count "" )
	endif()
	run_sandbox( _output --frames ${_frames} --exec ${_exec} --profile-capture "${_capture}" ${_range} )
	check_summary( "${_capture}" "${_count}" )
	foreach( _command "check-order" "summary" "scope|Tick" "frame|3" "export|${OUT}/${_exec}.json" )
		string( REPLACE "|" ";" _command "${_command}" )
		list( POP_FRONT _command _verb )
		execute_process(
			COMMAND "${FLINGPROF}" ${_verb} "${_capture}" ${_command}
			RESULT_VARIABLE _code
			OUTPUT_VARIABLE _output
			ERROR_VARIABLE _output
		)
		if( NOT _code EQUAL 0 )
			message( FATAL_ERROR "FlingProf ${_verb} ${_capture} exited with ${_code}:\n${_output}" )
		endif()
	endforeach()
endforeach()

# The game library loads after ticks 10 and 30. All game code in the capture is the library's, so its
# scopes, counters and allocations must reach the profiler in the executable. The second reload is in it too
if( HOT_RELOAD )
	set( _capture "${OUT}/hot-reload.flingprof" )
	file( REMOVE "${_capture}" )
	run_sandbox( _output --frames 60 --exec direct --hot-reload-at 10,30
		--profile-capture "${_capture}" --profile-frames 12:40 )
	set( _reload_scopes HotReload HotReload.Load HotReload.Swap HotReload.Migrate )
	list( APPEND _expected ${_reload_scopes} )
	check_summary( "${_capture}" 29 )
	list( REMOVE_ITEM _expected ${_reload_scopes} )
endif()

# A frame that never comes fails the run, so a script does not read an old file
execute_process(
	COMMAND "${SANDBOX}" ${_render} --unattended --seed 1 --frames 2 --exec direct
		--profile-capture "${OUT}/never.flingprof" --profile-frames 100:200
	WORKING_DIRECTORY "${ROOT}"
	RESULT_VARIABLE _code
	OUTPUT_VARIABLE _output
	ERROR_VARIABLE _output
)
if( NOT _code EQUAL 1 OR NOT _output MATCHES "--profile-frames: frame 100 did not run" )
	message( FATAL_ERROR "--profile-frames past the end exited with ${_code}, expected 1:\n${_output}" )
endif()

if( NOT DEFINED REPLAY OR REPLAY )
	run_sandbox( _output --frames 60 --exec direct --replay-input Sandbox/Tests/Input/profile_key.input.jsonl )
	if( NOT _output MATCHES "Profile capture saved to ([^\n]+)\\.flingprof" )
		message( FATAL_ERROR "The profile key made no capture:\n${_output}" )
	endif()
	set( _made "${CMAKE_MATCH_1}" )
	# Down at 0.5 s and at 1 s: the 15 frames between them, at 30 a second
	check_summary( "${_made}.flingprof" 15 )
	file( REMOVE "${_made}.flingprof" )
endif()

message( STATUS "Profile captures are right" )
