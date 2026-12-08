#include "pt_gpu_telemetry_library.h"
#include <dxgi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pt_gpu_telemetry_internal.h"

using namespace ptTelemetry;

namespace {

/*
===============================================================================

	Windows D3DKMT + PDH provider, vendor neutral (what Task Manager shows).
	D3DKMT adapter/node perf data (WDDM 2.4+, Windows 10 1803) provides
	temperature, power as a share of the power limit, fan speed and clocks;
	the "GPU Engine" and "GPU Adapter Memory" counters provide utilization and
	memory use. gdi32.dll, pdh.dll and dxgi.dll are loaded at runtime; the
	structures below mirror d3dkmthk.h and pdh.h.

===============================================================================
*/

typedef UINT ptKmtHandle_t;

struct ptKmtOpenAdapterFromLuid_t {
	LUID		  AdapterLuid;
	ptKmtHandle_t hAdapter;
};

struct ptKmtCloseAdapter_t {
	ptKmtHandle_t hAdapter;
};

struct ptKmtQueryAdapterInfo_t {
	ptKmtHandle_t hAdapter;
	int			  Type;
	void		 *pPrivateDriverData;
	UINT		  PrivateDriverDataSize;
};

struct ptKmtAdapterAddress_t {
	UINT BusNumber;
	UINT DeviceNumber;
	UINT FunctionNumber;
};

struct ptKmtAdapterPerfData_t {
	UINT32	  PhysicalAdapterIndex;
	ULONGLONG MemoryFrequency, MaxMemoryFrequency, MaxMemoryFrequencyOC, MemoryBandwidth, PCIEBandwidth;
	ULONG	  FanRPM;
	ULONG	  Power;	   // tenths of a percent of the power limit
	ULONG	  Temperature; // tenths of a degree Celsius
	UCHAR	  PowerStateOverride;
};

struct ptKmtAdapterPerfDataCaps_t {
	UINT32	  PhysicalAdapterIndex;
	ULONGLONG MaxMemoryBandwidth, MaxPCIEBandwidth;
	ULONG	  MaxFanRPM, TemperatureMax, TemperatureWarning;
};

struct ptKmtNodePerfData_t {
	UINT32	  NodeOrdinal, PhysicalAdapterIndex;
	ULONGLONG Frequency, MaxFrequency, MaxFrequencyOC;
	ULONG	  Voltage, VoltageMax, VoltageMaxOC;
	ULONGLONG MaxTransitionLatency;
};

enum {
	PT_KMTQAITYPE_ADAPTERADDRESS	   = 6,
	PT_KMTQAITYPE_NODEPERFDATA		   = 61,
	PT_KMTQAITYPE_ADAPTERPERFDATA	   = 62,
	PT_KMTQAITYPE_ADAPTERPERFDATA_CAPS = 63
};

typedef LONG   ptPdhStatus_t;
typedef HANDLE ptPdhHandle_t;

struct ptPdhValue_t {
	DWORD CStatus;

	union {
		LONG	 longValue;
		double	 doubleValue;
		LONGLONG largeValue;
		LPCSTR	 ansiValue;
		LPCWSTR	 wideValue;
	};
};

struct ptPdhItem_t {
	LPWSTR		 szName;
	ptPdhValue_t FmtValue;
};

static const DWORD		   PT_PDH_FMT_DOUBLE		 = 0x00000200;
static const DWORD		   PT_PDH_FMT_NOCAP100		 = 0x00008000;
static const ptPdhStatus_t PT_PDH_MORE_DATA			 = (ptPdhStatus_t)0x800007D2L;
static const DWORD		   PT_PDH_CSTATUS_VALID_DATA = 0;
static const DWORD		   PT_PDH_CSTATUS_NEW_DATA	 = 1;

/*
========================
Narrow
========================
*/
static idStr Narrow( const wchar_t *text ) {
	const int bytes = WideCharToMultiByte( CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL );
	if ( bytes <= 1 ) {
		return "";
	}
	idList<char> buffer;
	buffer.SetNum( bytes );
	WideCharToMultiByte( CP_UTF8, 0, text, -1, buffer.Ptr(), bytes, NULL, NULL );
	buffer[bytes - 1] = '\0';
	return buffer.Ptr();
}

// a per-engine accumulator; a handful of engines, so a linear search is fine
struct ptNamedValue_t {
	idStr  name;
	double value;
};

/*
========================
AddNamedValue
========================
*/
static void AddNamedValue( idList<ptNamedValue_t> &list, const idStr &name, double value ) {
	for ( int i = 0; i < list.Num(); i++ ) {
		if ( list[i].name == name ) {
			list[i].value += value;
			return;
		}
	}
	ptNamedValue_t entry;
	entry.name	= name;
	entry.value = value;
	list.Append( entry );
}

class idGpuTelemetryD3DKMT : public idGpuTelemetry {
public:
	idGpuTelemetryD3DKMT()
		: gdi( NULL ), pdh( NULL ), adapter( 0 ), haveAdapter( false ), integrated( false ),
		  query( NULL ), engines( NULL ), dedicated( NULL ), shared( NULL ),
		  openAdapter( NULL ), closeAdapter( NULL ), queryInfo( NULL ),
		  pdhOpen( NULL ), pdhAdd( NULL ), pdhCollect( NULL ), pdhArray( NULL ), pdhClose( NULL ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			offered[i] = false;
		}
		memset( &luid, 0, sizeof( luid ) );
	}

