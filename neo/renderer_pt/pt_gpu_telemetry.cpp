#ifdef _WIN32
#include "pt_gpu_telemetry_library.h"
#else
#include <time.h>
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pt_gpu_telemetry_internal.h"

using namespace ptTelemetry;

const char *const ptGpuSensorNames[PT_GPU_SENSOR_COUNT] = {
	"temperature", "power", "core_clock", "memory_clock", "utilization",
	"memory", "fan", "clock_reasons", "power_pct", "fan_rpm",
	"cpu_temperature", "cpu_utilization", "cpu_power"
};

const char *const ptGpuSensorColumns[PT_GPU_SENSOR_COUNT] = {
	"gpu_temperature_c", "gpu_power_w", "gpu_sm_clock_mhz", "gpu_memory_clock_mhz", "gpu_utilization_pct",
	"gpu_memory_used_bytes", "gpu_fan_pct", "gpu_clock_limit_reasons", "gpu_power_pct", "gpu_fan_rpm",
	"cpu_temperature_c", "cpu_utilization_pct", "cpu_power_w"
};

/*
========================
ptGpuTelemetrySample_t::Clear
========================
*/
void ptGpuTelemetrySample_t::Clear() {
	for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
		valid[i] = false;
		value[i] = 0.0;
	}
	errors.Clear();
}

/*
========================
ptGpuTelemetrySample_t::Fail
========================
*/
void ptGpuTelemetrySample_t::Fail( ptGpuSensor_t sensor, const char *reason ) {
	valid[sensor] = false;
	if ( !errors.IsEmpty() ) {
		errors += ";";
	}
	errors += ptGpuSensorNames[sensor];
	errors += ":";
	errors += reason;
}

/*
========================
idGpuTelemetry::NotOffered
========================
*/
void idGpuTelemetry::NotOffered( ptGpuSensor_t sensor, const char *reason ) {
	if ( !unavailable.IsEmpty() ) {
		unavailable += ";";
	}
	unavailable += ptGpuSensorNames[sensor];
	unavailable += ":";
	unavailable += reason;
}

namespace ptTelemetry {

/*
========================
Seconds

Monotonic seconds; Sys_MillisecondsPrecise is engine code, and the tests link idlib only
========================
*/
double Seconds() {
#ifdef _WIN32
	LARGE_INTEGER frequency, counter;
	QueryPerformanceFrequency( &frequency );
	QueryPerformanceCounter( &counter );
	return (double)counter.QuadPart / (double)frequency.QuadPart;
#else
	struct timespec now;
	clock_gettime( CLOCK_MONOTONIC, &now );
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
#endif
}

/*
========================
Lower
========================
*/
idStr Lower( const idStr &text ) {
	idStr result = text;
	result.ToLower();
	return result;
}

/*
========================
Contains
========================
*/
bool Contains( const idStr &text, const char *what ) {
	return text.Find( what ) >= 0;
}

/*
========================
StartsWith
========================
*/
bool StartsWith( const idStr &text, const char *prefix ) {
	return idStr::Cmpn( text.c_str(), prefix, idStr::Length( prefix ) ) == 0;
}

/*
========================
EndsWith
========================
*/
bool EndsWith( const idStr &text, const char *suffix ) {
	const int length = idStr::Length( suffix );
	return text.Length() >= length && idStr::Cmp( text.c_str() + text.Length() - length, suffix ) == 0;
}

/*
========================
From

The characters from start to the end
========================
*/
idStr From( const idStr &text, int start ) {
	return text.Mid( start, text.Length() - start );
}

/*
========================
Trim
========================
*/
idStr Trim( const idStr &text ) {
	int begin = 0, end = text.Length();
	while ( begin < end && (unsigned char)text[begin] <= ' ' ) {
		begin++;
	}
	while ( end > begin && (unsigned char)text[end - 1] <= ' ' ) {
		end--;
	}
	return text.Mid( begin, end - begin );
}

/*
========================
SplitLines
========================
*/
void SplitLines( const idStr &text, idStrList &lines ) {
	lines.Clear();
	int start = 0;
	while ( start < text.Length() ) {
		int end = text.Find( '\n', start );
		if ( end < 0 ) {
			end = text.Length();
		}
		lines.Append( text.Mid( start, end - start ) );
		start = end + 1;
	}
}

/*
========================
SameDeviceName

case-insensitive equality or containment, so "Radeon RX 6800" matches "AMD Radeon RX 6800"
========================
*/
bool SameDeviceName( const char *a, const char *b ) {
	const idStr x = Lower( Trim( a ) ), y = Lower( Trim( b ) );
	if ( x.IsEmpty() || y.IsEmpty() ) {
		return false;
	}
	return x == y || ( x.Length() >= 6 && Contains( y, x.c_str() ) ) || ( y.Length() >= 6 && Contains( x, y.c_str() ) );
}

/*
========================
Code
========================
*/
idStr Code( long long code ) {
	return idStr::Format( "%lld", code );
}

}

