#ifndef __PT_GPU_TELEMETRY_LIBRARY_H__
#define __PT_GPU_TELEMETRY_LIBRARY_H__

#include <stddef.h>

#ifdef _WIN32
// The engine targets XP; runtime-loaded APIs need modern SDK declarations.
#undef WINVER
#undef _WIN32_WINNT
#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ptTelemetry {

#ifdef _WIN32
typedef HMODULE ptLibrary_t;

inline ptLibrary_t PT_LoadLibrary( const char *name ) {
	return LoadLibraryA( name );
}

inline void PT_FreeLibrary( ptLibrary_t library ) {
	if ( library ) {
		FreeLibrary( library );
	}
}

template <typename T>
bool PT_LoadSymbol( ptLibrary_t library, const char *name, T &function ) {
	function = reinterpret_cast<T>( reinterpret_cast<void *>( GetProcAddress( library, name ) ) );
	return function != NULL;
}
#else
typedef void *ptLibrary_t;

inline ptLibrary_t PT_LoadLibrary( const char *name ) {
	return dlopen( name, RTLD_NOW | RTLD_LOCAL );
}

inline void PT_FreeLibrary( ptLibrary_t library ) {
	if ( library ) {
		dlclose( library );
	}
}

template <typename T>
bool PT_LoadSymbol( ptLibrary_t library, const char *name, T &function ) {
	function = reinterpret_cast<T>( dlsym( library, name ) );
	return function != NULL;
}
#endif

}

#endif