	~idGpuTelemetryD3DKMT() {
		if ( query && pdhClose ) {
			pdhClose( query );
		}
		if ( haveAdapter && closeAdapter ) {
			ptKmtCloseAdapter_t close = { adapter };
			closeAdapter( &close );
		}
		PT_FreeLibrary( pdh );
		PT_FreeLibrary( gdi );
	}

	const char *Source() const { return "d3dkmt"; }

	bool Offers( ptGpuSensor_t sensor ) const { return offered[sensor]; }

	bool Open( const ptGpuTelemetryTarget_t &target, idStr &failure ) {
		gdi = PT_LoadLibrary( "gdi32.dll" );
		if ( !gdi || !PT_LoadSymbol( gdi, "D3DKMTOpenAdapterFromLuid", openAdapter )
			 || !PT_LoadSymbol( gdi, "D3DKMTCloseAdapter", closeAdapter )
			 || !PT_LoadSymbol( gdi, "D3DKMTQueryAdapterInfo", queryInfo ) ) {
			failure = "D3DKMT entry points not found";
			return false;
		}
		if ( !SelectAdapter( target, failure ) ) {
			return false;
		}

		ptKmtAdapterPerfData_t perf;
		if ( QueryPerf( perf ) ) {
			offered[PT_GPU_TEMPERATURE_C]	 = perf.Temperature > 0;
			offered[PT_GPU_POWER_PCT]		 = perf.Power > 0;
			offered[PT_GPU_MEMORY_CLOCK_MHZ] = perf.MemoryFrequency > 0;
			ptKmtAdapterPerfDataCaps_t caps;
			memset( &caps, 0, sizeof( caps ) );
			// zero-RPM fans read 0 at idle, so trust the capability over the first reading
			offered[PT_GPU_FAN_RPM] = Query( PT_KMTQAITYPE_ADAPTERPERFDATA_CAPS, &caps, sizeof( caps ) ) ? caps.MaxFanRPM > 0 : perf.FanRPM > 0;
		}
		ptKmtNodePerfData_t node;
		offered[PT_GPU_CORE_CLOCK_MHZ] = QueryNode( node ) && node.Frequency > 0;
		OpenCounters();
		NotOffered( PT_GPU_POWER_W, "D3DKMT reports power only as a share of the board limit (gpu_power_pct)" );
		if ( !offered[PT_GPU_TEMPERATURE_C] ) {
			NotOffered( PT_GPU_TEMPERATURE_C, "the driver reports no temperature through D3DKMT" );
		}
		if ( !offered[PT_GPU_UTILIZATION_PCT] ) {
			NotOffered( PT_GPU_UTILIZATION_PCT, "\\GPU Engine counters unavailable" );
		}
		if ( !offered[PT_GPU_MEMORY_USED_BYTES] ) {
			NotOffered( PT_GPU_MEMORY_USED_BYTES, "\\GPU Adapter Memory counters unavailable" );
		}

		bool any = false;
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			any = any || offered[i];
		}
		if ( !any ) {
			failure = "adapter reports no sensors (needs WDDM 2.4+)";
			return false;
		}
		return true;
	}

	void Sample( ptGpuTelemetrySample_t &sample ) {
		if ( offered[PT_GPU_TEMPERATURE_C] || offered[PT_GPU_POWER_PCT] || offered[PT_GPU_MEMORY_CLOCK_MHZ] || offered[PT_GPU_FAN_RPM] ) {
			ptKmtAdapterPerfData_t perf;
			const bool			   ok = QueryPerf( perf );
			if ( offered[PT_GPU_TEMPERATURE_C] ) {
				if ( ok && perf.Temperature > 0 ) {
					sample.Set( PT_GPU_TEMPERATURE_C, perf.Temperature * 0.1 );
				} else {
					sample.Fail( PT_GPU_TEMPERATURE_C, "unavailable" );
				}
			}
			if ( offered[PT_GPU_POWER_PCT] ) {
				if ( ok ) {
					sample.Set( PT_GPU_POWER_PCT, perf.Power * 0.1 );
				} else {
					sample.Fail( PT_GPU_POWER_PCT, "unavailable" );
				}
			}
			if ( offered[PT_GPU_MEMORY_CLOCK_MHZ] ) {
				if ( ok && perf.MemoryFrequency > 0 ) {
					sample.Set( PT_GPU_MEMORY_CLOCK_MHZ, perf.MemoryFrequency * 1e-6 );
				} else {
					sample.Fail( PT_GPU_MEMORY_CLOCK_MHZ, "unavailable" );
				}
			}
			if ( offered[PT_GPU_FAN_RPM] ) {
				if ( ok ) {
					sample.Set( PT_GPU_FAN_RPM, perf.FanRPM );
				} else {
					sample.Fail( PT_GPU_FAN_RPM, "unavailable" );
				}
			}
		}
		if ( offered[PT_GPU_CORE_CLOCK_MHZ] ) {
			ptKmtNodePerfData_t node;
			if ( QueryNode( node ) && node.Frequency > 0 ) {
				sample.Set( PT_GPU_CORE_CLOCK_MHZ, node.Frequency * 1e-6 );
			} else {
				sample.Fail( PT_GPU_CORE_CLOCK_MHZ, "unavailable" );
			}
		}
		if ( !query ) {
			return;
		}
		const ptPdhStatus_t collected = pdhCollect( query );
		if ( collected != 0 ) {
			if ( offered[PT_GPU_UTILIZATION_PCT] ) {
				sample.Fail( PT_GPU_UTILIZATION_PCT, Code( collected ) );
			}
			if ( offered[PT_GPU_MEMORY_USED_BYTES] ) {
				sample.Fail( PT_GPU_MEMORY_USED_BYTES, Code( collected ) );
			}
			return;
		}
		if ( offered[PT_GPU_UTILIZATION_PCT] ) {
			// busiest engine, summed over processes (Task Manager's "GPU" column)
			idList<ptNamedValue_t> perEngine;
			idList<byte>		   buffer;
			DWORD				   items  = 0;
			const ptPdhItem_t	  *values = Values( engines, buffer, items );
			for ( DWORD i = 0; values && i < items; i++ ) {
				if ( !values[i].szName || ( values[i].FmtValue.CStatus != PT_PDH_CSTATUS_VALID_DATA && values[i].FmtValue.CStatus != PT_PDH_CSTATUS_NEW_DATA ) ) {
					continue;
				}
				const idStr instance = Lower( Narrow( values[i].szName ) );
				if ( !Contains( instance, luidTag.c_str() ) ) {
					continue;
				}
				const int engine = instance.Find( "_eng_" );
				if ( engine < 0 ) {
					continue;
				}
				const int type = instance.Find( "_engtype", true, engine );
				AddNamedValue( perEngine, type < 0 ? From( instance, engine ) : instance.Mid( engine, type - engine ), values[i].FmtValue.doubleValue );
			}
			// rate counter: the first collection after opening has no data yet
			if ( values ) {
				double busiest = 0.0;
				for ( int e = 0; e < perEngine.Num(); e++ ) {
					busiest = Max( busiest, perEngine[e].value );
				}
				sample.Set( PT_GPU_UTILIZATION_PCT, Min( busiest, 100.0 ) );
			}
		}
		if ( offered[PT_GPU_MEMORY_USED_BYTES] ) {
			double used = 0.0;
			bool   ok	= SumCounter( dedicated, used );
			if ( ok && integrated && shared ) {
				ok = SumCounter( shared, used );
			}
			if ( ok ) {
				sample.Set( PT_GPU_MEMORY_USED_BYTES, used );
			} else {
				sample.Fail( PT_GPU_MEMORY_USED_BYTES, "unavailable" );
			}
		}
	}

