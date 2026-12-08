#include <atomic>

#include "sys/platform.h"
#include "renderer_pt/pt_live_telemetry.h"
#include "sys/sys_sdl.h"

/*
========================
PT_TelemetrySensorReason
========================
*/
idStr PT_TelemetrySensorReason( const idStr &reasons, ptGpuSensor_t sensor ) {
	const idStr key = idStr( ptGpuSensorNames[sensor] ) + ":";
	for ( int start = 0; start < reasons.Length(); ) {
		int end = reasons.Find( ";", true, start );
		if ( end < 0 ) {
			end = reasons.Length();
		}
		if ( end - start >= key.Length() && reasons.Mid( start, key.Length() ) == key ) {
			return reasons.Mid( start + key.Length(), end - start - key.Length() );
		}
		start = end + 1;
	}
	return "";
}

/*
========================
ptTelemetryHistory_t::Add
========================
*/
void ptTelemetryHistory_t::Add( double seconds, const ptGpuTelemetrySample_t &sample ) {
	entries[next].seconds = seconds;
	entries[next].sample  = sample;
	next				  = ( next + 1 ) % CAPACITY;
	if ( count < CAPACITY ) {
		count++;
	}
	sequence++;
}

/*
========================
ptTelemetryHistory_t::Get
========================
*/
const ptTelemetryHistory_t::entry_t &ptTelemetryHistory_t::Get( int index ) const {
	assert( index >= 0 && index < count );
	return entries[( next - count + index + CAPACITY ) % CAPACITY];
}

struct idLiveTelemetry::state_t {
	std::atomic<bool> stop{ false };
	SDL_Thread		 *thread = NULL;
#ifdef D3_SDL3
	SDL_Mutex *mutex = NULL;
#else
	SDL_mutex *mutex = NULL;
#endif
	idGpuTelemetry		*gpu = NULL, *cpu = NULL;
	ptTelemetryHistory_t history;

	static int SDLCALL Worker( void *opaque ) {
		state_t		&s	   = *(state_t *)opaque;
		const Uint32 start = SDL_GetTicks();
		while ( !s.stop.load() ) {
			const Uint32		   tick = SDL_GetTicks();
			ptGpuTelemetrySample_t sample;
			sample.Clear();
			if ( s.gpu ) {
				s.gpu->Sample( sample );
			}
			if ( s.cpu ) {
				s.cpu->Sample( sample );
			}
			SDL_LockMutex( s.mutex );
			s.history.Add( (Uint32)( tick - start ) * 0.001, sample );
			SDL_UnlockMutex( s.mutex );
			// Include sensor-read time in the interval; bound shutdown latency.
			while ( !s.stop.load() && (Uint32)( SDL_GetTicks() - tick ) < 1000 ) {
				SDL_Delay( 50 );
			}
		}
		return 0;
	}
};

/*
========================
idLiveTelemetry::idLiveTelemetry
========================
*/
idLiveTelemetry::idLiveTelemetry()
	: state( NULL ) {
}

/*
========================
idLiveTelemetry::~idLiveTelemetry
========================
*/
idLiveTelemetry::~idLiveTelemetry() {
	Stop();
}

/*
========================
idLiveTelemetry::Stop
========================
*/
void idLiveTelemetry::Stop() {
	if ( !state ) {
		return;
	}
	state->stop.store( true );
	if ( state->thread ) {
		SDL_WaitThread( state->thread, NULL );
	}
	delete state->gpu;
	delete state->cpu;
	if ( state->mutex ) {
		SDL_DestroyMutex( state->mutex );
	}
	delete state;
	state = NULL;
}

/*
========================
idLiveTelemetry::Start
========================
*/
bool idLiveTelemetry::Start( const ptGpuTelemetryTarget_t &target, const char *snapshot ) {
	Stop();
	info  = ptLiveTelemetryInfo_t();
	state = new state_t;
	idStr failure;
	if ( !target.name.IsEmpty() || !target.pciBusId.IsEmpty() || target.vendorId ) {
		state->gpu = PT_GPU_OpenTelemetry( target, failure, snapshot );
	} else {
		failure = "rendering GPU unknown";
	}
	if ( !state->gpu ) {
		info.failure = "gpu: " + failure;
	}
	state->cpu = PT_CPU_OpenTelemetry( failure );
	if ( !state->cpu ) {
		if ( !info.failure.IsEmpty() ) {
			info.failure += "; ";
		}
		info.failure += "cpu: " + failure;
	}
	idGpuTelemetry *providers[] = { state->gpu, state->cpu };
	for ( idGpuTelemetry *provider : providers ) {
		if ( !provider ) {
			continue;
		}
		if ( !info.source.IsEmpty() ) {
			info.source += "+";
		}
		info.source += provider->Source();
		if ( !info.unavailable.IsEmpty() && !provider->Unavailable().IsEmpty() ) {
			info.unavailable += ";";
		}
		info.unavailable += provider->Unavailable();
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			if ( !provider->Offers( (ptGpuSensor_t)i ) ) {
				continue;
			}
			info.offered[i]	   = true;
			info.provenance[i] = provider->Provenance( (ptGpuSensor_t)i );
		}
	}
	if ( state->gpu || state->cpu ) {
		state->mutex = SDL_CreateMutex();
		if ( state->mutex ) {
#ifdef D3_SDL1
			state->thread = SDL_CreateThread( state_t::Worker, state );
#else
			state->thread = SDL_CreateThread( state_t::Worker, "pt-live-telemetry", state );
#endif
		}
		if ( state->thread ) {
			return true;
		}
		info.failure += idStr( "; live telemetry worker could not start: " ) + SDL_GetError();
	}
	Stop();
	return false;
}

/*
========================
idLiveTelemetry::Read
========================
*/
bool idLiveTelemetry::Read( ptTelemetryHistory_t &history ) const {
	if ( !state ) {
		return false;
	}
	SDL_LockMutex( state->mutex );
	const bool changed = history.sequence != state->history.sequence;
	if ( changed ) {
		history = state->history;
	}
	SDL_UnlockMutex( state->mutex );
	return changed;
}
