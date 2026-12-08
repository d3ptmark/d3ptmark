#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/host_info.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <math.h>
#include <string.h>

#include "pt_gpu_telemetry_internal.h"

using namespace ptTelemetry;

/*
========================
PT_GPU_ReadApplePowerSnapshot
========================
*/
bool PT_GPU_ReadApplePowerSnapshot( const char *path, ptGpuTelemetrySample_t &sample, idStr &failure ) {
	failure.Clear();
	if ( !path || path[0] != '/' ) {
		failure = "powermetrics snapshot path must be absolute";
		return false;
	}
	const int fd = open( path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC );
	if ( fd < 0 ) {
		failure = "powermetrics snapshot missing or unreadable";
		return false;
	}
	struct stat info;
	const bool	safe = fstat( fd, &info ) == 0 && S_ISREG( info.st_mode )
		&& info.st_uid == getuid() && !( info.st_mode & ( S_IWGRP | S_IWOTH ) )
		&& info.st_size > 0 && info.st_size <= 65536;
	char   buffer[65537];
	size_t length = 0;
	if ( safe ) {
		while ( length < (size_t)info.st_size ) {
			const ssize_t bytes = read( fd, buffer + length, (size_t)info.st_size - length );
			if ( bytes <= 0 ) {
				break;
			}
			length += (size_t)bytes;
		}
	}
	close( fd );
	if ( !safe || length != (size_t)info.st_size || memchr( buffer, 0, length ) ) {
		failure = "unsafe, oversized or incomplete powermetrics snapshot";
		return false;
	}
	buffer[length] = 0;
	return PT_GPU_ParseApplePowerSnapshot( buffer, (double)time( NULL ), sample, failure );
}

/*
========================
PT_GPU_AppleModelName
========================
*/
idStr PT_GPU_AppleModelName( CFTypeRef model ) {
	char name[256] = {};
	if ( !model ) {
		return "";
	}
	if ( CFGetTypeID( model ) == CFStringGetTypeID() ) {
		return CFStringGetCString( (CFStringRef)model, name, sizeof( name ), kCFStringEncodingUTF8 ) ? name : "";
	}
	if ( CFGetTypeID( model ) == CFDataGetTypeID() ) {
		const UInt8 *bytes	= CFDataGetBytePtr( (CFDataRef)model );
		CFIndex		 length = CFDataGetLength( (CFDataRef)model );
		while ( length > 0 && bytes[length - 1] == 0 ) {
			length--;
		}
		if ( length <= 0 || length >= (CFIndex)sizeof( name ) || memchr( bytes, 0, length ) ) {
			return "";
		}
		CFStringRef text = CFStringCreateWithBytes( kCFAllocatorDefault, bytes, length, kCFStringEncodingUTF8, false );
		if ( !text ) {
			return "";
		}
		const bool valid = CFStringGetCString( text, name, sizeof( name ), kCFStringEncodingUTF8 );
		CFRelease( text );
		return valid ? name : "";
	}
	return "";
}

const char *PT_GPU_AppleStatisticKey( ptGpuSensor_t sensor ) {
	switch ( sensor ) {
		case PT_GPU_UTILIZATION_PCT:
			return "Device Utilization %";
		case PT_GPU_MEMORY_USED_BYTES:
			return "In use system memory";
		default:
			return "";
	}
}

/*
========================
PT_GPU_ReadAppleStatistic
========================
*/
bool PT_GPU_ReadAppleStatistic( CFTypeRef statistics, ptGpuSensor_t sensor, double &result ) {
	const char *key = PT_GPU_AppleStatisticKey( sensor );
	if ( !key[0] ) {
		return false;
	}
	if ( !statistics || CFGetTypeID( statistics ) != CFDictionaryGetTypeID() ) {
		return false;
	}
	CFStringRef name = CFStringCreateWithCString( kCFAllocatorDefault, key, kCFStringEncodingUTF8 );
	if ( !name ) {
		return false;
	}
	CFTypeRef value = CFDictionaryGetValue( (CFDictionaryRef)statistics, name );
	CFRelease( name );
	double number;
	if ( !value || CFGetTypeID( value ) != CFNumberGetTypeID()
		 || !CFNumberGetValue( (CFNumberRef)value, kCFNumberDoubleType, &number )
		 || !isfinite( number ) || number < 0.0 ) {
		return false;
	}
	if ( sensor == PT_GPU_UTILIZATION_PCT ) {
		if ( number > 100.0 ) {
			return false;
		}
	} else {
		// Byte counts must remain exactly representable in the shared double sample.
		if ( number > 9007199254740991.0 || floor( number ) != number ) {
			return false;
		}
	}
	result = number;
	return true;
}

bool PT_GPU_ReadAppleUtilization( CFTypeRef statistics, double &utilization ) {
	return PT_GPU_ReadAppleStatistic( statistics, PT_GPU_UTILIZATION_PCT, utilization );
}

namespace {

class idGpuTelemetryApple : public idGpuTelemetry {
public:
	idGpuTelemetryApple()
		: device( IO_OBJECT_NULL ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			offered[i] = false;
		}
	}