private:
	bool Query( int type, void *data, UINT size ) {
		ptKmtQueryAdapterInfo_t info = { adapter, type, data, size };
		return queryInfo( &info ) >= 0;
	}

	bool QueryPerf( ptKmtAdapterPerfData_t &perf ) {
		memset( &perf, 0, sizeof( perf ) );
		return Query( PT_KMTQAITYPE_ADAPTERPERFDATA, &perf, sizeof( perf ) );
	}

	// node 0 is the 3D engine on the drivers this was checked against
	bool QueryNode( ptKmtNodePerfData_t &node ) {
		memset( &node, 0, sizeof( node ) );
		return Query( PT_KMTQAITYPE_NODEPERFDATA, &node, sizeof( node ) );
	}

	struct candidate_t {
		LUID				  luid;
		unsigned int		  vendor;
		idStr				  name;
		SIZE_T				  dedicatedMemory;
		bool				  haveAddress;
		ptKmtAdapterAddress_t address;
	};

	bool SelectAdapter( const ptGpuTelemetryTarget_t &target, idStr &failure ) {
		ptLibrary_t dxgi									 = PT_LoadLibrary( "dxgi.dll" );
		HRESULT( WINAPI * createFactory )( REFIID, void ** ) = NULL;
		IDXGIFactory1 *factory								 = NULL;
		if ( !dxgi || !PT_LoadSymbol( dxgi, "CreateDXGIFactory1", createFactory )
			 || FAILED( createFactory( __uuidof( IDXGIFactory1 ), (void **)&factory ) ) || !factory ) {
			PT_FreeLibrary( dxgi );
			failure = "DXGI unavailable";
			return false;
		}
		idList<candidate_t> candidates;
		IDXGIAdapter1	   *dxgiAdapter = NULL;
		for ( UINT i = 0; factory->EnumAdapters1( i, &dxgiAdapter ) != DXGI_ERROR_NOT_FOUND; i++ ) {
			DXGI_ADAPTER_DESC1 desc;
			if ( SUCCEEDED( dxgiAdapter->GetDesc1( &desc ) ) && !( desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE ) ) {
				candidate_t c;
				c.luid			  = desc.AdapterLuid;
				c.vendor		  = desc.VendorId;
				c.name			  = Narrow( desc.Description );
				c.dedicatedMemory = desc.DedicatedVideoMemory;
				c.haveAddress	  = false;
				memset( &c.address, 0, sizeof( c.address ) );
				ptKmtOpenAdapterFromLuid_t open;
				open.AdapterLuid = c.luid;
				open.hAdapter	 = 0;
				if ( openAdapter( &open ) >= 0 ) {
					ptKmtQueryAdapterInfo_t info = { open.hAdapter, PT_KMTQAITYPE_ADAPTERADDRESS, &c.address, sizeof( c.address ) };
					c.haveAddress				 = queryInfo( &info ) >= 0;
					ptKmtCloseAdapter_t close	 = { open.hAdapter };
					closeAdapter( &close );
				}
				candidates.Append( c );
			}
			dxgiAdapter->Release();
		}
		factory->Release();
		PT_FreeLibrary( dxgi );

		int			 chosen = -1;
		unsigned int domain, bus, slot, function;
		if ( !target.pciBusId.IsEmpty() && PT_GPU_ParsePciBusId( target.pciBusId, domain, bus, slot, function ) ) {
			for ( int i = 0; i < candidates.Num() && chosen < 0; i++ ) {
				const ptKmtAdapterAddress_t &a = candidates[i].address;
				if ( candidates[i].haveAddress && a.BusNumber == bus && a.DeviceNumber == slot && a.FunctionNumber == function ) {
					chosen = (int)i;
				}
			}
		}
		for ( int pass = 0; pass < 2 && chosen < 0; pass++ ) {
			// pass 0: by name, pass 1: the only adapter of the target vendor (or the only one at all)
			int matches = 0, match = -1;
			for ( int i = 0; i < candidates.Num(); i++ ) {
				const bool hit = pass == 0 ? SameDeviceName( candidates[i].name, target.name )
										   : ( !target.vendorId || candidates[i].vendor == target.vendorId );
				if ( hit ) {
					matches++;
					match = (int)i;
				}
			}
			if ( matches == 1 ) {
				chosen = match;
			}
		}
		if ( chosen < 0 ) {
			failure = candidates.Num() == 0 ? "no hardware adapter found" : "no unique adapter matches";
			return false;
		}

		luid	   = candidates[chosen].luid;
		integrated = candidates[chosen].dedicatedMemory < ( (SIZE_T)512 << 20 );
		char tag[64];
		idStr::snPrintf( tag, sizeof( tag ), "luid_0x%08lx_0x%08lx", (unsigned long)luid.HighPart, (unsigned long)luid.LowPart );
		luidTag = tag;
		ptKmtOpenAdapterFromLuid_t open;
		open.AdapterLuid = luid;
		open.hAdapter	 = 0;
		if ( openAdapter( &open ) < 0 ) {
			failure = "D3DKMTOpenAdapterFromLuid failed";
			return false;
		}
		adapter		= open.hAdapter;
		haveAdapter = true;
		return true;
	}

	void OpenCounters() {
		pdh = PT_LoadLibrary( "pdh.dll" );
		if ( !pdh || !PT_LoadSymbol( pdh, "PdhOpenQueryW", pdhOpen ) || !PT_LoadSymbol( pdh, "PdhAddEnglishCounterW", pdhAdd )
			 || !PT_LoadSymbol( pdh, "PdhCollectQueryData", pdhCollect ) || !PT_LoadSymbol( pdh, "PdhGetFormattedCounterArrayW", pdhArray )
			 || !PT_LoadSymbol( pdh, "PdhCloseQuery", pdhClose ) ) {
			return;
		}
		if ( pdhOpen( NULL, 0, &query ) != 0 ) {
			query = NULL;
			return;
		}
		offered[PT_GPU_UTILIZATION_PCT]	  = pdhAdd( query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engines ) == 0;
		offered[PT_GPU_MEMORY_USED_BYTES] = pdhAdd( query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &dedicated ) == 0;
		if ( pdhAdd( query, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &shared ) != 0 ) {
			shared = NULL;
		}
		if ( !offered[PT_GPU_UTILIZATION_PCT] && !offered[PT_GPU_MEMORY_USED_BYTES] ) {
			pdhClose( query );
			query = NULL;
			return;
		}
		pdhCollect( query ); // utilization is a rate and needs a first collection
	}

	const ptPdhItem_t *Values( ptPdhHandle_t counter, idList<byte> &buffer, DWORD &items ) {
		DWORD bytes			 = 0;
		items				 = 0;
		ptPdhStatus_t status = pdhArray( counter, PT_PDH_FMT_DOUBLE | PT_PDH_FMT_NOCAP100, &bytes, &items, NULL );
		if ( status != PT_PDH_MORE_DATA || bytes == 0 ) {
			return NULL;
		}
		buffer.AssureSize( (int)bytes, 0 );
		status = pdhArray( counter, PT_PDH_FMT_DOUBLE | PT_PDH_FMT_NOCAP100, &bytes, &items, (ptPdhItem_t *)buffer.Ptr() );
		return status == 0 ? (const ptPdhItem_t *)buffer.Ptr() : NULL;
	}

	bool SumCounter( ptPdhHandle_t counter, double &sum ) {
		idList<byte>	   buffer;
		DWORD			   items  = 0;
		const ptPdhItem_t *values = Values( counter, buffer, items );
		if ( !values ) {
			return false;
		}
		bool found = false;
		for ( DWORD i = 0; i < items; i++ ) {
			if ( !values[i].szName || ( values[i].FmtValue.CStatus != PT_PDH_CSTATUS_VALID_DATA && values[i].FmtValue.CStatus != PT_PDH_CSTATUS_NEW_DATA ) ) {
				continue;
			}
			if ( !Contains( Lower( Narrow( values[i].szName ) ), luidTag.c_str() ) ) {
				continue;
			}
			sum += values[i].FmtValue.doubleValue;
			found = true;
		}
		return found;
	}

	ptLibrary_t	  gdi, pdh;
	ptKmtHandle_t adapter;
	bool		  haveAdapter, integrated;
	LUID		  luid;
	idStr		  luidTag;
	bool		  offered[PT_GPU_SENSOR_COUNT];
	ptPdhHandle_t query, engines, dedicated, shared;

	LONG( APIENTRY *openAdapter )( ptKmtOpenAdapterFromLuid_t * );
	LONG( APIENTRY *closeAdapter )( ptKmtCloseAdapter_t * );
	LONG( APIENTRY *queryInfo )( ptKmtQueryAdapterInfo_t * );
	ptPdhStatus_t( WINAPI *pdhOpen )( LPCWSTR, DWORD_PTR, ptPdhHandle_t * );
	ptPdhStatus_t( WINAPI *pdhAdd )( ptPdhHandle_t, LPCWSTR, DWORD_PTR, ptPdhHandle_t * );
	ptPdhStatus_t( WINAPI *pdhCollect )( ptPdhHandle_t );
	ptPdhStatus_t( WINAPI *pdhArray )( ptPdhHandle_t, DWORD, LPDWORD, LPDWORD, ptPdhItem_t * );
	ptPdhStatus_t( WINAPI *pdhClose )( ptPdhHandle_t );
};

