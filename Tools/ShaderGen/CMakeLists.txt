# FlingShaderGen: a build tool that reads the compiled shaders of a program and writes its C++ header and its
# .program file. fling_add_shaders (CMake/FlingShaders.cmake) runs it. It runs on the build machine: a cross
# build runs it with CMAKE_CROSSCOMPILING_EMULATOR, or uses a host build of it (FLING_SHADER_GEN).

add_executable(FlingShaderGen src/ShaderGen.cpp)
target_link_libraries(FlingShaderGen PRIVATE Fling::ShaderReflect)
set_target_properties(FlingShaderGen PROPERTIES FOLDER "Fling/Tools")
fling_configure_target(FlingShaderGen)
fling_set_bin_output(FlingShaderGen)