	virtual ~idGpuTelemetryApple() {
		if ( device ) {
			IOObjectRelease( device );
		}
	}

	bool Open( const ptGpuTelemetryTarget_t &target, idStr &failure, const char *snapshot ) {
		powerSnapshot			  = snapshot ? snapshot : "";
		const unsigned int vendor = target.vendorId ? target.vendorId : PT_GPU_VendorFromName( target.name );
		if ( vendor != PT_PCI_VENDOR_APPLE || !target.pciBusId.IsEmpty() ) {
			failure = "only Apple integrated GPUs without a PCI address are supported";
			return false;
		}
		io_iterator_t		iterator = IO_OBJECT_NULL;
		const kern_return_t status	 = IOServiceGetMatchingServices( MACH_PORT_NULL,
																	 IOServiceMatching( "IOAccelerator" ), &iterator );
		if ( status != KERN_SUCCESS ) {
			failure = "IOServiceGetMatchingServices: " + Code( status );
			return false;
		}
		int			 matches = 0;
		io_service_t candidate;
		while ( ( candidate = IOIteratorNext( iterator ) ) != IO_OBJECT_NULL ) {
			CFTypeRef	model = IORegistryEntryCreateCFProperty( candidate, CFSTR( "model" ), kCFAllocatorDefault, 0 );
			const idStr name  = PT_GPU_AppleModelName( model );
			if ( model ) {
				CFRelease( model );
			}
			if ( PT_GPU_VendorFromName( name ) == PT_PCI_VENDOR_APPLE
				 && ( target.name.IsEmpty() || SameDeviceName( target.name, name ) ) ) {
				matches++;
				if ( !device ) {
					device = candidate;
					continue;
				}
			}
			IOObjectRelease( candidate );
		}
		IOObjectRelease( iterator );
		if ( matches != 1 ) {
			failure = matches ? "several matching Apple GPUs; refusing ambiguous sensor attribution" : "no matching Apple IOAccelerator model";
			return false;
		}
		CFTypeRef statistics = Read();
		bool	  any		 = false;
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			const ptGpuSensor_t sensor = (ptGpuSensor_t)i;
			if ( !PT_GPU_AppleStatisticKey( sensor )[0] ) {
				continue;
			}
			double value;
			offered[i] = PT_GPU_ReadAppleStatistic( statistics, sensor, value );
			any		   = any || offered[i];
			if ( !offered[i] ) {
				NotOffered( sensor, "IORegistry PerformanceStatistics property missing or invalid" );
			}
		}
		if ( statistics ) {
			CFRelease( statistics );
		}
		if ( !any ) {
			failure = "matched Apple GPU has no readable supported PerformanceStatistics counters";
			return false;
		}
		if ( !powerSnapshot.IsEmpty() ) {
			offered[PT_GPU_POWER_W]		   = true;
			offered[PT_GPU_CORE_CLOCK_MHZ] = true;
		}
		for ( int i = 0; i < PT_CPU_TEMPERATURE_C; i++ ) {
			if ( i != PT_GPU_UTILIZATION_PCT && !offered[i] ) {
				NotOffered( (ptGpuSensor_t)i,
							i == PT_GPU_MEMORY_USED_BYTES								? "IORegistry in-use unified-memory counter missing or invalid"
								: ( i == PT_GPU_POWER_W || i == PT_GPU_CORE_CLOCK_MHZ ) ? "external powermetrics collector not opted in (r_ptApplePowerSnapshot empty)"
								: i == PT_GPU_TEMPERATURE_C								? "installed powermetrics gpu_power has no verified numeric GPU temperature field, thermal pressure is not temperature"
																						: "no supported unprivileged macOS sensor API" );
			}
		}
		return true;
	}

	virtual const char *Source() const { return powerSnapshot.IsEmpty() ? "apple_iokit" : "apple_iokit+apple_powermetrics"; }

	virtual bool Offers( ptGpuSensor_t sensor ) const { return offered[sensor]; }

	virtual const char *Provenance( ptGpuSensor_t sensor ) const {
		if ( !Offers( sensor ) ) {
			return "";
		}
		switch ( sensor ) {
			case PT_GPU_POWER_W:
				return "external /usr/bin/powermetrics gpu_power: GPU Power (mW converted to W); estimated device-wide subsystem power, not measured board power; not suitable for cross-device comparison";
			case PT_GPU_CORE_CLOCK_MHZ:
				return "external /usr/bin/powermetrics gpu_power: GPU HW active frequency (MHz); sample-average active hardware frequency, not requested clock or memory clock";
			case PT_GPU_UTILIZATION_PCT:
				return "IOAccelerator PerformanceStatistics: Device Utilization %; driver-reported device-wide percentage, not process utilization";
			case PT_GPU_MEMORY_USED_BYTES:
				return "IOAccelerator PerformanceStatistics: In use system memory; driver-reported in-use unified-memory bytes, not process usage, verified physical residency or dedicated VRAM";
			default:
				return "";
		}
	}

	virtual void Sample( ptGpuTelemetrySample_t &sample ) {
		CFTypeRef statistics = Read();
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			const ptGpuSensor_t sensor = (ptGpuSensor_t)i;
			if ( !Offers( sensor ) || !PT_GPU_AppleStatisticKey( sensor )[0] ) {
				continue;
			}
			double value;
			if ( PT_GPU_ReadAppleStatistic( statistics, sensor, value ) ) {
				sample.Set( sensor, value );
			} else {
				sample.Fail( sensor, "IORegistry PerformanceStatistics property missing or invalid" );
			}
		}
		if ( statistics ) {
			CFRelease( statistics );
		}
		if ( !powerSnapshot.IsEmpty() ) {
			idStr failure;
			if ( !PT_GPU_ReadApplePowerSnapshot( powerSnapshot.c_str(), sample, failure ) ) {
				sample.Fail( PT_GPU_POWER_W, failure );
				sample.Fail( PT_GPU_CORE_CLOCK_MHZ, failure );
			}
		}
	}

