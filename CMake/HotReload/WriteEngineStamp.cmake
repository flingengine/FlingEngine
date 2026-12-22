# Writes FlingEngineStamp.h: FLING_ENGINE_STAMP_HASH, a hash of the engine headers in the list
# file HEADERS. OUT does not change when the hash does not, so nothing builds again.
file(STRINGS "${HEADERS}" _headers)
set(_all "")
foreach(_header IN LISTS _headers)
	if(EXISTS "${_header}")
		file(SHA256 "${_header}" _hash)
		string(APPEND _all "${_hash} ${_header}\n")
	endif()
endforeach()
string(SHA256 _stamp "${_all}")
string(SUBSTRING "${_stamp}" 0 16 _stamp)
file(CONFIGURE OUTPUT "${OUT}" CONTENT
"#pragma once

// Made by CMake/HotReload/WriteEngineStamp.cmake
#define FLING_ENGINE_STAMP_HASH \"@_stamp@\"
" @ONLY)
