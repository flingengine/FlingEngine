# Fails when a file of NetCore that is not a .cpp file in src/Platform includes a header of the OS or of an
# OS library. Code that uses NetCore must never see them.
#
#   cmake -DSOURCE_ROOT=<repo> -P CheckOsHeaders.cmake
#   cmake -DSELF_TEST=ON -P CheckOsHeaders.cmake      (checks the pattern itself)

cmake_minimum_required(VERSION 3.21)

# Platform.h includes Windows.h
set(_names "winsock2?|ws2[a-z]*|ws2tcpip|mswsock|mstcpip|windows|winhttp|bcrypt|iphlpapi|netdb|poll|unistd|fcntl|dlfcn|ifaddrs|Platform")
set(_pattern "#[ \t]*include[ \t]*[<\"]((sys|netinet|arpa|net|linux|curl)/[^>\"]*|(${_names})\\.h)[>\"]")

function(fling_has_os_header _text _output)
	string(TOLOWER "${_text}" _lower)
	string(TOLOWER "${_pattern}" _lower_pattern)
	if(_lower MATCHES "${_lower_pattern}")
		set(${_output} "${CMAKE_MATCH_0}" PARENT_SCOPE)
	else()
		set(${_output} "" PARENT_SCOPE)
	endif()
endfunction()

if(SELF_TEST)
	foreach(_sample IN ITEMS "#include <winsock2.h>" "#include <WS2tcpip.h>" "#  include <sys/socket.h>"
			"#include <Windows.h>" "#include \"Platform.h\"" "#include <curl/curl.h>" "#include <winhttp.h>"
			"#include <netinet/in.h>")
		fling_has_os_header("${_sample}" _hit)
		if(NOT _hit)
			message(FATAL_ERROR "Not found: ${_sample}")
		endif()
	endforeach()
	foreach(_sample IN ITEMS "#include \"PlatformTime.h\"" "#include <span>" "#include \"NetTransport.h\""
			"#include \"Platform/HostLookup.h\"" "// winsock2.h")
		fling_has_os_header("${_sample}" _hit)
		if(_hit)
			message(FATAL_ERROR "Wrongly found: ${_sample}")
		endif()
	endforeach()
	return()
endif()

set(_module "${SOURCE_ROOT}/FlingEngine/NetCore")
file(GLOB_RECURSE _files RELATIVE "${_module}" "${_module}/inc/*" "${_module}/src/*")
list(FILTER _files EXCLUDE REGEX "^src/Platform/.*\\.cpp$")
list(LENGTH _files _count)
if(_count LESS 5)
	message(FATAL_ERROR "Found only ${_count} files under ${_module}")
endif()

set(_problems "")
foreach(_file IN LISTS _files)
	file(READ "${_module}/${_file}" _text)
	fling_has_os_header("${_text}" _hit)
	if(_hit)
		list(APPEND _problems "${_file}: ${_hit}")
	endif()
endforeach()
if(_problems)
	list(JOIN _problems "\n  " _text)
	message(FATAL_ERROR "Only the .cpp files in FlingEngine/NetCore/src/Platform include OS headers:\n  ${_text}")
endif()
message(STATUS "No OS header in ${_count} files")