private:
	CFTypeRef Read() const {
		return IORegistryEntryCreateCFProperty( device, CFSTR( "PerformanceStatistics" ), kCFAllocatorDefault, 0 );
	}

	io_service_t device;
	idStr		 powerSnapshot;
	bool		 offered[PT_GPU_SENSOR_COUNT];
};

}

/*
========================
PT_CPU_AppleUtilization
========================
*/
bool PT_CPU_AppleUtilization( const unsigned int current[4], const unsigned int previous[4], double &utilization ) {
	unsigned long long total = 0, idle = 0;
	for ( int i = 0; i < 4; i++ ) {
		// Mach's aggregate counters wrap individually; subtract before widening.
		const unsigned int delta = current[i] - previous[i];
		total += delta;
		if ( i == CPU_STATE_IDLE ) {
			idle = delta;
		}
	}
	if ( total == 0 ) {
		return false;
	}
	utilization = 100.0 * (double)( total - idle ) / (double)total;
	return true;
}

namespace {

class idCpuTelemetryMacOS : public idGpuTelemetry {
public:
	idCpuTelemetryMacOS()
		: host( mach_host_self() ), havePrevious( false ) {
		NotOffered( PT_CPU_TEMPERATURE_C, "no supported unprivileged macOS package temperature API" );
		NotOffered( PT_CPU_POWER_W, "no supported unprivileged macOS package energy API" );
	}

	virtual ~idCpuTelemetryMacOS() { mach_port_deallocate( mach_task_self(), host ); }

	bool Open( idStr &failure ) {
		host_cpu_load_info_data_t ticks;
		const kern_return_t		  status = Read( ticks );
		if ( status == KERN_SUCCESS ) {
			return true;
		}
		failure = "host_statistics(HOST_CPU_LOAD_INFO): " + Code( status );
		return false;
	}

	virtual const char *Source() const { return "macos_cpu"; }

	virtual bool Offers( ptGpuSensor_t sensor ) const { return sensor == PT_CPU_UTILIZATION_PCT; }

	virtual void Sample( ptGpuTelemetrySample_t &sample ) {
		host_cpu_load_info_data_t current;
		const kern_return_t		  status = Read( current );
		if ( status != KERN_SUCCESS ) {
			havePrevious = false;
			sample.Fail( PT_CPU_UTILIZATION_PCT, ( "host_statistics: " + Code( status ) ).c_str() );
			return;
		}
		double percent;
		if ( havePrevious && PT_CPU_AppleUtilization( current.cpu_ticks, previous.cpu_ticks, percent ) ) {
			sample.Set( PT_CPU_UTILIZATION_PCT, percent );
		}
		previous	 = current;
		havePrevious = true;
	}

private:
	kern_return_t Read( host_cpu_load_info_data_t &ticks ) const {
		mach_msg_type_number_t count  = HOST_CPU_LOAD_INFO_COUNT;
		const kern_return_t	   status = host_statistics( host, HOST_CPU_LOAD_INFO, (host_info_t)&ticks, &count );
		return status == KERN_SUCCESS && count != HOST_CPU_LOAD_INFO_COUNT ? KERN_FAILURE : status;
	}

	host_t					  host;
	bool					  havePrevious;
	host_cpu_load_info_data_t previous;
};

}

/*
========================
ptTelemetry::OpenAppleGpu
========================
*/
idGpuTelemetry *ptTelemetry::OpenAppleGpu( const ptGpuTelemetryTarget_t &target, idStr &failure, const char *snapshot ) {
	idGpuTelemetryApple *telemetry = new idGpuTelemetryApple();
	if ( telemetry->Open( target, failure, snapshot ) ) {
		return telemetry;
	}
	delete telemetry;
	return NULL;
}

/*
========================
ptTelemetry::OpenAppleCpu
========================
*/
idGpuTelemetry *ptTelemetry::OpenAppleCpu( idStr &failure ) {
	idCpuTelemetryMacOS *telemetry = new idCpuTelemetryMacOS();
	if ( telemetry->Open( failure ) ) {
		return telemetry;
	}
	delete telemetry;
	return NULL;
}
