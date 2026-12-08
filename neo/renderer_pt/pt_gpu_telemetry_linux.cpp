#include <dirent.h>
#include <unistd.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pt_gpu_telemetry_internal.h"

using namespace ptTelemetry;

namespace {

/*
===============================================================================

	Linux sysfs provider: amdgpu, i915 and xe expose clocks, power/energy,
	temperatures and fans through hwmon plus driver specific attributes.

===============================================================================
*/

/*
========================
ReadText

Sysfs and procfs files report a size of 0 (or 4096), so read until EOF
========================
*/
static bool ReadText( const char *path, idStr &text ) {
	text.Clear();
	FILE *file = fopen( path, "r" );
	if ( !file ) {
		return false;
	}
	char   buffer[4096];
	size_t count;
	while ( ( count = fread( buffer, 1, sizeof( buffer ), file ) ) > 0 ) {
		text.Append( buffer, (int)count );
	}
	const bool ok = !ferror( file );
	fclose( file );
	return ok;
}

/*
========================
ReadNumber
========================
*/
static bool ReadNumber( const char *path, double &value ) {
	idStr text;
	if ( !ReadText( path, text ) ) {
		return false;
	}
	const char	*begin	= text.c_str();
	char		*end	= NULL;
	const double parsed = strtod( begin, &end );
	if ( end == begin ) {
		return false;
	}
	value = parsed;
	return true;
}

/*
========================
ListDirectory

Sorted entries, without "." names
========================
*/
static void ListDirectory( const char *path, idStrList &entries ) {
	entries.Clear();
	DIR *directory = opendir( path );
	if ( !directory ) {
		return;
	}
	while ( struct dirent *entry = readdir( directory ) ) {
		if ( entry->d_name[0] != '.' ) {
			entries.Append( entry->d_name );
		}
	}
	closedir( directory );
	entries.Sort();
}

/*
========================
UeventValue
========================
*/
static idStr UeventValue( const idStr &uevent, const char *key ) {
	idStrList lines;
	SplitLines( uevent, lines );
	const idStr prefix = idStr( key ) + "=";
	for ( int i = 0; i < lines.Num(); i++ ) {
		if ( StartsWith( lines[i], prefix ) ) {
			return Trim( From( lines[i], prefix.Length() ) );
		}
	}
	return "";
}

/*
========================
IsCardEntry
========================
*/
static bool IsCardEntry( const idStr &name ) {
	if ( !StartsWith( name, "card" ) || name.Length() == 4 ) {
		return false;
	}
	for ( int i = 4; i < name.Length(); i++ ) {
		if ( name[i] < '0' || name[i] > '9' ) {
			return false;
		}
	}
	return true;
}

/*
========================
ParseActiveDpm

MHz of the active level ("1: 1800Mhz *") in an amdgpu pp_dpm_* table
========================
*/
static bool ParseActiveDpm( const idStr &table, double &mhz ) {
	idStrList lines;
	SplitLines( table, lines );
	for ( int i = 0; i < lines.Num(); i++ ) {
		const idStr &line = lines[i];
		if ( line.Find( '*' ) < 0 ) {
			continue;
		}
		const int colon = line.Find( ':' );
		if ( colon < 0 ) {
			continue;
		}
		const char	*begin = line.c_str() + colon + 1;
		char		*end   = NULL;
		const double value = strtod( begin, &end );
		if ( end == begin ) {
			continue;
		}
		mhz = value;
		return true;
	}
	return false;
}

/*
========================
Exists
========================
*/
static bool Exists( const idStr &path ) {
	return !path.IsEmpty() && access( path.c_str(), F_OK ) == 0;
}

/*
========================
Unreadable

Why a sensor file is unusable: missing, or present but not readable by this user
========================
*/
static idStr Unreadable( const idStr &path, const char *missing ) {
	return Exists( path ) ? path + " is readable by root only" : idStr( missing );
}

/*
	DRM fdinfo (Documentation/gpu/drm-usage-stats.rst): per client engine busy
	time ("drm-engine-render: 123 ns", i915 and amdgpu), or busy/total GPU
	cycles ("drm-cycles-rcs" / "drm-total-cycles-rcs", xe), and resident memory
	per region ("drm-resident-local0: 512 KiB"). Only this process's clients are
	read, which is what the benchmark puts on the GPU.
*/
struct ptDrmEngine_t {
	idStr  name;
	double busyNs;		// summed over clients
	double cycles;		// busy cycles, summed over clients
	double totalCycles; // GPU timestamp cycles
	bool   haveBusy, haveCycles, haveTotal;

