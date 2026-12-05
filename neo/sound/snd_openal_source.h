#ifndef __SND_OPENAL_SOURCE_H__
#define __SND_OPENAL_SOURCE_H__

// Zero is our unassigned-source sentinel. Apple's OpenAL implements even
// alIsSource(0) with an expensive thrown/caught exception inside the audio lock.
inline bool S_ALIsSource( ALuint source ) {
	return source != 0 && alIsSource( source ) != AL_FALSE;
}

#endif
