# Fling shader helper.
#
# Compile GLSL shaders to SPIR-V as part of the build:
#
#   fling_add_shaders(Sandbox
#       BASE_DIR     "${CMAKE_CURRENT_SOURCE_DIR}/Shaders"
#       SOURCES      Shaders/Water.vert Shaders/Water.frag
#       INCLUDE_DIRS Shaders/common
#   )
#
# Each source compiles to ${FLING_SHADER_OUTPUT_DIR}/<path relative to BASE_DIR>.spv,
# so Shaders/Water.vert above becomes Water.vert.spv. Two targets that write the
# same output path are a configure error.
#
# The shaders with one path and stem are one program: Water.vert and Water.frag are
# the program "Water". A .comp file is a program by itself. For each program,
# FlingShaderGen (Tools/ShaderGen) writes:
#
#   - build/GeneratedShaders/<Target>/Shaders/Water.h, which <Target> includes as
#     "Shaders/Water.h": the structs, bindings and layout of the program in C++
#   - ${FLING_SHADER_OUTPUT_DIR}/Water.program, which the engine compares with the
#     header and with the .spv files when it loads the program
#
# When two programs share a stage, name one of them. All SOURCES are then the stages
# of that one program, and a source that this target compiles already is used again:
#
#   fling_add_shaders(Sandbox BASE_DIR ... PROGRAM WaterFar SOURCES Shaders/Water.vert Shaders/Far.frag)
#
# Compile the surfaces of materials (Assets/Materials/*.surface) the same way:
#
#   fling_add_surfaces(Sandbox BASE_DIR "${FLING_ROOT_DIR}/Assets" SOURCES ${_surfaces})
#
# How to write and use a program or a surface: Skills/shaders.md.
#
# A shader recompiles when its source or a file it includes changes
# (glslangValidator --depfile). The engine shader folder (Assets/Shaders) is
# always on the include path, so any shader can #include "Lighting/Brdf.h".
#
# The compiled shaders are a dependency of <target>, and are also built by the
# default "all" build. glslangValidator comes from the Vulkan SDK (or the
# glslang-tools package on Linux). Set FLING_GLSLANG_VALIDATOR to override it.
# A cross build runs FlingShaderGen with CMAKE_CROSSCOMPILING_EMULATOR. Set
# FLING_SHADER_GEN to a FlingShaderGen of the build machine when there is no emulator.