	ptDrmEngine_t()
		: busyNs( 0.0 ), cycles( 0.0 ), totalCycles( 0.0 ), haveBusy( false ), haveCycles( false ), haveTotal( false ) {}
};

struct ptDrmUsage_t {
	idList<ptDrmEngine_t> engines;
	double				  localBytes, systemBytes;
	bool				  haveLocal, haveMemory;
	int					  clients;

	ptDrmUsage_t()
		: localBytes( 0.0 ), systemBytes( 0.0 ), haveLocal( false ), haveMemory( false ), clients( 0 ) {}

	bool HaveEngines() const {
		for ( int i = 0; i < engines.Num(); i++ ) {
			if ( engines[i].haveBusy || engines[i].haveCycles ) {
				return true;
			}
		}
		return false;
	}

	double MemoryBytes() const { return haveLocal ? localBytes : systemBytes; }

	const ptDrmEngine_t *Find( const idStr &name ) const {
		for ( int i = 0; i < engines.Num(); i++ ) {
			if ( engines[i].name == name ) {
				return &engines[i];
			}
		}
		return NULL;
	}

	ptDrmEngine_t &Engine( const idStr &name ) {
		for ( int i = 0; i < engines.Num(); i++ ) {
			if ( engines[i].name == name ) {
				return engines[i];
			}
		}
		ptDrmEngine_t engine;
		engine.name = name;
		return engines[engines.Append( engine )];
	}
};

/*
========================
DrmBytes
========================
*/
static double DrmBytes( const idStr &value ) {
	const char *begin = value.c_str();
	char	   *end	  = NULL;
	double		bytes = strtod( begin, &end );
	if ( end == begin ) {
		return -1.0;
	}
	const idStr unit = Trim( end );
	if ( unit == "KiB" ) {
		bytes *= 1024.0;
	} else if ( unit == "MiB" ) {
		bytes *= 1024.0 * 1024.0;
	} else if ( unit == "GiB" ) {
		bytes *= 1024.0 * 1024.0 * 1024.0;
	} else if ( !unit.IsEmpty() ) {
		return -1.0;
	}
	return bytes;
}

/*
========================
ParseDrmFdinfo
========================
*/
static void ParseDrmFdinfo( const idStr &text, const idStr &pdev, idStrList &seenClients, ptDrmUsage_t &usage ) {
	idStrList lines, keys, values;
	SplitLines( text, lines );
	idStr driver, device, client;
	bool  resident = false;
	for ( int i = 0; i < lines.Num(); i++ ) {
		const int colon = lines[i].Find( ':' );
		if ( colon < 0 || !StartsWith( lines[i], "drm-" ) ) {
			continue;
		}
		keys.Append( lines[i].Left( colon ) );
		values.Append( Trim( From( lines[i], colon + 1 ) ) );
		const idStr &key = keys[keys.Num() - 1];
		if ( key == "drm-driver" ) {
			driver = values[values.Num() - 1];
		} else if ( key == "drm-pdev" ) {
			device = values[values.Num() - 1];
		} else if ( key == "drm-client-id" ) {
			client = values[values.Num() - 1];
		}
		resident = resident || StartsWith( key, "drm-resident-" );
	}
	if ( driver.IsEmpty() || device.Icmp( pdev ) != 0 ) {
		return;
	}
	// several fds (dup, fork) can share one client; count it once
	if ( !client.IsEmpty() ) {
		if ( seenClients.FindIndex( client ) >= 0 ) {
			return;
		}
		seenClients.Append( client );
	}
	usage.clients++;
	for ( int i = 0; i < keys.Num(); i++ ) {
		const idStr &key   = keys[i];
		const double value = strtod( values[i].c_str(), NULL );
		if ( StartsWith( key, "drm-engine-" ) && !StartsWith( key, "drm-engine-capacity-" ) ) {
			ptDrmEngine_t &engine = usage.Engine( From( key, 11 ) );
			engine.busyNs += value;
			engine.haveBusy = true;
		} else if ( StartsWith( key, "drm-total-cycles-" ) ) {
			ptDrmEngine_t &engine = usage.Engine( From( key, 17 ) );
			engine.totalCycles	  = Max( engine.totalCycles, value );
			engine.haveTotal	  = true;
		} else if ( StartsWith( key, "drm-cycles-" ) ) {
			ptDrmEngine_t &engine = usage.Engine( From( key, 11 ) );
			engine.cycles += value;
			engine.haveCycles = true;
		} else if ( StartsWith( key, "drm-resident-" ) || ( !resident && StartsWith( key, "drm-memory-" ) ) ) {
			// drm-memory-<region> is what amdgpu reported before drm-resident-*
			const idStr	 region = From( key, key.Find( '-', 4 ) + 1 );
			const double bytes	= DrmBytes( values[i] );
			if ( bytes < 0.0 ) {
				continue;
			}
			usage.haveMemory = true;
			// i915 integrated GPUs list the firmware carve-out as "stolen-local0"; it is not device memory
			if ( ( Contains( region, "vram" ) || Contains( region, "local" ) ) && !Contains( region, "stolen" ) ) {
				usage.localBytes += bytes;
				usage.haveLocal = true;
			} else {
				usage.systemBytes += bytes; // only used when the device has no local memory
			}
		}
	}
}

/*
========================
DrmUtilization

Busiest engine between two readings, in percent; false if nothing to compare
========================
*/
static bool DrmUtilization( const ptDrmUsage_t &before, const ptDrmUsage_t &after, double seconds, double &percent ) {
	bool any = false;
	percent	 = 0.0;
	for ( int i = 0; i < after.engines.Num(); i++ ) {
		const ptDrmEngine_t &now = after.engines[i];
		const ptDrmEngine_t *old = before.Find( now.name );
		if ( !old ) {
			continue;
		}
		if ( now.haveBusy && old->haveBusy && seconds > 0.0 && now.busyNs >= old->busyNs ) {
			percent = Max( percent, ( now.busyNs - old->busyNs ) * 1e-9 / seconds * 100.0 );
			any		= true;
		}
		if ( now.haveCycles && old->haveCycles && now.haveTotal && old->haveTotal
			 && now.cycles >= old->cycles && now.totalCycles > old->totalCycles ) {
			percent = Max( percent, ( now.cycles - old->cycles ) / ( now.totalCycles - old->totalCycles ) * 100.0 );
			any		= true;
		}
	}
	percent = Min( percent, 100.0 );
	return any;
}

class idGpuTelemetrySysfs : public idGpuTelemetry {
public:
	idGpuTelemetrySysfs()
		: drmUtilization( false ), drmMemory( false ), havePreviousDrm( false ), previousDrmTime( 0.0 ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			offered[i] = false;
		}
	}

