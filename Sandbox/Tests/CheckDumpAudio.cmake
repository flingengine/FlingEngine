# Runs Levels/AudioTest.json headless with --dump-audio, and fails unless two runs give the same WAV file, the file has
# the length of the run, and it is not silent: a run with --volume 0 must give another file of the same length.
#
# -DSANDBOX=<exe> -DROOT=<repo root> -DOUT=<folder>
# Optional: -DINPUT=<input file to replay>, relative to ROOT

foreach( _var SANDBOX ROOT OUT )
	if( NOT DEFINED ${_var} )
		message( FATAL_ERROR "CheckDumpAudio.cmake needs -D${_var}=..." )
	endif()
endforeach()
set( _input_args "" )
if( INPUT )
	list( APPEND _input_args --replay-input "${INPUT}" )
endif()

file( MAKE_DIRECTORY "${OUT}" )

function( run_dump _name )
	set( _wav "${OUT}/${_name}.wav" )
	file( REMOVE "${_wav}" )
	execute_process(
		COMMAND "${SANDBOX}" --null-render --unattended --exec direct --frames 120 --seed 1
			--level Levels/AudioTest.json ${_input_args} --dump-audio "${_wav}" ${ARGN}
		WORKING_DIRECTORY "${ROOT}"
		RESULT_VARIABLE _code
		OUTPUT_VARIABLE _output
		ERROR_VARIABLE _output
	)
	if( NOT _code EQUAL 0 )
		message( FATAL_ERROR "The run '${_name}' exited with ${_code}:\n${_output}" )
	endif()
	# A header of 44 bytes, then 4 s of 48 kHz stereo with 16 bits: 768000 bytes. A tick is not a whole number of
	# nanoseconds, so the end can be one frame early
	file( SIZE "${_wav}" _size )
	if( _size LESS 768036 OR _size GREATER 768044 )
		message( FATAL_ERROR "${_wav} has ${_size} bytes, expected 768044" )
	endif()
	file( SHA256 "${_wav}" _sha256 )
	set( ${_name}_sha256 ${_sha256} PARENT_SCOPE )
endfunction()

run_dump( first )
run_dump( second )
run_dump( silent --volume 0 )
if( NOT first_sha256 STREQUAL second_sha256 )
	message( FATAL_ERROR "Two runs gave different sound: compare ${OUT}/first.wav with ${OUT}/second.wav" )
endif()
if( first_sha256 STREQUAL silent_sha256 )
	message( FATAL_ERROR "${OUT}/first.wav is silent" )
endif()
message( STATUS "The sound is the same in each run, and it is not silent" )
