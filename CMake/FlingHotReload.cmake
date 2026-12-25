# Hot reload of game code (Docs/hot-reload.md, FLING_HOT_RELOAD in the root CMakeLists.txt).
#
# The game's sources compile once, into an object library. Two targets link the objects: the
# executable, and a small library next to it (<Game>Game.so or .dll) that the running game
# loads again after each build of it. The library has no copy of the engine: its engine calls
# go to the functions of the executable. So a build of the library after a gameplay change is
# one compile and one link, and it never waits for the executable, which Windows locks while
# it runs.

set(FLING_HOT_RELOAD_SCRIPTS "${CMAKE_CURRENT_LIST_DIR}/HotReload")

# The modules whose functions a game library can call. Not Editor: game code does not use it.
set(FLING_HOT_RELOAD_MODULES Core Resources Engine Physics Graphics Application)

# Fling::EngineStamp: FlingEngineStamp.h, with a hash of every public engine header. The
# executable and the game library must have the same one, because a changed header can change
# the layout of a class that both use. The hash is made at build time.
function(fling_add_engine_stamp)
	file(GLOB_RECURSE _headers CONFIGURE_DEPENDS
		"${FLING_ROOT_DIR}/FlingEngine/*/inc/*.h"
		"${FLING_ROOT_DIR}/FlingEngine/*/inc/*.hpp"
		"${FLING_ROOT_DIR}/FlingEngine/*/inc/*.inl"
	)
	list(SORT _headers)
	set(_dir "${CMAKE_BINARY_DIR}/Generated/EngineStamp")
	list(JOIN _headers "\n" _list)
	file(GENERATE OUTPUT "${_dir}/Headers.txt" CONTENT "${_list}\n")
	add_custom_command(
		OUTPUT "${_dir}/FlingEngineStamp.h"
		COMMAND ${CMAKE_COMMAND} "-DHEADERS=${_dir}/Headers.txt" "-DOUT=${_dir}/FlingEngineStamp.h"
			-P "${FLING_HOT_RELOAD_SCRIPTS}/WriteEngineStamp.cmake"
		DEPENDS ${_headers} "${_dir}/Headers.txt" "${FLING_HOT_RELOAD_SCRIPTS}/WriteEngineStamp.cmake"
		COMMENT "Hashing the engine headers for hot reload"
		VERBATIM
	)
	add_custom_target(FlingEngineStampFile DEPENDS "${_dir}/FlingEngineStamp.h")
	set_target_properties(FlingEngineStampFile PROPERTIES FOLDER "Fling")

	# The options that change the engine's classes, and the compiler, are in the stamp too
	set(_build "$<CXX_COMPILER_ID>-$<CXX_COMPILER_VERSION>-$<CONFIG>")
	string(APPEND _build "-${WITH_IMGUI_FLAG}-${WITH_EDITOR_FLAG}-${WITH_CRASH_HANDLER_FLAG}-${FLING_PROFILER_ENABLED}")
	add_library(FlingEngineStamp INTERFACE)
	add_library(Fling::EngineStamp ALIAS FlingEngineStamp)
	add_dependencies(FlingEngineStamp FlingEngineStampFile)
	target_include_directories(FlingEngineStamp INTERFACE "${_dir}")
	target_compile_definitions(FlingEngineStamp INTERFACE "FLING_ENGINE_STAMP_BUILD=\"${_build}\"")
endfunction()

# Windows: the library needs an import library that names the executable. It cannot come from
# the link of the executable, which fails while the game runs. So one .def file, made from the
# engine's object files, gives the import library, and the exports of the executable.
function(_fling_make_engine_exports TARGET OUT_DEF OUT_IMPORT)
	set(_dir "${CMAKE_CURRENT_BINARY_DIR}/HotReload/$<CONFIG>")
	set(_objects)
	foreach(_module IN LISTS FLING_HOT_RELOAD_MODULES)
		list(APPEND _objects "$<TARGET_OBJECTS:${_module}>")
	endforeach()
	file(GENERATE OUTPUT "${_dir}/EngineObjects.txt" CONTENT "$<JOIN:${_objects},\n>\n")

	set(_def "${_dir}/${TARGET}.def")
	set(_import "${_dir}/${TARGET}Engine.lib")
	if(MSVC)
		string(TOLOWER "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" _machine)
		set(_import_command "${CMAKE_AR}" /nologo "/def:${_def}" "/out:${_import}" "/machine:${_machine}")
	else()
		set(_import_command "${CMAKE_DLLTOOL}" -d "${_def}" -l "${_import}")
	endif()
	add_custom_command(
		OUTPUT "${_def}" "${_import}"
		COMMAND ${CMAKE_COMMAND}
			"-DOBJECTS=${_dir}/EngineObjects.txt" "-DEXE=$<TARGET_FILE_NAME:${TARGET}>" "-DOUT=${_def}"
			"-DMSVC=${MSVC}" "-DNM=${CMAKE_NM}"
			-P "${FLING_HOT_RELOAD_SCRIPTS}/WriteEngineExports.cmake"
		COMMAND ${_import_command}
		DEPENDS ${FLING_HOT_RELOAD_MODULES} "${_objects}" "${_dir}/EngineObjects.txt"
			"${FLING_HOT_RELOAD_SCRIPTS}/WriteEngineExports.cmake"
		COMMAND_EXPAND_LISTS
		COMMENT "Listing the engine functions that ${TARGET}Game can call"
		VERBATIM
	)
	add_custom_target(${TARGET}EngineExports DEPENDS "${_def}" "${_import}")
	set_target_properties(${TARGET}EngineExports PROPERTIES FOLDER "Fling")
	set(${OUT_DEF} "${_def}" PARENT_SCOPE)
	set(${OUT_IMPORT} "${_import}" PARENT_SCOPE)
