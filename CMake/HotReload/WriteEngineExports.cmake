# Writes the .def file OUT: the functions in namespace Fling that the object files in the list
# file OBJECTS define. EXE is the name of the executable that has them. The import library made
# from it lets a game library call them.
if(MSVC)
	# As CMake does for WINDOWS_EXPORT_ALL_SYMBOLS
	execute_process(COMMAND "${CMAKE_COMMAND}" -E __create_def "${OUT}.all" "${OBJECTS}" COMMAND_ERROR_IS_FATAL ANY)
	file(STRINGS "${OUT}.all" _lines REGEX "@Fling@@")
	set(_exports)
	foreach(_line IN LISTS _lines)
		# Only a name whose own scope is Fling: the text up to the first @@. An instance of a
		# template (?$) is not needed, because each side makes its own, but a singleton is
		string(FIND "${_line}" "@@" _end)
		string(SUBSTRING "${_line}" 0 ${_end} _scope)
		if(_scope MATCHES "@Fling$" AND (NOT _scope MATCHES "\\?\\$" OR _scope MATCHES "\\?Get@\\?\\$Singleton@"))
			list(APPEND _exports "${_line}")
		endif()
	endforeach()
else()
	file(STRINGS "${OBJECTS}" _objects)
	list(JOIN _objects "\"\n\"" _response)
	file(WRITE "${OUT}.rsp" "\"${_response}\"\n")
	execute_process(COMMAND "${NM}" --defined-only --extern-only --format=posix "@${OUT}.rsp"
		OUTPUT_VARIABLE _symbols COMMAND_ERROR_IS_FATAL ANY)
	string(REGEX MATCHALL "_ZNK?5Fling[A-Za-z0-9_]* [TBDR] " _symbols "${_symbols}")
	set(_exports)
	foreach(_symbol IN LISTS _symbols)
		string(REGEX REPLACE " .*" "" _name "${_symbol}")
		if(_symbol MATCHES " T $")
			list(APPEND _exports "\t${_name}")
		else()
			list(APPEND _exports "\t${_name} DATA")
		endif()
	endforeach()
endif()
list(REMOVE_DUPLICATES _exports)
list(SORT _exports)
list(LENGTH _exports _count)
if(_count EQUAL 0)
	message(FATAL_ERROR "No engine function found in the object files of ${OBJECTS}")
endif()
list(JOIN _exports "\n" _text)
# Not file(CONFIGURE): the names have @Fling@ in them, which it would replace
file(WRITE "${OUT}" "NAME \"${EXE}\"\nEXPORTS\n${_text}\n")
message(STATUS "${_count} engine functions for hot reload")