/*
===============================================================================

	Windows CPU provider. Utilization from GetSystemTimes; temperature from the
	"Thermal Zone Information" counters (ACPI thermal zones: firmware defined,
	often close to the package temperature, on some boards a static value);
	package power from the "Energy Meter" RAPL_Package*_PKG counters (Windows 11,
	or Windows 10 with an EMI driver), which count picowatt-hours. Neither needs
	administrator rights.

===============================================================================
*/

static const DWORD PT_PDH_FMT_LARGE = 0x00000400;

class idCpuTelemetryWindows : public idGpuTelemetry {
public:
	idCpuTelemetryWindows()
		: pdh( NULL ), query( NULL ), temperature( NULL ), energy( NULL ), tenthsKelvin( false ),
		  havePreviousTimes( false ), previousIdle( 0 ), previousTotal( 0 ),
		  havePreviousEnergy( false ), previousEnergy( 0.0 ), previousEnergyTime( 0.0 ),
		  pdhOpen( NULL ), pdhAdd( NULL ), pdhCollect( NULL ), pdhArray( NULL ), pdhClose( NULL ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			offered[i] = false;
		}
	}

	~idCpuTelemetryWindows() {
		if ( query && pdhClose ) {
			pdhClose( query );
		}
		PT_FreeLibrary( pdh );
	}

	const char *Source() const { return "windows_cpu"; }

	bool Offers( ptGpuSensor_t sensor ) const { return offered[sensor]; }

	bool Open( idStr &failure ) {
		unsigned long long idle, total;
		offered[PT_CPU_UTILIZATION_PCT] = ReadTimes( idle, total );
		if ( !offered[PT_CPU_UTILIZATION_PCT] ) {
			NotOffered( PT_CPU_UTILIZATION_PCT, "GetSystemTimes failed" );
		}

		pdh = PT_LoadLibrary( "pdh.dll" );
		if ( pdh && PT_LoadSymbol( pdh, "PdhOpenQueryW", pdhOpen ) && PT_LoadSymbol( pdh, "PdhAddEnglishCounterW", pdhAdd )
			 && PT_LoadSymbol( pdh, "PdhCollectQueryData", pdhCollect ) && PT_LoadSymbol( pdh, "PdhGetFormattedCounterArrayW", pdhArray )
			 && PT_LoadSymbol( pdh, "PdhCloseQuery", pdhClose ) && pdhOpen( NULL, 0, &query ) == 0 ) {
			tenthsKelvin = pdhAdd( query, L"\\Thermal Zone Information(*)\\High Precision Temperature", 0, &temperature ) == 0;
			if ( !tenthsKelvin && pdhAdd( query, L"\\Thermal Zone Information(*)\\Temperature", 0, &temperature ) != 0 ) {
				temperature = NULL;
			}
			if ( pdhAdd( query, L"\\Energy Meter(*)\\Energy", 0, &energy ) != 0 ) {
				energy = NULL;
			}
			if ( pdhCollect( query ) == 0 ) {
				double value;
				offered[PT_CPU_TEMPERATURE_C] = temperature && ReadTemperature( value );
				offered[PT_CPU_POWER_W]		  = energy && ReadEnergy( value );
				if ( offered[PT_CPU_POWER_W] ) {
					previousEnergy	   = value;
					previousEnergyTime = Seconds();
					havePreviousEnergy = true;
				}
			}
		} else {
			query = NULL;
		}
		if ( !offered[PT_CPU_TEMPERATURE_C] ) {
			NotOffered( PT_CPU_TEMPERATURE_C, "no ACPI thermal zone counter" );
		}
		if ( !offered[PT_CPU_POWER_W] ) {
			NotOffered( PT_CPU_POWER_W, "no Energy Meter RAPL package counter (Windows 11 or an EMI driver needed)" );
		}
		if ( query && !offered[PT_CPU_TEMPERATURE_C] && !offered[PT_CPU_POWER_W] ) {
			pdhClose( query );
			query = NULL;
		}

		if ( !offered[PT_CPU_UTILIZATION_PCT] && !offered[PT_CPU_TEMPERATURE_C] && !offered[PT_CPU_POWER_W] ) {
			failure = "no readable CPU sensors (" + unavailable + ")";
			return false;
		}
		return true;
	}

	void Sample( ptGpuTelemetrySample_t &sample ) {
		if ( offered[PT_CPU_UTILIZATION_PCT] ) {
			unsigned long long idle, total;
			if ( !ReadTimes( idle, total ) ) {
				sample.Fail( PT_CPU_UTILIZATION_PCT, "GetSystemTimes" );
				havePreviousTimes = false;
			} else {
				if ( havePreviousTimes && total > previousTotal && idle >= previousIdle ) {
					const double busy = (double)( ( total - previousTotal ) - ( idle - previousIdle ) );
					sample.Set( PT_CPU_UTILIZATION_PCT, Max( 0.0, Min( 100.0, busy * 100.0 / (double)( total - previousTotal ) ) ) );
				}
				previousIdle	  = idle;
				previousTotal	  = total;
				havePreviousTimes = true;
			}
		}
		if ( !query ) {
			return;
		}
		const ptPdhStatus_t collected = pdhCollect( query );
		if ( collected != 0 ) {
			if ( offered[PT_CPU_TEMPERATURE_C] ) {
				sample.Fail( PT_CPU_TEMPERATURE_C, Code( collected ) );
			}
			if ( offered[PT_CPU_POWER_W] ) {
				sample.Fail( PT_CPU_POWER_W, Code( collected ) );
			}
			return;
		}
		double value;
		if ( offered[PT_CPU_TEMPERATURE_C] ) {
			if ( ReadTemperature( value ) ) {
				sample.Set( PT_CPU_TEMPERATURE_C, value );
			} else {
				sample.Fail( PT_CPU_TEMPERATURE_C, "unavailable" );
			}
		}
		if ( offered[PT_CPU_POWER_W] ) {
			const double now = Seconds();
			if ( !ReadEnergy( value ) ) {
				sample.Fail( PT_CPU_POWER_W, "unavailable" );
				havePreviousEnergy = false;
				return;
			}
			if ( havePreviousEnergy && value >= previousEnergy && now > previousEnergyTime ) {
				sample.Set( PT_CPU_POWER_W, ( value - previousEnergy ) * 3.6e-9 / ( now - previousEnergyTime ) ); // pWh -> J
			}
			previousEnergy	   = value;
			previousEnergyTime = now;
			havePreviousEnergy = true;
		}
	}