	const char *Source() const { return source.c_str(); }

	bool Offers( ptGpuSensor_t sensor ) const { return offered[sensor]; }

	bool Open( const idStr &root, const ptGpuTelemetryTarget_t &target, idStr &failure, const idStr &procSelf ) {
		idStr		 device, uevent;
		unsigned int domain, bus, slot, function;
		if ( !target.pciBusId.IsEmpty() && PT_GPU_ParsePciBusId( target.pciBusId, domain, bus, slot, function ) ) {
			const idStr path = root + idStr::Format( "/bus/pci/devices/%04x:%02x:%02x.%x", domain, bus, slot, function );
			if ( ReadText( path + "/uevent", uevent ) ) {
				device = path;
			}
		}
		if ( device.IsEmpty() && !FindByVendor( root, target, device, failure ) ) {
			return false;
		}

		ReadText( device + "/uevent", uevent );
		const idStr driver = UeventValue( uevent, "DRIVER" );
		if ( driver != "amdgpu" && driver != "i915" && driver != "xe" ) {
			failure = "unsupported driver '" + driver + "'";
			return false;
		}
		source			= driver + "_sysfs";
		fdinfoDirectory = procSelf + "/fdinfo";
		pdev			= UeventValue( uevent, "PCI_SLOT_NAME" );
		if ( pdev.IsEmpty() ) {
			pdev = From( device, device.Last( '/' ) + 1 );
		}

		idStr	  card, hwmon;
		idStrList entries;
		ListDirectory( device + "/drm", entries );
		for ( int i = 0; i < entries.Num() && card.IsEmpty(); i++ ) {
			if ( IsCardEntry( entries[i] ) ) {
				card = device + "/drm/" + entries[i];
			}
		}
		ListDirectory( device + "/hwmon", entries );
		if ( entries.Num() ) {
			hwmon = device + "/hwmon/" + entries[0];
		}

		if ( driver == "amdgpu" ) {
			Add( PT_GPU_TEMPERATURE_C, VALUE, 0.001, Join( hwmon, "temp1_input" ) );
			Add( PT_GPU_POWER_W, VALUE, 1e-6, Join( hwmon, "power1_average" ), Join( hwmon, "power1_input" ) );
			if ( !Add( PT_GPU_CORE_CLOCK_MHZ, VALUE, 1e-6, Join( hwmon, "freq1_input" ) ) ) {
				Add( PT_GPU_CORE_CLOCK_MHZ, DPM, 1.0, device + "/pp_dpm_sclk" );
			}
			if ( !Add( PT_GPU_MEMORY_CLOCK_MHZ, VALUE, 1e-6, Join( hwmon, "freq2_input" ) ) ) {
				Add( PT_GPU_MEMORY_CLOCK_MHZ, DPM, 1.0, device + "/pp_dpm_mclk" );
			}
			Add( PT_GPU_UTILIZATION_PCT, VALUE, 1.0, device + "/gpu_busy_percent" );
			Add( PT_GPU_MEMORY_USED_BYTES, VALUE, 1.0, device + "/mem_info_vram_used" );
			AddPwm( Join( hwmon, "pwm1" ), Join( hwmon, "pwm1_max" ) );
			Add( PT_GPU_FAN_RPM, VALUE, 1.0, Join( hwmon, "fan1_input" ) );
		} else {
			if ( driver == "xe" ) {
				Add( PT_GPU_CORE_CLOCK_MHZ, VALUE, 1.0, device + "/tile0/gt0/freq0/act_freq", device + "/tile0/gt0/freq0/cur_freq" );
			} else {
				Add( PT_GPU_CORE_CLOCK_MHZ, VALUE, 1.0, Join( card, "gt_act_freq_mhz" ), Join( card, "gt/gt0/rps_act_freq_mhz" ), Join( card, "gt_cur_freq_mhz" ) );
			}
			// discrete GPUs expose an energy counter; integrated ones only through
			// the RAPL uncore domain, which is usually readable by root only
			if ( !Add( PT_GPU_POWER_W, ENERGY, 1e-6, Join( hwmon, "energy1_input" ), Join( hwmon, "energy2_input" ) ) ) {
				idStr		rapl;
				const idStr uncore = root + "/class/powercap/intel-rapl:0:1";
				if ( ReadText( uncore + "/name", rapl ) && Trim( rapl ) == "uncore" ) {
					if ( !Add( PT_GPU_POWER_W, ENERGY, 1e-6, uncore + "/energy_uj" ) ) {
						NotOffered( PT_GPU_POWER_W, Unreadable( uncore + "/energy_uj", "RAPL uncore energy counter missing" ) );
					}
				} else {
					NotOffered( PT_GPU_POWER_W, "no hwmon energy counter or RAPL uncore domain" );
				}
			}
			entries.Clear();
			if ( !hwmon.IsEmpty() ) {
				ListDirectory( hwmon, entries );
			}
			for ( int i = 0; i < entries.Num() && !offered[PT_GPU_TEMPERATURE_C]; i++ ) {
				if ( StartsWith( entries[i], "temp" ) && entries[i].Length() > 6 && EndsWith( entries[i], "_input" ) ) {
					Add( PT_GPU_TEMPERATURE_C, VALUE, 0.001, Join( hwmon, entries[i] ) );
				}
			}
			Add( PT_GPU_FAN_RPM, VALUE, 1.0, Join( hwmon, "fan1_input" ) );
			if ( !offered[PT_GPU_TEMPERATURE_C] ) {
				NotOffered( PT_GPU_TEMPERATURE_C, hwmon.IsEmpty() ? "no GPU hwmon (integrated GPU, see cpu_temperature)" : "no hwmon temperature" );
			}
		}
		if ( !offered[PT_GPU_MEMORY_USED_BYTES] && driver == "amdgpu" ) {
			NotOffered( PT_GPU_MEMORY_USED_BYTES, "mem_info_vram_used missing" );
		}
		OpenDrmUsage();

		bool any = false;
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			any = any || offered[i];
		}
		if ( !any ) {
			failure = "no readable " + driver + " sensors";
			return false;
		}
		return true;
	}

	void Sample( ptGpuTelemetrySample_t &sample ) {
		const double now = Seconds();
		for ( int i = 0; i < sensors.Num(); i++ ) {
			sensor_t &s		= sensors[i];
			double	  value = 0.0;
			switch ( s.kind ) {
				case VALUE:
					if ( ReadNumber( s.path, value ) ) {
						sample.Set( s.id, value * s.scale );
					} else {
						sample.Fail( s.id, "unreadable" );
					}
					break;
				case DPM: {
					idStr table;
					if ( ReadText( s.path, table ) && ParseActiveDpm( table, value ) ) {
						sample.Set( s.id, value * s.scale );
					} else {
						sample.Fail( s.id, "unreadable" );
					}
					break;
				}
				case PWM: {
					double maximum = 255.0;
					if ( !s.path2.IsEmpty() && ( !ReadNumber( s.path2, maximum ) || maximum <= 0.0 ) ) {
						maximum = 255.0;
					}
					if ( ReadNumber( s.path, value ) ) {
						sample.Set( s.id, value * 100.0 / maximum );
					} else {
						sample.Fail( s.id, "unreadable" );
					}
					break;
				}
				case ENERGY:
					if ( !ReadNumber( s.path, value ) ) {
						sample.Fail( s.id, "unreadable" );
						s.havePrevious = false;
						break;
					}
					// counter wrap or first sample: no rate this time
					if ( s.havePrevious && value >= s.previousEnergy && now > s.previousTime ) {
						sample.Set( s.id, ( value - s.previousEnergy ) * s.scale / ( now - s.previousTime ) );
					}
					s.previousEnergy = value;
					s.previousTime	 = now;
					s.havePrevious	 = true;
					break;
			}
		}
		if ( drmUtilization || drmMemory ) {
			SampleDrmUsage( sample, now );
		}
	}