/*
========================
PT_GPU_ParsePciBusId
========================
*/
bool PT_GPU_ParsePciBusId( const char *text, unsigned int &domain, unsigned int &bus,
						   unsigned int &device, unsigned int &function ) {
	unsigned int d = 0, b = 0, s = 0, f = 0;
	char		 tail = 0;
	if ( !text ) {
		return false;
	}
	if ( sscanf( text, "%x:%x:%x.%x%c", &d, &b, &s, &f, &tail ) == 4 ) {
	} else if ( sscanf( text, "%x:%x.%x%c", &b, &s, &f, &tail ) == 3 ) {
		d = 0;
	} else {
		return false;
	}
	if ( b > 0xff || s > 0x1f || f > 7 ) {
		return false;
	}
	domain	 = d;
	bus		 = b;
	device	 = s;
	function = f;
	return true;
}

/*
========================
PT_GPU_VendorFromName
========================
*/
unsigned int PT_GPU_VendorFromName( const char *name ) {
	const idStr text = " " + Lower( name ) + " ";
	if ( Contains( text, "nvidia" ) || Contains( text, "geforce" ) || Contains( text, "quadro" )
		 || Contains( text, "tesla" ) ) {
		return PT_PCI_VENDOR_NVIDIA;
	}
	if ( Contains( text, "intel" ) ) {
		return PT_PCI_VENDOR_INTEL;
	}
	if ( Contains( text, "apple" ) ) {
		return PT_PCI_VENDOR_APPLE;
	}
	if ( Contains( text, " amd" ) || Contains( text, "radeon" ) || Contains( text, " ati " )
		 || Contains( text, "advanced micro devices" ) ) {
		return PT_PCI_VENDOR_AMD;
	}
	return 0;
}

/*
========================
PT_GPU_OfferedSensors
========================
*/
idStr PT_GPU_OfferedSensors( const idGpuTelemetry &telemetry ) {
	idStr result;
	for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
		if ( !telemetry.Offers( (ptGpuSensor_t)i ) ) {
			continue;
		}
		if ( !result.IsEmpty() ) {
			result += ",";
		}
		result += ptGpuSensorNames[i];
	}
	return result;
}

#ifdef __APPLE__

/*
========================
ApplePowerNumber
========================
*/
static bool ApplePowerNumber( const idStr &text, double maximum, double &value ) {
	if ( text.IsEmpty() ) {
		return false;
	}
	bool dot = false, digit = false;
	for ( int i = 0; i < text.Length(); i++ ) {
		if ( text[i] >= '0' && text[i] <= '9' ) {
			digit = true;
			continue;
		}
		if ( text[i] == '.' && !dot ) {
			dot = true;
			continue;
		}
		return false;
	}
	if ( !digit ) {
		return false;
	}
	char		*end	= NULL;
	const double number = strtod( text.c_str(), &end );
	if ( !end || *end || !isfinite( number ) || number < 0 || number > maximum ) {
		return false;
	}
	value = number;
	return true;
}

