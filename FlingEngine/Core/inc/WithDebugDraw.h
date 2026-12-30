#pragma once

/**
 * WITH_DEBUG_DRAW: 1 when debug shapes (DebugDraw.h) are compiled in, 0 when they are not. The
 * default is 1 in a build with asserts (Debug) and 0 in a build with NDEBUG (Release).
 *
 * To select the value, define it for every module, in the CMakeLists.txt of the project:
 *
 *     target_compile_definitions(Core PUBLIC WITH_DEBUG_DRAW=1)
 *
 * Do not define it in a source file: the layout of World depends on it. Include this header in
 * each file that reads it, because an undefined macro is 0 without a warning.
 */
#ifndef WITH_DEBUG_DRAW
#ifdef NDEBUG
#define WITH_DEBUG_DRAW 0
#else
#define WITH_DEBUG_DRAW 1
#endif
#endif