private:
	// device-wide attributes are preferred; this process's DRM clients fill the
	// gaps (i915 and xe have no utilization or memory attribute)
	void OpenDrmUsage() {
		if ( offered[PT_GPU_UTILIZATION_PCT] && offered[PT_GPU_MEMORY_USED_BYTES] ) {
			return;
		}
		ptDrmUsage_t usage;
		ReadDrmUsage( usage );
		const idStr none = usage.clients ? idStr( "the driver's fdinfo has no " ) : "no DRM client of this process on " + pdev + " has ";
		if ( !offered[PT_GPU_UTILIZATION_PCT] ) {
			drmUtilization = offered[PT_GPU_UTILIZATION_PCT] = usage.HaveEngines();
			if ( !drmUtilization ) {
				NotOffered( PT_GPU_UTILIZATION_PCT, none + "engine usage" );
			}
		}
		if ( !offered[PT_GPU_MEMORY_USED_BYTES] ) {
			drmMemory = offered[PT_GPU_MEMORY_USED_BYTES] = usage.haveMemory;
			if ( !drmMemory ) {
				NotOffered( PT_GPU_MEMORY_USED_BYTES, none + "memory usage" );
			}
		}
		if ( drmUtilization || drmMemory ) {
			source += "+fdinfo";
		}
		previousDrm		= usage;
		previousDrmTime = Seconds();
		havePreviousDrm = true;
	}

	void ReadDrmUsage( ptDrmUsage_t &usage ) const {
		idStrList clients, entries;
		ListDirectory( fdinfoDirectory, entries );
		for ( int i = 0; i < entries.Num(); i++ ) {
			idStr text;
			if ( ReadText( fdinfoDirectory + "/" + entries[i], text ) && Contains( text, "drm-driver:" ) ) {
				ParseDrmFdinfo( text, pdev, clients, usage );
			}
		}
	}

	void SampleDrmUsage( ptGpuTelemetrySample_t &sample, double now ) {
		ptDrmUsage_t usage;
		ReadDrmUsage( usage );
		if ( drmUtilization ) {
			double percent = 0.0;
			if ( !usage.clients ) {
				sample.Fail( PT_GPU_UTILIZATION_PCT, "no_drm_client" );
			} else if ( havePreviousDrm && DrmUtilization( previousDrm, usage, now - previousDrmTime, percent ) ) {
				sample.Set( PT_GPU_UTILIZATION_PCT, percent );
			}
			// a client that appeared since the last reading has no rate yet
		}
		if ( drmMemory ) {
			if ( usage.haveMemory ) {
				sample.Set( PT_GPU_MEMORY_USED_BYTES, usage.MemoryBytes() );
			} else {
				sample.Fail( PT_GPU_MEMORY_USED_BYTES, "no_drm_client" );
			}
		}
		previousDrm		= usage;
		previousDrmTime = now;
		havePreviousDrm = true;
	}

	enum kind_t {
		VALUE,
		DPM,
		PWM,
		ENERGY
	};

	struct sensor_t {
		ptGpuSensor_t id;
		kind_t		  kind;
		double		  scale;
		idStr		  path, path2;
		bool		  havePrevious;
		double		  previousEnergy, previousTime;
	};

	// empty when the directory is missing, so the candidate is skipped
	static idStr Join( const idStr &directory, const char *file ) {
		return directory.IsEmpty() ? idStr() : directory + "/" + file;
	}

	static bool Readable( kind_t kind, const idStr &path ) {
		if ( path.IsEmpty() ) {
			return false;
		}
		if ( kind == DPM ) {
			idStr  table;
			double mhz;
			return ReadText( path, table ) && ParseActiveDpm( table, mhz );
		}
		double value;
		return ReadNumber( path, value );
	}

	// adds the first readable candidate path
	bool Add( ptGpuSensor_t id, kind_t kind, double scale, const idStr &a,
			  const idStr &b = idStr(), const idStr &c = idStr() ) {
		if ( offered[id] ) {
			return true;
		}
		const idStr *candidates[3] = { &a, &b, &c };
		for ( int i = 0; i < 3; i++ ) {
			if ( !Readable( kind, *candidates[i] ) ) {
				continue;
			}
			sensor_t s;
			s.id			 = id;
			s.kind			 = kind;
			s.scale			 = scale;
			s.path			 = *candidates[i];
			s.havePrevious	 = false;
			s.previousEnergy = 0.0;
			s.previousTime	 = 0.0;
			sensors.Append( s );
			offered[id] = true;
			return true;
		}
		return false;
	}

	void AddPwm( const idStr &pwm, const idStr &maximum ) {
		if ( !Readable( VALUE, pwm ) ) {
			return;
		}
		sensor_t s;
		s.id			 = PT_GPU_FAN_PCT;
		s.kind			 = PWM;
		s.scale			 = 1.0;
		s.path			 = pwm;
		s.path2			 = Readable( VALUE, maximum ) ? maximum : idStr();
		s.havePrevious	 = false;
		s.previousEnergy = 0.0;
		s.previousTime	 = 0.0;
		sensors.Append( s );
		offered[PT_GPU_FAN_PCT] = true;
	}

	// no PCI address from the backend: accept the only supported GPU of the target's vendor
	static bool FindByVendor( const idStr &root, const ptGpuTelemetryTarget_t &target,
							  idStr &device, idStr &failure ) {
		idStrList found, slots, cards;
		ListDirectory( root + "/class/drm", cards );
		for ( int i = 0; i < cards.Num(); i++ ) {
			if ( !IsCardEntry( cards[i] ) ) {
				continue;
			}
			const idStr path = root + "/class/drm/" + cards[i] + "/device";
			idStr		uevent;
			if ( !ReadText( path + "/uevent", uevent ) ) {
				continue;
			}
			const idStr driver = UeventValue( uevent, "DRIVER" );
			if ( driver != "amdgpu" && driver != "i915" && driver != "xe" ) {
				continue;
			}
			unsigned int vendor = 0, product = 0;
			sscanf( UeventValue( uevent, "PCI_ID" ).c_str(), "%x:%x", &vendor, &product );
			if ( target.vendorId && vendor != target.vendorId ) {
				continue;
			}
			const idStr slot = UeventValue( uevent, "PCI_SLOT_NAME" );
			if ( slots.FindIndex( slot ) >= 0 ) {
				continue;
			}
			slots.Append( slot );
			found.Append( path );
		}
		if ( found.Num() == 1 ) {
			device = found[0];
			return true;
		}
		failure = found.Num() == 0 ? "no amdgpu/i915/xe GPU found" : "several GPUs match and no PCI address is known";
		return false;
	}

	idStr			 source;
	idList<sensor_t> sensors;
	bool			 offered[PT_GPU_SENSOR_COUNT];

	idStr		 fdinfoDirectory, pdev;
	bool		 drmUtilization, drmMemory, havePreviousDrm;
	ptDrmUsage_t previousDrm;
	double		 previousDrmTime;
};