private:
	static unsigned long long Ticks( const FILETIME &time ) {
		return ( (unsigned long long)time.dwHighDateTime << 32 ) | time.dwLowDateTime;
	}

	// kernel time includes idle time
	static bool ReadTimes( unsigned long long &idle, unsigned long long &total ) {
		FILETIME idleTime, kernelTime, userTime;
		if ( !GetSystemTimes( &idleTime, &kernelTime, &userTime ) ) {
			return false;
		}
		idle  = Ticks( idleTime );
		total = Ticks( kernelTime ) + Ticks( userTime );
		return true;
	}

	const ptPdhItem_t *Values( ptPdhHandle_t counter, DWORD format, idList<byte> &buffer, DWORD &items ) {
		DWORD bytes			 = 0;
		items				 = 0;
		ptPdhStatus_t status = pdhArray( counter, format, &bytes, &items, NULL );
		if ( status != PT_PDH_MORE_DATA || bytes == 0 ) {
			return NULL;
		}
		buffer.AssureSize( (int)bytes, 0 );
		status = pdhArray( counter, format, &bytes, &items, (ptPdhItem_t *)buffer.Ptr() );
		return status == 0 ? (const ptPdhItem_t *)buffer.Ptr() : NULL;
	}

	static bool ValidItem( const ptPdhItem_t &item ) {
		return item.szName && ( item.FmtValue.CStatus == PT_PDH_CSTATUS_VALID_DATA || item.FmtValue.CStatus == PT_PDH_CSTATUS_NEW_DATA );
	}

	// hottest zone, Celsius
	bool ReadTemperature( double &celsius ) {
		idList<byte>	   buffer;
		DWORD			   items  = 0;
		const ptPdhItem_t *values = Values( temperature, PT_PDH_FMT_DOUBLE | PT_PDH_FMT_NOCAP100, buffer, items );
		bool			   found  = false;
		for ( DWORD i = 0; values && i < items; i++ ) {
			if ( !ValidItem( values[i] ) ) {
				continue;
			}
			const double kelvin = values[i].FmtValue.doubleValue * ( tenthsKelvin ? 0.1 : 1.0 );
			if ( kelvin <= 200.0 ) {
				continue; // unpopulated zones read 0
			}
			celsius = found ? Max( celsius, kelvin - 273.15 ) : kelvin - 273.15;
			found	= true;
		}
		return found;
	}

	// cumulative picowatt-hours of the package domains (not _Total, which adds the subdomains)
	bool ReadEnergy( double &picowattHours ) {
		idList<byte>	   buffer;
		DWORD			   items  = 0;
		const ptPdhItem_t *values = Values( energy, PT_PDH_FMT_LARGE, buffer, items );
		bool			   found  = false;
		picowattHours			  = 0.0;
		for ( DWORD i = 0; values && i < items; i++ ) {
			if ( !ValidItem( values[i] ) ) {
				continue;
			}
			const idStr instance = Lower( Narrow( values[i].szName ) );
			if ( !StartsWith( instance, "rapl_package" ) || !EndsWith( instance, "_pkg" ) ) {
				continue;
			}
			picowattHours += (double)values[i].FmtValue.largeValue;
			found = true;
		}
		return found;
	}

	ptLibrary_t		   pdh;
	ptPdhHandle_t	   query, temperature, energy;
	bool			   tenthsKelvin;
	bool			   offered[PT_GPU_SENSOR_COUNT];
	bool			   havePreviousTimes;
	unsigned long long previousIdle, previousTotal;
	bool			   havePreviousEnergy;
	double			   previousEnergy, previousEnergyTime;

	ptPdhStatus_t( WINAPI *pdhOpen )( LPCWSTR, DWORD_PTR, ptPdhHandle_t * );
	ptPdhStatus_t( WINAPI *pdhAdd )( ptPdhHandle_t, LPCWSTR, DWORD_PTR, ptPdhHandle_t * );
	ptPdhStatus_t( WINAPI *pdhCollect )( ptPdhHandle_t );
	ptPdhStatus_t( WINAPI *pdhArray )( ptPdhHandle_t, DWORD, LPDWORD, LPDWORD, ptPdhItem_t * );
	ptPdhStatus_t( WINAPI *pdhClose )( ptPdhHandle_t );
};

}

