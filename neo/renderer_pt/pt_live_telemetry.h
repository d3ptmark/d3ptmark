#ifndef __PT_LIVE_TELEMETRY_H__
#define __PT_LIVE_TELEMETRY_H__

#include "renderer_pt/pt_gpu_telemetry.h"

idStr PT_TelemetrySensorReason( const idStr &reasons, ptGpuSensor_t sensor );

// Missing samples remain gaps; neither zero-fill nor last-value carry-forward.
struct ptTelemetryHistory_t {
	enum {
		CAPACITY = 120
	};

	struct entry_t {
		double				   seconds;
		ptGpuTelemetrySample_t sample;
	};

	entry_t		 entries[CAPACITY] = {};
	int			 count = 0, next = 0;
	unsigned int sequence = 0;

	void		   Add( double seconds, const ptGpuTelemetrySample_t &sample );
	const entry_t &Get( int chronologicalIndex ) const;
};

struct ptLiveTelemetryInfo_t {
	idStr source, unavailable, failure;
	idStr provenance[PT_GPU_SENSOR_COUNT];
	bool  offered[PT_GPU_SENSOR_COUNT] = {};
};

// Same providers and approximately 1-Hz SDL worker architecture as capture
// reports, but no files, capture state or per-frame sensor system calls.
class idLiveTelemetry {
public:
	idLiveTelemetry();
	~idLiveTelemetry();
	bool Start( const ptGpuTelemetryTarget_t &target, const char *applePowerSnapshot );
	void Stop();
	bool Read( ptTelemetryHistory_t &history ) const;

	const ptLiveTelemetryInfo_t &Info() const { return info; }

private:
	struct state_t;
	state_t				 *state;
	ptLiveTelemetryInfo_t info;
	idLiveTelemetry( const idLiveTelemetry & )			  = delete;
	idLiveTelemetry &operator=( const idLiveTelemetry & ) = delete;
};

#endif