endfunction()

# Add a game's code to its executable, and make the library for hot reload when it is on.
#
#   fling_add_game_code(Sandbox
#       GAME     Sandbox::Game     # the class that derives from Fling::Game
#       HEADER   SandboxGame.h     # the header that declares it
#       INCLUDES Gameplay/inc
#       SOURCES  ${_game_sources}
#   )
#
# TARGET is the executable. Its other sources (main, the editor) are not reloaded. They must
# not use the game's component types directly, because a reload can change the layout of one:
# they read them by reflection (World::GetTypes).
function(fling_add_game_code TARGET)
	cmake_parse_arguments(CODE "" "GAME;HEADER" "INCLUDES;SOURCES" ${ARGN})
	target_include_directories(${TARGET} PRIVATE ${CODE_INCLUDES})
	if(NOT FLING_HOT_RELOAD_ENABLED)
		target_sources(${TARGET} PRIVATE ${CODE_SOURCES})
		return()
	endif()

	set(_entry "${CMAKE_CURRENT_BINARY_DIR}/HotReload/${TARGET}Module.cpp")
	file(CONFIGURE OUTPUT "${_entry}" CONTENT
"// Made by fling_add_game_code (CMake/FlingHotReload.cmake)
#include \"GameModule.h\"
#include \"@CODE_HEADER@\"

FLING_GAME_MODULE(@CODE_GAME@)
" @ONLY)

	set(_code "${TARGET}Gameplay")
	add_library(${_code} OBJECT ${CODE_SOURCES} "${_entry}")
	fling_configure_target(${_code})
	target_include_directories(${_code} PRIVATE ${CODE_INCLUDES})
	# FLING_ENGINE_DATA (FlingLibExports.h)
	target_compile_definitions(${_code} PRIVATE FLING_GAME_CODE)
	target_link_libraries(${_code} PRIVATE Fling::GameStack Fling::EngineStamp)
	# Hidden: two loaded builds of the game must not share a function or a static
	set_target_properties(${_code} PROPERTIES
		CXX_VISIBILITY_PRESET hidden
		VISIBILITY_INLINES_HIDDEN ON
	)
	target_sources(${TARGET} PRIVATE $<TARGET_OBJECTS:${_code}>)

	set(_library "${TARGET}Game")
	add_library(${_library} MODULE $<TARGET_OBJECTS:${_code}>)
	set_target_properties(${_library} PROPERTIES
		PREFIX ""
		LINKER_LANGUAGE CXX
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
	)

	if(WIN32)
		_fling_make_engine_exports(${TARGET} _def _import)
		add_dependencies(${_library} ${TARGET}EngineExports)
		add_dependencies(${TARGET} ${TARGET}EngineExports)
		target_link_libraries(${_library} PRIVATE "${_import}")
		if(MSVC)
			# The game's objects import the engine's variables. In the executable they are its own, which
			# the linker allows, with a warning
			target_link_options(${TARGET} PRIVATE "/DEF:${_def}" /IGNORE:4217 /IGNORE:4286)
		else()
			target_link_libraries(${TARGET} PRIVATE "${_def}")
		endif()
		set_property(TARGET ${TARGET} APPEND PROPERTY LINK_DEPENDS "${_def}")
		set_property(TARGET ${_library} APPEND PROPERTY LINK_DEPENDS "${_import}")
	else()
		# Every engine function is in the executable, also one that no code calls yet, and the
		# library finds them there
		set(_whole)
		foreach(_module IN LISTS FLING_HOT_RELOAD_MODULES)
			string(APPEND _whole " \"$<TARGET_FILE:${_module}>\"")
		endforeach()
		target_link_options(${TARGET} PRIVATE "SHELL:-Wl,--whole-archive${_whole} -Wl,--no-whole-archive")
		set_target_properties(${TARGET} PROPERTIES ENABLE_EXPORTS ON)
	endif()

	# The running game looks at this file, not at the library, which the linker writes in steps
	add_custom_command(TARGET ${_library} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E touch "$<TARGET_FILE:${_library}>.ready"
		VERBATIM
	)
	# A build of everything makes the executable last. So a library that is newer than the
	# executable has newer game code, and the executable starts with that code.
	add_dependencies(${TARGET} ${_library})
endfunction()