/*
========================
ptTelemetry::OpenWindowsGpu
========================
*/
idGpuTelemetry *ptTelemetry::OpenWindowsGpu( const ptGpuTelemetryTarget_t &target, idStr &failure ) {
	idGpuTelemetryD3DKMT *telemetry = new idGpuTelemetryD3DKMT();
	if ( telemetry->Open( target, failure ) ) {
		return telemetry;
	}
	delete telemetry;
	return NULL;
}

/*
========================
ptTelemetry::OpenWindowsCpu
========================
*/
idGpuTelemetry *ptTelemetry::OpenWindowsCpu( idStr &failure ) {
	idCpuTelemetryWindows *telemetry = new idCpuTelemetryWindows();
	if ( telemetry->Open( failure ) ) {
		return telemetry;
	}
	delete telemetry;
	return NULL;
}

idGpuTelemetry *PT_GPU_OpenSysfsTelemetry( const char *sysRoot, const ptGpuTelemetryTarget_t &target, idStr &failure,
										   const char *procSelf ) {
	(void)sysRoot;
	(void)target;
	(void)procSelf;
	failure = "sysfs is Linux only";
	return NULL;
}

idGpuTelemetry *PT_CPU_OpenLinuxTelemetry( const char *sysRoot, const char *procRoot, idStr &failure ) {
	(void)sysRoot;
	(void)procRoot;
	failure = "Linux only";
	return NULL;
}
