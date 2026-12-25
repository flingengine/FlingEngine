#pragma once

/**
 * Primitive import/export attributes used by generated per-module *API.h headers.
 * Do not use these directly on engine types — use CORE_API, GRAPHICS_API, etc.
 */

#if defined(_WIN32)
#	define FLING_LIB_EXPORT __declspec(dllexport)
#	define FLING_LIB_IMPORT __declspec(dllimport)
#elif defined(__GNUC__) && (__GNUC__ >= 4)
#	define FLING_LIB_EXPORT __attribute__((visibility("default")))
#	define FLING_LIB_IMPORT
#else
#	define FLING_LIB_EXPORT
#	define FLING_LIB_IMPORT
#endif

/**
 * On an engine variable that an inline function or a macro of a public header reads. A game library
 * (hot reload) uses the variable of the executable, and MSVC must know that when it compiles the
 * game code (FLING_GAME_CODE, from fling_add_game_code). A function does not need this.
 */
#if defined(_MSC_VER) && defined(FLING_GAME_CODE)
#	define FLING_ENGINE_DATA __declspec(dllimport)
#else
#	define FLING_ENGINE_DATA
#endif