/*
===============================================================================

	Linux CPU provider: utilization from /proc/stat, temperature from the CPU
	hwmon driver (or a CPU thermal zone), package power from the powercap RAPL
	energy counters (intel_rapl also serves AMD Zen). Since the PLATYPUS fixes
	energy_uj is readable by root only on most distributions.

===============================================================================
*/

class idCpuTelemetryLinux : public idGpuTelemetry {
public:
	idCpuTelemetryLinux()
		: havePreviousStat( false ), previousBusy( 0.0 ), previousTotal( 0.0 ),
		  havePreviousEnergy( false ), previousEnergyTime( 0.0 ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			offered[i] = false;
		}
	}

	const char *Source() const { return "linux_cpu"; }

	bool Offers( ptGpuSensor_t sensor ) const { return offered[sensor]; }

	bool Open( const idStr &sysRoot, const idStr &procRoot, idStr &failure ) {
		statPath = procRoot + "/stat";
		double busy, total;
		offered[PT_CPU_UTILIZATION_PCT] = ReadStat( busy, total );
		if ( !offered[PT_CPU_UTILIZATION_PCT] ) {
			NotOffered( PT_CPU_UTILIZATION_PCT, statPath + " unreadable" );
		}

		offered[PT_CPU_TEMPERATURE_C] = FindTemperature( sysRoot );
		if ( !offered[PT_CPU_TEMPERATURE_C] ) {
			NotOffered( PT_CPU_TEMPERATURE_C, "no k10temp/zenpower/coretemp hwmon or CPU thermal zone" );
		}

		FindPackageEnergy( sysRoot );
		offered[PT_CPU_POWER_W] = energyPaths.Num() > 0;

		if ( !offered[PT_CPU_UTILIZATION_PCT] && !offered[PT_CPU_TEMPERATURE_C] && !offered[PT_CPU_POWER_W] ) {
			failure = "no readable CPU sensors (" + unavailable + ")";
			return false;
		}
		return true;
	}

	void Sample( ptGpuTelemetrySample_t &sample ) {
		if ( offered[PT_CPU_UTILIZATION_PCT] ) {
			double busy, total;
			if ( !ReadStat( busy, total ) ) {
				sample.Fail( PT_CPU_UTILIZATION_PCT, "unreadable" );
				havePreviousStat = false;
			} else {
				if ( havePreviousStat && total > previousTotal && busy >= previousBusy ) {
					sample.Set( PT_CPU_UTILIZATION_PCT, Min( 100.0, ( busy - previousBusy ) * 100.0 / ( total - previousTotal ) ) );
				}
				previousBusy	 = busy;
				previousTotal	 = total;
				havePreviousStat = true;
			}
		}
		if ( offered[PT_CPU_TEMPERATURE_C] ) {
			double value;
			if ( ReadNumber( temperaturePath, value ) ) {
				sample.Set( PT_CPU_TEMPERATURE_C, value * 0.001 );
			} else {
				sample.Fail( PT_CPU_TEMPERATURE_C, "unreadable" );
			}
		}
		if ( offered[PT_CPU_POWER_W] ) {
			SamplePower( sample );
		}
	}

