#include "pt_gpu_telemetry_library.h"
#include "pt_gpu_telemetry_internal.h"

using namespace ptTelemetry;

namespace {

/*
===============================================================================

	NVML provider. The handful of NVML declarations used here are stable ABI,
	so neither nvml.h nor the CUDA toolkit is needed to build it.

===============================================================================
*/

namespace ptnvml {
typedef int				 result_t;
typedef struct device_s *device_t;

struct utilization_t {
	unsigned int gpu, memory;
};

struct memory_t {
	unsigned long long total, free, used;
};

enum {
	SUCCESS			   = 0,
	NVML_NOT_SUPPORTED = 3,
	TEMPERATURE_GPU	   = 0,
	CLOCK_SM		   = 1,
	CLOCK_MEM		   = 2
};
}

class idGpuTelemetryNVML : public idGpuTelemetry {
public:
	idGpuTelemetryNVML()
		: library( NULL ), device( NULL ), initialized( false ),
		  init( NULL ), shutdown( NULL ), byPci( NULL ), count( NULL ), byIndex( NULL ), name( NULL ),
		  temperature( NULL ), power( NULL ), clock( NULL ), utilization( NULL ), memory( NULL ),
		  fan( NULL ), reasons( NULL ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			offered[i] = false;
		}
	}

	~idGpuTelemetryNVML() {
		if ( initialized ) {
			shutdown();
		}
		PT_FreeLibrary( library );
	}

	const char *Source() const { return "nvml"; }

	bool Offers( ptGpuSensor_t sensor ) const { return offered[sensor]; }

	bool Open( const ptGpuTelemetryTarget_t &target, idStr &failure ) {
		if ( target.vendorId && target.vendorId != PT_PCI_VENDOR_NVIDIA ) {
			failure = "not an NVIDIA device";
			return false;
		}
#ifdef _WIN32
		library = PT_LoadLibrary( "nvml.dll" );
		if ( !library ) {
			// drivers before R460 install NVML only under NVSMI
			char  programFiles[MAX_PATH];
			DWORD length = GetEnvironmentVariableA( "ProgramW6432", programFiles, sizeof( programFiles ) );
			if ( length == 0 || length >= sizeof( programFiles ) ) {
				length = GetEnvironmentVariableA( "ProgramFiles", programFiles, sizeof( programFiles ) );
			}
			if ( length > 0 && length < sizeof( programFiles ) ) {
				library = PT_LoadLibrary( ( idStr( programFiles ) + "\\NVIDIA Corporation\\NVSMI\\nvml.dll" ).c_str() );
			}
		}
#else
		library = PT_LoadLibrary( "libnvidia-ml.so.1" );
#endif
		if ( !library ) {
			failure = "NVML library not found";
			return false;
		}
		if ( !PT_LoadSymbol( library, "nvmlInit_v2", init ) || !PT_LoadSymbol( library, "nvmlShutdown", shutdown ) ) {
			failure = "NVML library incomplete";
			return false;
		}
		const ptnvml::result_t initResult = init();
		if ( initResult != ptnvml::SUCCESS ) {
			failure = "nvmlInit failed: " + Code( initResult );
			return false;
		}
		initialized = true;

		PT_LoadSymbol( library, "nvmlDeviceGetHandleByPciBusId_v2", byPci );
		PT_LoadSymbol( library, "nvmlDeviceGetCount_v2", count );
		PT_LoadSymbol( library, "nvmlDeviceGetHandleByIndex_v2", byIndex );
		PT_LoadSymbol( library, "nvmlDeviceGetName", name );
		if ( !SelectDevice( target ) ) {
			failure = "no NVML device matches";
			return false;
		}

		PT_LoadSymbol( library, "nvmlDeviceGetTemperature", temperature );
		PT_LoadSymbol( library, "nvmlDeviceGetPowerUsage", power );
		PT_LoadSymbol( library, "nvmlDeviceGetClockInfo", clock );
		PT_LoadSymbol( library, "nvmlDeviceGetUtilizationRates", utilization );
		PT_LoadSymbol( library, "nvmlDeviceGetMemoryInfo", memory );
		PT_LoadSymbol( library, "nvmlDeviceGetFanSpeed", fan );
		if ( !PT_LoadSymbol( library, "nvmlDeviceGetCurrentClocksEventReasons", reasons ) ) {
			PT_LoadSymbol( library, "nvmlDeviceGetCurrentClocksThrottleReasons", reasons );
		}

		// sensors the device reports as unsupported (e.g. laptop fans) are not offered
		ptGpuTelemetrySample_t probe;
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			offered[i] = true;
		}
		offered[PT_GPU_POWER_PCT] = offered[PT_GPU_FAN_RPM] = false;
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			if ( !offered[i] ) {
				continue;
			}
			offered[i] = Read( (ptGpuSensor_t)i, probe ) != ptnvml::NVML_NOT_SUPPORTED;
			if ( !offered[i] ) {
				NotOffered( (ptGpuSensor_t)i, "not supported by this device/driver" );
			}
		}
		return true;
	}

	void Sample( ptGpuTelemetrySample_t &sample ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			if ( !offered[i] ) {
				continue;
			}
			const ptnvml::result_t result = Read( (ptGpuSensor_t)i, sample );
			if ( result != ptnvml::SUCCESS ) {
				sample.Fail( (ptGpuSensor_t)i, Code( result ) );
			}
		}
	}

