# Fails when a build has network code that it did not ask for.
# WITH_NETWORKING is 1 with FLING_WITH_NETWORKING, and in every build that is not shipping.
#
#   cmake -DWITH_NETWORKING=0|1 -DHAS_NETCORE=0|1 -DHAS_NETCORE_TESTS=0|1 -DGAME_STACK=a,b,... -P CheckNetworkingOption.cmake

cmake_minimum_required(VERSION 3.21)

foreach(_target IN ITEMS HAS_NETCORE HAS_NETCORE_TESTS)
	if(NOT "${${_target}}" STREQUAL "${WITH_NETWORKING}")
		message(FATAL_ERROR "The build must have NetCore: ${WITH_NETWORKING} (FLING_WITH_NETWORKING, or not DEFINE_SHIPPING), but ${_target} is '${${_target}}'")
	endif()
endforeach()

# Core and Application must be in the list, or the test looked at nothing
string(REPLACE "," ";" _links "${GAME_STACK}")
foreach(_expected IN ITEMS Core Application)
	if(NOT _expected IN_LIST _links)
		message(FATAL_ERROR "The libraries of Fling::GameStack were not found: '${GAME_STACK}'")
	endif()
endforeach()
if("NetCore" IN_LIST _links)
	message(FATAL_ERROR "Fling::GameStack links NetCore. A multiplayer game links it itself: ${GAME_STACK}")
endif()