private:
	// jiffies: busy excludes idle and iowait; guest time is already in user
	bool ReadStat( double &busy, double &total ) const {
		idStr text;
		if ( !ReadText( statPath, text ) || !StartsWith( text, "cpu " ) ) {
			return false;
		}
		const char *p		 = text.c_str() + 4;
		double		field[8] = {};
		int			count	 = 0;
		while ( count < 8 ) {
			char		*end   = NULL;
			const double value = strtod( p, &end );
			if ( end == p || *p == '\n' ) {
				break;
			}
			field[count++] = value;
			p			   = end;
			if ( *p == '\n' ) {
				break;
			}
		}
		if ( count < 4 ) {
			return false;
		}
		total = 0.0;
		for ( int i = 0; i < count; i++ ) {
			total += field[i];
		}
		busy = total - field[3] - ( count > 4 ? field[4] : 0.0 );
		return true;
	}

	bool FindTemperature( const idStr &sysRoot ) {
		// preferred driver first; Tdie is Tctl without AMD's fan-curve offset
		static const char *const drivers[] = { "zenpower", "k10temp", "coretemp", "cpu_thermal" };
		static const char *const labels[]  = { "Tdie", "Tctl", "Package id 0" };
		const idStr				 base	   = sysRoot + "/class/hwmon";
		idStrList				 monitors, entries;
		ListDirectory( base, monitors );
		for ( size_t d = 0; d < sizeof( drivers ) / sizeof( drivers[0] ); d++ ) {
			for ( int m = 0; m < monitors.Num(); m++ ) {
				const idStr hwmon = base + "/" + monitors[m];
				idStr		name;
				if ( !ReadText( hwmon + "/name", name ) || Trim( name ) != drivers[d] ) {
					continue;
				}
				ListDirectory( hwmon, entries );
				for ( size_t l = 0; l < sizeof( labels ) / sizeof( labels[0] ); l++ ) {
					for ( int e = 0; e < entries.Num(); e++ ) {
						const idStr &entry = entries[e];
						idStr		 label;
						if ( !StartsWith( entry, "temp" ) || entry.Length() < 7 || !EndsWith( entry, "_label" ) ) {
							continue;
						}
						if ( !ReadText( hwmon + "/" + entry, label ) || Trim( label ) != labels[l] ) {
							continue;
						}
						if ( UseTemperature( hwmon + "/" + entry.Left( entry.Length() - 6 ) + "_input" ) ) {
							return true;
						}
					}
				}
				if ( UseTemperature( hwmon + "/temp1_input" ) ) {
					return true;
				}
			}
		}
		static const char *const zones[] = { "x86_pkg_temp", "cpu-thermal", "cpu_thermal" };
		const idStr				 thermal = sysRoot + "/class/thermal";
		ListDirectory( thermal, entries );
		for ( size_t z = 0; z < sizeof( zones ) / sizeof( zones[0] ); z++ ) {
			for ( int e = 0; e < entries.Num(); e++ ) {
				idStr type;
				if ( !StartsWith( entries[e], "thermal_zone" ) || !ReadText( thermal + "/" + entries[e] + "/type", type ) ) {
					continue;
				}
				if ( Trim( type ) == zones[z] && UseTemperature( thermal + "/" + entries[e] + "/temp" ) ) {
					return true;
				}
			}
		}
		return false;
	}

	bool UseTemperature( const idStr &path ) {
		double value;
		if ( !ReadNumber( path, value ) ) {
			return false;
		}
		temperaturePath = path;
		return true;
	}

	// every package domain (intel-rapl:N, not the intel-rapl:N:M subdomains), summed for multi-socket
	void FindPackageEnergy( const idStr &sysRoot ) {
		const idStr base = sysRoot + "/class/powercap";
		idStrList	entries;
		ListDirectory( base, entries );
		idStr why = "no RAPL package domain in " + base;
		for ( int i = 0; i < entries.Num(); i++ ) {
			const idStr &entry = entries[i];
			// intel-rapl-mmio:N duplicates the package domain for power limits only
			int colons = 0;
			for ( int c = 0; c < entry.Length(); c++ ) {
				colons += entry[c] == ':';
			}
			if ( !StartsWith( entry, "intel-rapl:" ) || colons != 1 ) {
				continue;
			}
			const idStr domain = base + "/" + entry;
			idStr		name;
			if ( !ReadText( domain + "/name", name ) || !StartsWith( Trim( name ), "package" ) ) {
				continue;
			}
			double value, range = 0.0;
			if ( !ReadNumber( domain + "/energy_uj", value ) ) {
				why = Unreadable( domain + "/energy_uj", "RAPL energy counter missing" );
				energyPaths.Clear();
				energyRanges.Clear();
				break;
			}
			ReadNumber( domain + "/max_energy_range_uj", range );
			energyPaths.Append( domain + "/energy_uj" );
			energyRanges.Append( range );
		}
		energyPrevious.AssureSize( energyPaths.Num(), 0.0 );
		if ( energyPaths.Num() == 0 ) {
			NotOffered( PT_CPU_POWER_W, why );
		}
	}

	void SamplePower( ptGpuTelemetrySample_t &sample ) {
		const double   now = Seconds();
		idList<double> values;
		values.AssureSize( energyPaths.Num(), 0.0 );
		for ( int i = 0; i < energyPaths.Num(); i++ ) {
			if ( !ReadNumber( energyPaths[i], values[i] ) ) {
				sample.Fail( PT_CPU_POWER_W, "unreadable" );
				havePreviousEnergy = false;
				return;
			}
		}
		if ( havePreviousEnergy && now > previousEnergyTime ) {
			double joules = 0.0;
			bool   ok	  = true;
			for ( int i = 0; i < values.Num(); i++ ) {
				double delta = values[i] - energyPrevious[i];
				if ( delta < 0.0 ) {
					if ( energyRanges[i] <= 0.0 ) {
						ok = false;
						break;
					} // wrapped, range unknown: skip this rate
					delta += energyRanges[i];
				}
				joules += delta * 1e-6;
			}
			if ( ok ) {
				sample.Set( PT_CPU_POWER_W, joules / ( now - previousEnergyTime ) );
			}
		}
		energyPrevious	   = values;
		previousEnergyTime = now;
		havePreviousEnergy = true;
	}

	bool		   offered[PT_GPU_SENSOR_COUNT];
	idStr		   statPath, temperaturePath;
	bool		   havePreviousStat;
	double		   previousBusy, previousTotal;
	idStrList	   energyPaths;
	idList<double> energyRanges, energyPrevious;
	bool		   havePreviousEnergy;
	double		   previousEnergyTime;
};

}

/*
========================
PT_GPU_OpenSysfsTelemetry
========================
*/
idGpuTelemetry *PT_GPU_OpenSysfsTelemetry( const char *sysRoot, const ptGpuTelemetryTarget_t &target, idStr &failure,
										   const char *procSelf ) {
	idGpuTelemetrySysfs *telemetry = new idGpuTelemetrySysfs();
	if ( telemetry->Open( sysRoot, target, failure, procSelf ) ) {
		return telemetry;
	}
	delete telemetry;
	return NULL;
}

/*
========================
PT_CPU_OpenLinuxTelemetry
========================
*/
idGpuTelemetry *PT_CPU_OpenLinuxTelemetry( const char *sysRoot, const char *procRoot, idStr &failure ) {
	idCpuTelemetryLinux *telemetry = new idCpuTelemetryLinux();
	if ( telemetry->Open( sysRoot, procRoot, failure ) ) {
		return telemetry;
	}
	delete telemetry;
	return NULL;
}