private:
	bool SelectDevice( const ptGpuTelemetryTarget_t &target ) {
		if ( !target.pciBusId.IsEmpty() && byPci && byPci( target.pciBusId.c_str(), &device ) == ptnvml::SUCCESS ) {
			return true;
		}
		unsigned int devices = 0;
		if ( !count || !byIndex || count( &devices ) != ptnvml::SUCCESS ) {
			return false;
		}
		int				 matches = 0;
		ptnvml::device_t named = NULL, only = NULL;
		for ( unsigned int i = 0; i < devices; i++ ) {
			ptnvml::device_t candidate = NULL;
			if ( byIndex( i, &candidate ) != ptnvml::SUCCESS ) {
				continue;
			}
			only		  = candidate;
			char text[96] = {};
			if ( name && name( candidate, text, sizeof( text ) ) == ptnvml::SUCCESS && SameDeviceName( text, target.name ) ) {
				named = candidate;
				matches++;
			}
		}
		if ( matches == 1 ) {
			device = named;
			return true;
		}
		// a single NVIDIA GPU is unambiguous when the target is known to be NVIDIA
		if ( matches == 0 && devices == 1 && only && target.vendorId == PT_PCI_VENDOR_NVIDIA ) {
			device = only;
			return true;
		}
		return false;
	}

	ptnvml::result_t Read( ptGpuSensor_t sensor, ptGpuTelemetrySample_t &sample ) {
		unsigned int	 value	= 0;
		ptnvml::result_t result = ptnvml::NVML_NOT_SUPPORTED;
		switch ( sensor ) {
			case PT_GPU_TEMPERATURE_C:
				if ( temperature ) {
					result = temperature( device, ptnvml::TEMPERATURE_GPU, &value );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, value );
				}
				break;
			case PT_GPU_POWER_W:
				if ( power ) {
					result = power( device, &value );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, value * 0.001 );
				}
				break;
			case PT_GPU_CORE_CLOCK_MHZ:
				if ( clock ) {
					result = clock( device, ptnvml::CLOCK_SM, &value );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, value );
				}
				break;
			case PT_GPU_MEMORY_CLOCK_MHZ:
				if ( clock ) {
					result = clock( device, ptnvml::CLOCK_MEM, &value );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, value );
				}
				break;
			case PT_GPU_UTILIZATION_PCT: {
				ptnvml::utilization_t use = {};
				if ( utilization ) {
					result = utilization( device, &use );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, use.gpu );
				}
				break;
			}
			case PT_GPU_MEMORY_USED_BYTES: {
				ptnvml::memory_t mem = {};
				if ( memory ) {
					result = memory( device, &mem );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, (double)mem.used );
				}
				break;
			}
			case PT_GPU_FAN_PCT:
				if ( fan ) {
					result = fan( device, &value );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, value );
				}
				break;
			case PT_GPU_CLOCK_LIMIT_REASONS: {
				unsigned long long bits = 0;
				if ( reasons ) {
					result = reasons( device, &bits );
				}
				if ( result == ptnvml::SUCCESS ) {
					sample.Set( sensor, (double)bits );
				}
				break;
			}
			default:
				break;
		}
		return result;
	}

	ptLibrary_t		 library;
	ptnvml::device_t device;
	bool			 initialized;
	bool			 offered[PT_GPU_SENSOR_COUNT];

	ptnvml::result_t ( *init )();
	ptnvml::result_t ( *shutdown )();
	ptnvml::result_t ( *byPci )( const char *, ptnvml::device_t * );
	ptnvml::result_t ( *count )( unsigned int * );
	ptnvml::result_t ( *byIndex )( unsigned int, ptnvml::device_t * );
	ptnvml::result_t ( *name )( ptnvml::device_t, char *, unsigned int );
	ptnvml::result_t ( *temperature )( ptnvml::device_t, int, unsigned int * );
	ptnvml::result_t ( *power )( ptnvml::device_t, unsigned int * );
	ptnvml::result_t ( *clock )( ptnvml::device_t, int, unsigned int * );
	ptnvml::result_t ( *utilization )( ptnvml::device_t, ptnvml::utilization_t * );
	ptnvml::result_t ( *memory )( ptnvml::device_t, ptnvml::memory_t * );
	ptnvml::result_t ( *fan )( ptnvml::device_t, unsigned int * );
	ptnvml::result_t ( *reasons )( ptnvml::device_t, unsigned long long * );
};

}

/*
========================
ptTelemetry::OpenNVML
========================
*/
idGpuTelemetry *ptTelemetry::OpenNVML( const ptGpuTelemetryTarget_t &target, idStr &failure ) {
	idGpuTelemetryNVML *telemetry = new idGpuTelemetryNVML();
	if ( telemetry->Open( target, failure ) ) {
		return telemetry;
	}
	delete telemetry;
	return NULL;
}
