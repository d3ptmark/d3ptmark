#define AL_DISABLE_NOEXCEPT
#ifdef __APPLE__
#include <OpenAL/al.h>
#else
#include <AL/al.h>
#endif
#include "sound/snd_openal_source.h"
#include <stdio.h>

static int queries = 0;
static ALuint lastSource = 0;

extern "C" ALboolean AL_APIENTRY alIsSource( ALuint source ) {
	queries++;
	lastSource = source;
	return source == 42 ? AL_TRUE : AL_FALSE;
}

int main() {
	// Enpro's active emitters repeatedly stop their seven unassigned channels
	// while holding the shared sound mutex. No OpenAL query may reach zero.
	for ( int mix = 0; mix < 10000; mix++ ) {
		for ( int channel = 0; channel < 7; channel++ ) {
			if ( S_ALIsSource( 0 ) ) return 1;
		}
	}
	if ( queries != 0 ) return 2;
	if ( !S_ALIsSource( 42 ) || queries != 1 || lastSource != 42 ) return 3;
	if ( S_ALIsSource( 43 ) || queries != 2 || lastSource != 43 ) return 4;
	// Released/stolen sources become zero again; nonzero validity still comes
	// from the driver, never from a guessed range or an unchecked handle.
	if ( S_ALIsSource( 0 ) || queries != 2 ) return 5;
	puts( "OpenAL source sentinel and nonzero validity regression passed" );
	return 0;
}