set(FLING_SHADER_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/Shaders" CACHE INTERNAL "Compiled SPIR-V output folder")
set(FLING_SHADER_HEADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/GeneratedShaders" CACHE INTERNAL "C++ headers generated from the shaders")
set(FLING_ENGINE_SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Assets/Shaders" CACHE INTERNAL "Engine shader sources and shared shader headers")

function(_fling_find_glslang)
	if(FLING_GLSLANG_VALIDATOR)
		return()
	endif()

	find_program(FLING_GLSLANG_VALIDATOR
		NAMES glslangValidator
		HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
		DOC "glslangValidator used to compile shaders to SPIR-V"
	)

	if(NOT FLING_GLSLANG_VALIDATOR)
		message(FATAL_ERROR
			"glslangValidator was not found, so shaders cannot be compiled. "
			"Install the Vulkan SDK (Windows/macOS) or glslang-tools (Linux), "
			"or set FLING_GLSLANG_VALIDATOR to its path.")
	endif()
endfunction()

# The command and the dependency that run FlingShaderGen
function(_fling_find_shader_gen OUT_COMMAND OUT_DEPENDS)
	if(FLING_SHADER_GEN)
		set(${OUT_COMMAND} "${FLING_SHADER_GEN}" PARENT_SCOPE)
		set(${OUT_DEPENDS} "${FLING_SHADER_GEN}" PARENT_SCOPE)
	else()
		# CMake runs a target with the emulator when it is a cross build
		set(${OUT_COMMAND} FlingShaderGen PARENT_SCOPE)
		set(${OUT_DEPENDS} FlingShaderGen PARENT_SCOPE)
	endif()
endfunction()

# The custom target that builds the outputs of one call. A target can have more than one.
function(_fling_add_shader_target TARGET BASE_DIR OUTPUTS SOURCES)
	set(_shader_target "${TARGET}Shaders")
	set(_number 1)
	while(TARGET ${_shader_target})
		math(EXPR _number "${_number} + 1")
		set(_shader_target "${TARGET}Shaders${_number}")
	endwhile()
	add_custom_target(${_shader_target} ALL
		DEPENDS ${OUTPUTS}
		SOURCES ${SOURCES}
	)
	source_group(TREE "${BASE_DIR}" PREFIX "Shaders" FILES ${SOURCES})
	set_target_properties(${_shader_target} PROPERTIES FOLDER "Fling/Shaders")
	add_dependencies(${TARGET} ${_shader_target})
endfunction()

function(fling_add_shaders TARGET)
	cmake_parse_arguments(SHADERS
		""
		"BASE_DIR;PROGRAM"
		"SOURCES;INCLUDE_DIRS"
		${ARGN}
	)

	if(NOT TARGET ${TARGET})
		message(FATAL_ERROR "fling_add_shaders(${TARGET}): target does not exist. Call this after creating it.")
	endif()
	if(NOT SHADERS_BASE_DIR)
		message(FATAL_ERROR "fling_add_shaders(${TARGET}) requires BASE_DIR")
	endif()
	if(NOT SHADERS_SOURCES)
		message(FATAL_ERROR "fling_add_shaders(${TARGET}) requires SOURCES")
	endif()

	_fling_find_glslang()
	_fling_find_shader_gen(_gen _gen_depends)

	get_filename_component(_base_dir "${SHADERS_BASE_DIR}" ABSOLUTE)

	set(_include_flags "-I${FLING_ENGINE_SHADER_DIR}")
	foreach(_inc IN LISTS SHADERS_INCLUDE_DIRS)
		get_filename_component(_inc "${_inc}" ABSOLUTE)
		list(APPEND _include_flags "-I${_inc}")
	endforeach()

	set(_sources)
	set(_outputs)
	set(_programs)
	foreach(_src IN LISTS SHADERS_SOURCES)
		get_filename_component(_src "${_src}" ABSOLUTE)
		file(RELATIVE_PATH _rel "${_base_dir}" "${_src}")
		if(_rel MATCHES "^\\.\\./")
			message(FATAL_ERROR "fling_add_shaders(${TARGET}): ${_src} is not under BASE_DIR ${_base_dir}")
		endif()

		set(_out "${FLING_SHADER_OUTPUT_DIR}/${_rel}.spv")
		set(_dep "${CMAKE_CURRENT_BINARY_DIR}/ShaderDeps/${_rel}.d")
		get_filename_component(_out_dir "${_out}" DIRECTORY)
		get_filename_component(_dep_dir "${_dep}" DIRECTORY)

		if(SHADERS_PROGRAM)
			set(_program "${SHADERS_PROGRAM}")
		else()
			string(REGEX REPLACE "\\.[^./]*$" "" _program "${_rel}")
		endif()
		list(APPEND _programs "${_program}")
		string(MAKE_C_IDENTIFIER "${_program}" _program_id)
		list(APPEND _stages_${_program_id} --stage "${_rel}.spv" "${_out}")
		list(APPEND _spv_${_program_id} "${_out}")

		get_property(_owner GLOBAL PROPERTY "FLING_SHADER_OUTPUT_${_out}")
		if(SHADERS_PROGRAM AND _owner STREQUAL TARGET)
			continue()
		elseif(_owner)
			message(FATAL_ERROR
				"fling_add_shaders(${TARGET}): ${_rel}.spv is already compiled by ${_owner}. "
				"Rename the shader or put it in a subfolder.")
		endif()
		set_property(GLOBAL PROPERTY "FLING_SHADER_OUTPUT_${_out}" "${TARGET}")

		add_custom_command(
			OUTPUT "${_out}"
			COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out_dir}" "${_dep_dir}"
			COMMAND "${FLING_GLSLANG_VALIDATOR}" -V ${_include_flags} --depfile "${_dep}" -o "${_out}" "${_src}"
			DEPENDS "${_src}"
			DEPFILE "${_dep}"
			COMMENT "Compiling shader ${_rel}"
			VERBATIM
		)

		list(APPEND _sources "${_src}")
		list(APPEND _outputs "${_out}")
	endforeach()

	list(REMOVE_DUPLICATES _programs)
	set(_header_dir "${FLING_SHADER_HEADER_DIR}/${TARGET}")
	foreach(_program IN LISTS _programs)
		string(MAKE_C_IDENTIFIER "${_program}" _program_id)
		set(_program_file "${FLING_SHADER_OUTPUT_DIR}/${_program}.program")
		set(_header "${_header_dir}/Shaders/${_program}.h")
		# The header is a byproduct: it keeps its old time when its text is the same, so a change
		# inside main() compiles no C++
		add_custom_command(
			OUTPUT "${_program_file}"
			BYPRODUCTS "${_header}"
			COMMAND ${_gen} --name "${_program}" --program "${_program_file}" --header "${_header}"
				${_stages_${_program_id}}
			DEPENDS ${_spv_${_program_id}} ${_gen_depends}
			COMMENT "Reflecting shader program ${_program}"
			VERBATIM
		)
		list(APPEND _outputs "${_program_file}")
	endforeach()
	target_include_directories(${TARGET} PRIVATE "${_header_dir}")

	_fling_add_shader_target(${TARGET} "${_base_dir}" "${_outputs}" "${_sources}")
endfunction()

# Compile .surface files: a surface is the author's part of a G-buffer shader, and FlingShaderGen puts it into the
# templates in Assets/Shaders/Surface. BASE_DIR is the assets folder. Each surface makes
# ${FLING_SHADER_OUTPUT_DIR}/<path>.surface.vert.spv, .surface.frag.spv and .surface.program. HEADER also makes
# a C++ header (Shaders/<path>.h), which only the default surface needs: every surface has the same set 0.
#
# A shipped game has only the surfaces that the build compiled. A development build compiles a surface that is new or
# changed while it runs.
function(fling_add_surfaces TARGET)
	cmake_parse_arguments(SURFACES "HEADER" "BASE_DIR" "SOURCES" ${ARGN})
	if(NOT TARGET ${TARGET})
		message(FATAL_ERROR "fling_add_surfaces(${TARGET}): target does not exist. Call this after creating it.")
	endif()
	if(NOT SURFACES_BASE_DIR OR NOT SURFACES_SOURCES)
		message(FATAL_ERROR "fling_add_surfaces(${TARGET}) requires BASE_DIR and SOURCES")
	endif()

	_fling_find_glslang()
	_fling_find_shader_gen(_gen _gen_depends)
	get_filename_component(_base_dir "${SURFACES_BASE_DIR}" ABSOLUTE)
	set(_templates "${FLING_ENGINE_SHADER_DIR}/Surface/Surface.vert" "${FLING_ENGINE_SHADER_DIR}/Surface/Surface.frag"
		"${FLING_ENGINE_SHADER_DIR}/Surface/Forward.frag")
	set(_header_dir "${FLING_SHADER_HEADER_DIR}/${TARGET}")

	set(_sources)
	set(_outputs)
	foreach(_src IN LISTS SURFACES_SOURCES)
		get_filename_component(_src "${_src}" ABSOLUTE)
		file(RELATIVE_PATH _name "${_base_dir}" "${_src}")
		if(_name MATCHES "^\\.\\./" OR NOT _name MATCHES "\\.surface$")
			message(FATAL_ERROR
				"fling_add_surfaces(${TARGET}): ${_src} is not a .surface file under BASE_DIR ${_base_dir}")
		endif()
		set(_program_file "${FLING_SHADER_OUTPUT_DIR}/${_name}.program")
		get_property(_owner GLOBAL PROPERTY "FLING_SHADER_OUTPUT_${_program_file}")
		if(_owner)
			message(FATAL_ERROR "fling_add_surfaces(${TARGET}): ${_name} is already compiled by ${_owner}")
		endif()
		set_property(GLOBAL PROPERTY "FLING_SHADER_OUTPUT_${_program_file}" "${TARGET}")

		get_filename_component(_src_dir "${_src}" DIRECTORY)
		set(_text "${CMAKE_CURRENT_BINARY_DIR}/SurfaceSources/${_name}")
		set(_surface_flags --surface "${_src}" --templates "${FLING_ENGINE_SHADER_DIR}/Surface")
		add_custom_command(
			OUTPUT "${_text}.vert" "${_text}.frag"
			COMMAND ${_gen} --name "${_name}" ${_surface_flags} --assemble "${_text}"
			DEPENDS "${_src}" ${_templates} ${_gen_depends}
			COMMENT "Putting ${_name} into the surface templates"
			VERBATIM
		)

		set(_spv)
		set(_stages)
		foreach(_stage vert frag)
			set(_out "${FLING_SHADER_OUTPUT_DIR}/${_name}.${_stage}.spv")
			set(_dep "${CMAKE_CURRENT_BINARY_DIR}/ShaderDeps/${_name}.${_stage}.d")
			get_filename_component(_out_dir "${_out}" DIRECTORY)
			get_filename_component(_dep_dir "${_dep}" DIRECTORY)
			# The same options as ProgramCompiler::CompileSurface, so a running game makes the same code
			add_custom_command(
				OUTPUT "${_out}"
				COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out_dir}" "${_dep_dir}"
				COMMAND "${FLING_GLSLANG_VALIDATOR}" -V "-I${FLING_ENGINE_SHADER_DIR}" "-I${_src_dir}"
					--depfile "${_dep}" -o "${_out}" "${_text}.${_stage}"
				DEPENDS "${_text}.${_stage}"
				DEPFILE "${_dep}"
				COMMENT "Compiling surface ${_name} (${_stage})"
				VERBATIM
			)
			list(APPEND _spv "${_out}")
			list(APPEND _stages --stage "${_name}.${_stage}.spv" "${_out}")
		endforeach()

		set(_header_flags)
		set(_byproducts)
		if(SURFACES_HEADER)
			string(REGEX REPLACE "\\.surface$" ".h" _header "${_header_dir}/Shaders/${_name}")
			set(_header_flags --header "${_header}")
			set(_byproducts BYPRODUCTS "${_header}")
		endif()
		add_custom_command(
			OUTPUT "${_program_file}"
			${_byproducts}
			COMMAND ${_gen} --name "${_name}" ${_surface_flags} --program "${_program_file}" ${_header_flags} ${_stages}
			DEPENDS ${_spv} "${_src}" ${_templates} ${_gen_depends}
			COMMENT "Reflecting surface ${_name}"
			VERBATIM
		)
		list(APPEND _sources "${_src}")
		list(APPEND _outputs ${_spv} "${_program_file}")
	endforeach()
	if(SURFACES_HEADER)
		target_include_directories(${TARGET} PRIVATE "${_header_dir}")
	endif()
	_fling_add_shader_target(${TARGET} "${_base_dir}" "${_outputs}" "${_sources}")
endfunction()