/*
========================
PT_GPU_ParseApplePowerSnapshot
========================
*/
bool PT_GPU_ParseApplePowerSnapshot( const char *text, double now, ptGpuTelemetrySample_t &sample, idStr &failure ) {
	failure.Clear();
	if ( !text || strlen( text ) > 65536 || !isfinite( now ) ) {
		failure = "invalid or oversized powermetrics snapshot";
		return false;
	}
	idStrList lines;
	SplitLines( text, lines );
	if ( lines.Num() < 4 || lines[0] != "D3PT_POWERMETRICS_V1"
		 || lines[lines.Num() - 1] != "D3PT_END" || !StartsWith( lines[1], "timestamp=" ) ) {
		failure = "incomplete or invalid powermetrics snapshot";
		return false;
	}
	double timestamp;
	if ( !ApplePowerNumber( From( lines[1], 10 ), 9007199254740991.0, timestamp )
		 || now - timestamp > 5.0 || timestamp - now > 2.0 ) {
		failure = "stale or invalid powermetrics timestamp";
		return false;
	}
	if ( lines[2] != "status=ok" ) {
		failure = lines[2] == "status=denied" ? "powermetrics privilege denied (sudo -n)"
											  : "powermetrics collector failed or timed out";
		return false;
	}
	// Labels verified in the installed Apple tool. Do not interpret thermal pressure,
	// frequency distributions, requested frequency or CPU/combined power as GPU sensors.
	const char		   *labels[]  = { "GPU Power:", "GPU HW active frequency:" };
	const char		   *units[]	  = { " mW", " MHz" };
	const ptGpuSensor_t sensors[] = { PT_GPU_POWER_W, PT_GPU_CORE_CLOCK_MHZ };
	for ( int s = 0; s < 2; s++ ) {
		int	   matches = 0;
		bool   valid   = false;
		double number  = 0;
		for ( int i = 3; i < lines.Num() - 1; i++ ) {
			const idStr line = Trim( lines[i] );
			if ( !StartsWith( line, labels[s] ) ) {
				continue;
			}
			matches++;
			const idStr field = Trim( From( line, idStr::Length( labels[s] ) ) );
			valid			  = EndsWith( field, units[s] ) && ApplePowerNumber( field.Mid( 0, field.Length() - idStr::Length( units[s] ) ), s == 0 ? 1000000.0 : 10000.0, number );
		}
		if ( matches == 1 && valid ) {
			sample.Set( sensors[s], s == 0 ? number / 1000.0 : number );
		} else {
			sample.Fail( sensors[s], matches == 0 ? "powermetrics field missing or unsupported" : "powermetrics field malformed or ambiguous" );
		}
	}
	return true;
}

#endif

/*
===============================================================================

	PT_GPU_OpenTelemetry

===============================================================================
*/

idGpuTelemetry *PT_GPU_OpenTelemetry( const ptGpuTelemetryTarget_t &target, idStr &failure, const char *applePowerSnapshot ) {
	idStr why;
	failure.Clear();

#ifdef __APPLE__
	idGpuTelemetry *apple = OpenAppleGpu( target, failure, applePowerSnapshot );
	if ( apple ) {
		return apple;
	}
	failure = "apple_iokit: " + failure;
	return NULL;
#else
	(void)applePowerSnapshot;
	idGpuTelemetry *nvml = OpenNVML( target, why );
	if ( nvml ) {
		return nvml;
	}
	failure = "nvml: " + why;

	why.Clear();
#ifdef _WIN32
	idGpuTelemetry *kmt = OpenWindowsGpu( target, why );
	if ( kmt ) {
		return kmt;
	}
	failure += "; d3dkmt: " + why;
#else
	idGpuTelemetry *sysfs = PT_GPU_OpenSysfsTelemetry( "/sys", target, why );
	if ( sysfs ) {
		return sysfs;
	}
	failure += "; sysfs: " + why;
#endif
	return NULL;
#endif
}

/*
========================
PT_CPU_OpenTelemetry
========================
*/
idGpuTelemetry *PT_CPU_OpenTelemetry( idStr &failure ) {
	failure.Clear();
#ifdef _WIN32
	return OpenWindowsCpu( failure );
#elif defined( __APPLE__ )
	return OpenAppleCpu( failure );
#else
	return PT_CPU_OpenLinuxTelemetry( "/sys", "/proc", failure );
#endif
}
