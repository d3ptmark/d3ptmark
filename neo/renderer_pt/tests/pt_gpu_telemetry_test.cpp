// GPU telemetry: PCI/vendor parsing, fake Linux sysfs/DRM/CPU sensors, macOS
// model/statistics validation, CPU tick arithmetic and live read-only providers.
// NVML, D3DKMT and the Windows CPU provider need real systems and are not covered.
// standard headers before idlib: idlib/Str.h redirects snprintf, which breaks MSVC's <cstdio>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <ctime>

#ifndef _WIN32
#include <ftw.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "renderer_pt/pt_gpu_telemetry.h"
#include "renderer_pt/pt_live_telemetry.h"
#include "sys/sys_sdl.h"

class idCommon;
idCommon *common = NULL;	// idlib links against the engine global

static int failures = 0;

#define CHECK( condition ) do { \
	if ( !( condition ) ) { std::fprintf( stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition ); failures++; } \
} while ( 0 )

/*
========================
Near
========================
*/
static bool Near( double a, double b ) { return std::fabs( a - b ) <= 1e-6 * std::fmax( 1.0, std::fabs( b ) ); }

static void TestLiveHistory() {
	const idStr reasons = "cpu_temperature:CPU unavailable;cpu_power:CPU power unavailable;power:powermetrics privilege denied (sudo -n)";
	CHECK( PT_TelemetrySensorReason( reasons, PT_GPU_TEMPERATURE_C ).IsEmpty() );
	CHECK( PT_TelemetrySensorReason( reasons, PT_CPU_TEMPERATURE_C ) == "CPU unavailable" );
	CHECK( PT_TelemetrySensorReason( reasons, PT_GPU_POWER_W ) == "powermetrics privilege denied (sudo -n)" );
	CHECK( PT_TelemetrySensorReason( reasons, PT_CPU_POWER_W ) == "CPU power unavailable" );
	CHECK( PT_TelemetrySensorReason( "", PT_GPU_UTILIZATION_PCT ).IsEmpty() );
	ptTelemetryHistory_t history;
	ptGpuTelemetrySample_t sample;
	sample.Clear();
	sample.Set( PT_GPU_UTILIZATION_PCT, 0 );
	history.Add( 0, sample );
	CHECK( history.count == 1 && history.sequence == 1 );
	CHECK( history.Get( 0 ).sample.valid[PT_GPU_UTILIZATION_PCT] );
	CHECK( history.Get( 0 ).sample.value[PT_GPU_UTILIZATION_PCT] == 0 );
	CHECK( !history.Get( 0 ).sample.valid[PT_CPU_UTILIZATION_PCT] );
	sample.Clear();
	sample.Set( PT_CPU_UTILIZATION_PCT, 42 );
	sample.Fail( PT_GPU_POWER_W, "privilege denied" );
	history.Add( 1, sample );
	CHECK( !history.Get( 1 ).sample.valid[PT_GPU_UTILIZATION_PCT] );
	CHECK( !history.Get( 1 ).sample.valid[PT_GPU_POWER_W] );
	CHECK( history.Get( 1 ).sample.valid[PT_CPU_UTILIZATION_PCT] );
	CHECK( history.Get( 1 ).sample.errors.Find( "privilege denied" ) >= 0 );
	// Each row retains its independent validity; missing values are never filled.
	CHECK( !history.Get( 0 ).sample.valid[PT_GPU_TEMPERATURE_C] );
	for ( int i = 2; i < 145; i++ ) history.Add( i * 1.1, sample );
	CHECK( history.count == ptTelemetryHistory_t::CAPACITY && history.sequence == 145 );
	CHECK( Near( history.Get( 0 ).seconds, 25 * 1.1 ) );
	CHECK( Near( history.Get( history.count - 1 ).seconds, 144 * 1.1 ) );
	history = ptTelemetryHistory_t();
	CHECK( history.count == 0 && history.sequence == 0 && history.next == 0 );
}

#ifdef __APPLE__
static void TestLiveWorker() {
	CHECK( SDL_Init( SDL_INIT_TIMER ) == 0 );
	idLiveTelemetry live;
	ptGpuTelemetryTarget_t target;
	target.name = "not a rendering GPU";
	CHECK( live.Start( target, "" ) );
	CHECK( live.Info().source == "macos_cpu" );
	CHECK( live.Info().failure.Find( "gpu:" ) >= 0 );
	ptTelemetryHistory_t history;
	SDL_Delay( 1150 );
	CHECK( live.Read( history ) );
	CHECK( history.count >= 2 && history.count <= 3 );
	CHECK( !history.Get( 0 ).sample.valid[PT_CPU_UTILIZATION_PCT] );
	CHECK( history.Get( history.count - 1 ).sample.valid[PT_CPU_UTILIZATION_PCT] );
	CHECK( history.Get( history.count - 1 ).seconds >= 1 );
	live.Stop();
	CHECK( !live.Read( history ) );
	target.name.Clear();
	target.vendorId = 0x106b;
	// Unavailable privileged sensors must not prevent public GPU/CPU sampling.
	CHECK( live.Start( target, "/nonexistent-d3ptmark-live-power-snapshot" ) );
	history = ptTelemetryHistory_t();
	SDL_Delay( 1150 );
	CHECK( live.Read( history ) );
	const auto &last = history.Get( history.count - 1 ).sample;
	CHECK( last.valid[PT_CPU_UTILIZATION_PCT] );
	CHECK( !last.valid[PT_GPU_TEMPERATURE_C] && !last.valid[PT_GPU_MEMORY_USED_BYTES] );
	CHECK( !last.valid[PT_GPU_POWER_W] && !last.valid[PT_GPU_CORE_CLOCK_MHZ] );
	if ( live.Info().offered[PT_GPU_UTILIZATION_PCT] ) {
		CHECK( last.valid[PT_GPU_UTILIZATION_PCT] );
		CHECK( last.errors.Find( "snapshot missing or unreadable" ) >= 0 );
	}
	live.Stop();
	SDL_Quit();
}
#endif

static void TestParsing() {
	unsigned int domain = 99, bus = 99, device = 99, function = 99;
	CHECK( PT_GPU_ParsePciBusId( "00000000:03:00.0", domain, bus, device, function ) );
	CHECK( domain == 0 && bus == 3 && device == 0 && function == 0 );
	CHECK( PT_GPU_ParsePciBusId( "0001:c1:1f.7", domain, bus, device, function ) );
	CHECK( domain == 1 && bus == 0xc1 && device == 0x1f && function == 7 );
	CHECK( PT_GPU_ParsePciBusId( "02:00.1", domain, bus, device, function ) );
	CHECK( domain == 0 && bus == 2 && device == 0 && function == 1 );
	CHECK( !PT_GPU_ParsePciBusId( "", domain, bus, device, function ) );
	CHECK( !PT_GPU_ParsePciBusId( "0000:03:20.0", domain, bus, device, function ) );	// device > 0x1f
	CHECK( !PT_GPU_ParsePciBusId( "0000:03:00.0x", domain, bus, device, function ) );

	CHECK( PT_GPU_VendorFromName( "NVIDIA GeForce RTX 4090" ) == 0x10de );
	CHECK( PT_GPU_VendorFromName( "Quadro RTX 4000" ) == 0x10de );
	CHECK( PT_GPU_VendorFromName( "AMD Radeon RX 7900 XTX" ) == 0x1002 );
	CHECK( PT_GPU_VendorFromName( "Radeon RX 6800" ) == 0x1002 );
	CHECK( PT_GPU_VendorFromName( "Mesa Intel(R) Graphics (MTL)" ) == 0x8086 );
	CHECK( PT_GPU_VendorFromName( "Intel(R) Arc(TM) A770 Graphics" ) == 0x8086 );
	CHECK( PT_GPU_VendorFromName( "gfx1100" ) == 0 );
	CHECK( PT_GPU_VendorFromName( "llvmpipe" ) == 0 );
	CHECK( PT_GPU_VendorFromName( "Apple M3 Pro" ) == 0x106b );
	CHECK( PT_GPU_VendorFromName( "APPLE M4" ) == 0x106b );
}

#ifdef __APPLE__
static std::string ApplePowerFixture( const std::string &body, const char *status = "ok", const char *timestamp = "1000" ) {
	return std::string( "D3PT_POWERMETRICS_V1\ntimestamp=" ) + timestamp + "\nstatus=" + status + "\n" + body + "\nD3PT_END\n";
}

static void TestApplePowerParsing() {
	ptGpuTelemetrySample_t sample;
	idStr failure;
	const std::string body = "*** GPU usage ***\nGPU HW active frequency: 1398 MHz\nGPU Power: 1234 mW\nThermal pressure: Nominal";
	sample.Clear();
	CHECK( PT_GPU_ParseApplePowerSnapshot( ApplePowerFixture( body ).c_str(), 1001, sample, failure ) );
	CHECK( failure.IsEmpty() && sample.errors.IsEmpty() );
	CHECK( sample.valid[PT_GPU_POWER_W] && Near( sample.value[PT_GPU_POWER_W], 1.234 ) );
	CHECK( sample.valid[PT_GPU_CORE_CLOCK_MHZ] && Near( sample.value[PT_GPU_CORE_CLOCK_MHZ], 1398 ) );
	CHECK( !sample.valid[PT_GPU_TEMPERATURE_C] && !sample.valid[PT_GPU_UTILIZATION_PCT] );
	sample.Clear();
	CHECK( PT_GPU_ParseApplePowerSnapshot( ApplePowerFixture( "GPU Power: 0 mW\nGPU HW active frequency: 0 MHz" ).c_str(), 1000, sample, failure ) );
	CHECK( sample.valid[PT_GPU_POWER_W] && sample.value[PT_GPU_POWER_W] == 0 );
	CHECK( sample.valid[PT_GPU_CORE_CLOCK_MHZ] && sample.value[PT_GPU_CORE_CLOCK_MHZ] == 0 );
	const char *invalid[] = { "NaN", "Inf", "-1", "1000001", "1e3", "12x", "", "0.0.1" };
	for ( unsigned int i = 0; i < sizeof( invalid ) / sizeof( invalid[0] ); i++ ) {
		sample.Clear();
		CHECK( PT_GPU_ParseApplePowerSnapshot( ApplePowerFixture( std::string( "GPU Power: " ) + invalid[i] + " mW\nGPU HW active frequency: 100 MHz" ).c_str(), 1000, sample, failure ) );
		CHECK( !sample.valid[PT_GPU_POWER_W] && sample.valid[PT_GPU_CORE_CLOCK_MHZ] && !sample.errors.IsEmpty() );
	}
	const char *badBodies[] = { "", "GPU Power: 1 W", "GPU Power: 1 mW\nGPU Power: 2 mW",
		"CPU Power: 200 mW\nCombined Power (CPU + GPU + ANE): 1000 mW\nThermal pressure: Serious",
		"GPU HW active frequency: 10001 MHz", "GPU requested frequency: 100 MHz" };
	for ( unsigned int i = 0; i < sizeof( badBodies ) / sizeof( badBodies[0] ); i++ ) {
		sample.Clear();
		CHECK( PT_GPU_ParseApplePowerSnapshot( ApplePowerFixture( badBodies[i] ).c_str(), 1000, sample, failure ) );
		CHECK( !sample.valid[PT_GPU_POWER_W] && !sample.valid[PT_GPU_CORE_CLOCK_MHZ] && !sample.valid[PT_GPU_TEMPERATURE_C] );
		CHECK( !sample.errors.IsEmpty() );
	}
	const std::string badSnapshots[] = { "", "D3PT_POWERMETRICS_V1\ntimestamp=1000\nstatus=ok\nGPU Power: 1 mW",
		ApplePowerFixture( body, "ok", "994" ), ApplePowerFixture( body, "ok", "1003" ),
		ApplePowerFixture( body, "ok", "NaN" ), ApplePowerFixture( body, "failed" ),
		ApplePowerFixture( body, "denied" ), ApplePowerFixture( body ) + "garbage\n",
		std::string( 65537, 'X' ) };
	for ( unsigned int i = 0; i < sizeof( badSnapshots ) / sizeof( badSnapshots[0] ); i++ ) {
		sample.Clear();
		CHECK( !PT_GPU_ParseApplePowerSnapshot( badSnapshots[i].c_str(), 1000, sample, failure ) );
		CHECK( !failure.IsEmpty() && !sample.valid[PT_GPU_POWER_W] && !sample.valid[PT_GPU_CORE_CLOCK_MHZ] );
	}
	sample.Clear();
	CHECK( !PT_GPU_ParseApplePowerSnapshot( ApplePowerFixture( body, "denied" ).c_str(), 1000, sample, failure ) );
	CHECK( failure.Find( "privilege denied" ) >= 0 );
}

static void TestAppleStatistics() {
	CHECK( PT_GPU_AppleModelName( NULL ).IsEmpty() );
	CHECK( PT_GPU_AppleModelName( kCFBooleanTrue ).IsEmpty() );
	CHECK( PT_GPU_AppleModelName( CFSTR( "Apple M3 Pro" ) ) == "Apple M3 Pro" );
	const char model[] = "Apple M3 Pro";
	CFDataRef data = CFDataCreate( kCFAllocatorDefault, (const UInt8 *)model, sizeof( model ) );
	CHECK( PT_GPU_AppleModelName( data ) == model );
	CFRelease( data );
	data = CFDataCreate( kCFAllocatorDefault, (const UInt8 *)model, sizeof( model ) - 1 );
	CHECK( PT_GPU_AppleModelName( data ) == model );
	CFRelease( data );
	const UInt8 malformed[] = { 'A', 0, 'B' };
	data = CFDataCreate( kCFAllocatorDefault, malformed, sizeof( malformed ) );
	CHECK( PT_GPU_AppleModelName( data ).IsEmpty() );
	CFRelease( data );
	double percent = -1.0;
	CHECK( !PT_GPU_ReadAppleUtilization( NULL, percent ) );
	CHECK( !PT_GPU_ReadAppleUtilization( CFSTR( "not a dictionary" ), percent ) );
	CFMutableDictionaryRef statistics = CFDictionaryCreateMutable( kCFAllocatorDefault, 0,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks );
	CHECK( !PT_GPU_ReadAppleUtilization( statistics, percent ) );
	CFDictionarySetValue( statistics, CFSTR( "Device Utilization %" ), CFSTR( "99" ) );
	CHECK( !PT_GPU_ReadAppleUtilization( statistics, percent ) );
	CFDictionarySetValue( statistics, CFSTR( "Device Utilization %" ), kCFBooleanTrue );
	CHECK( !PT_GPU_ReadAppleUtilization( statistics, percent ) );
	const double values[] = { 0.0, 42.5, 100.0, -1.0, 100.1,
		std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN() };
	for ( unsigned int i = 0; i < sizeof( values ) / sizeof( values[0] ); i++ ) {
		CFNumberRef number = CFNumberCreate( kCFAllocatorDefault, kCFNumberDoubleType, &values[i] );
		CFDictionarySetValue( statistics, CFSTR( "Device Utilization %" ), number );
		CFRelease( number );
		const bool valid = PT_GPU_ReadAppleUtilization( statistics, percent );
		CHECK( valid == ( i < 3 ) );
		if ( valid ) CHECK( Near( percent, values[i] ) );
	}
	CFRelease( statistics );
}

static void TestAppleCpuTicks() {
	const unsigned int previous[4] = { 100, 100, 700, 100 };
	const unsigned int current[4] = { 250, 200, 800, 150 };
	double percent = -1.0;
	CHECK( PT_CPU_AppleUtilization( current, previous, percent ) && Near( percent, 75.0 ) );
	CHECK( !PT_CPU_AppleUtilization( current, current, percent ) );
	const unsigned int zero[4] = {};
	const unsigned int idle[4] = { 0, 0, 100, 0 }, busy[4] = { 0, 0, 0, 100 };
	CHECK( PT_CPU_AppleUtilization( idle, zero, percent ) && Near( percent, 0.0 ) );
	CHECK( PT_CPU_AppleUtilization( busy, zero, percent ) && Near( percent, 100.0 ) );
	const unsigned int beforeWrap[4] = { 0xfffffff0u, 10, 0xfffffff0u, 0 };
	const unsigned int afterWrap[4] = { 16, 10, 16, 0 };
	CHECK( PT_CPU_AppleUtilization( afterWrap, beforeWrap, percent ) && Near( percent, 50.0 ) );
	const unsigned int large[4] = { 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u };
	CHECK( PT_CPU_AppleUtilization( large, zero, percent ) && Near( percent, 75.0 ) );
}

static void TestAppleMemoryStatistics() {
	CFMutableDictionaryRef statistics = CFDictionaryCreateMutable( kCFAllocatorDefault, 0,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks );
	CHECK( !PT_GPU_AppleStatisticKey( PT_GPU_MEMORY_USED_BYTES )[0] );
	double bytes = -1.0;
	CHECK( !PT_GPU_ReadAppleStatistic( statistics, PT_GPU_MEMORY_USED_BYTES, bytes ) );
	const double values[] = { 0.0, 732725248.0, 2967814144.0, 9007199254740991.0,
		-1.0, 0.5, 9007199254740992.0, std::numeric_limits<double>::infinity(),
		std::numeric_limits<double>::quiet_NaN() };
	for ( int i = PT_GPU_SYSTEM_MEMORY_ALLOCATED_BYTES; i < PT_GPU_SENSOR_COUNT; i++ ) {
		const ptGpuSensor_t sensor = (ptGpuSensor_t)i;
		CFStringRef key = CFStringCreateWithCString( kCFAllocatorDefault,
			PT_GPU_AppleStatisticKey( sensor ), kCFStringEncodingUTF8 );
		CHECK( !PT_GPU_ReadAppleStatistic( NULL, sensor, bytes ) );
		CHECK( !PT_GPU_ReadAppleStatistic( CFSTR( "not a dictionary" ), sensor, bytes ) );
		CHECK( !PT_GPU_ReadAppleStatistic( statistics, sensor, bytes ) );
		CFDictionarySetValue( statistics, key, CFSTR( "2967814144" ) );
		CHECK( !PT_GPU_ReadAppleStatistic( statistics, sensor, bytes ) );
		CFDictionarySetValue( statistics, key, kCFBooleanTrue );
		CHECK( !PT_GPU_ReadAppleStatistic( statistics, sensor, bytes ) );
		for ( unsigned int j = 0; j < sizeof( values ) / sizeof( values[0] ); j++ ) {
			CFNumberRef number = CFNumberCreate( kCFAllocatorDefault, kCFNumberDoubleType, &values[j] );
			CFDictionarySetValue( statistics, key, number );
			CFRelease( number );
			bytes = -1.0;
			const bool valid = PT_GPU_ReadAppleStatistic( statistics, sensor, bytes );
			CHECK( valid == ( j < 4 ) );
			CHECK( valid ? bytes == values[j] : bytes == -1.0 );
		}
		const long long large = 2967814144LL;
		CFNumberRef number = CFNumberCreate( kCFAllocatorDefault, kCFNumberLongLongType, &large );
		CFDictionarySetValue( statistics, key, number );
		CFRelease( number );
		CHECK( PT_GPU_ReadAppleStatistic( statistics, sensor, bytes ) && bytes == (double)large );
		CFRelease( key );
	}
	// Memory accounting must work even when utilization is absent.
	CHECK( !PT_GPU_ReadAppleUtilization( statistics, bytes ) );
	CFRelease( statistics );
}

static void TestMacOSRuntime() {
	idStr failure;
	idGpuTelemetry *cpu = PT_CPU_OpenTelemetry( failure );
	CHECK( cpu != NULL && failure.IsEmpty() );
	if ( cpu ) {
		CHECK( PT_GPU_OfferedSensors( *cpu ) == "cpu_utilization" );
		CHECK( cpu->Unavailable().Find( "cpu_temperature:" ) >= 0 );
		CHECK( cpu->Unavailable().Find( "cpu_power:" ) >= 0 );
		ptGpuTelemetrySample_t sample;
		sample.Clear();
		cpu->Sample( sample );
		CHECK( !sample.valid[PT_CPU_UTILIZATION_PCT] && sample.errors.IsEmpty() );
		// Mach may return a cached tick snapshot over a short idle interval.
		for ( int i = 0; i < 20 && !sample.valid[PT_CPU_UTILIZATION_PCT]; i++ ) {
			usleep( 100000 );
			sample.Clear();
			cpu->Sample( sample );
			if ( !sample.errors.IsEmpty() ) break;
		}
		CHECK( sample.valid[PT_CPU_UTILIZATION_PCT] && sample.errors.IsEmpty() );
		CHECK( sample.value[PT_CPU_UTILIZATION_PCT] >= 0 && sample.value[PT_CPU_UTILIZATION_PCT] <= 100 );
		std::printf( "macos_cpu: %.3f%%\n", sample.value[PT_CPU_UTILIZATION_PCT] );
		delete cpu;
	}
	ptGpuTelemetryTarget_t target;
	target.vendorId = 0x106b;
	idGpuTelemetry *gpu = PT_GPU_OpenTelemetry( target, failure );
	if ( gpu ) {
		CHECK( failure.IsEmpty() );
		CHECK( !PT_GPU_OfferedSensors( *gpu ).IsEmpty() );
		for ( int i = 0; i < PT_CPU_TEMPERATURE_C; i++ ) {
			if ( i != PT_GPU_UTILIZATION_PCT ) CHECK( gpu->Unavailable().Find( ptGpuSensorNames[i] ) >= 0 );
		}
		ptGpuTelemetrySample_t sample;
		sample.Clear();
		gpu->Sample( sample );
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			const ptGpuSensor_t sensor = (ptGpuSensor_t)i;
			if ( !gpu->Offers( sensor ) ) { CHECK( !sample.valid[i] ); continue; }
			CHECK( sample.valid[i] || !sample.errors.IsEmpty() );
			CHECK( gpu->Provenance( sensor )[0] );
			if ( sample.valid[i] ) {
				CHECK( sample.value[i] >= 0 );
				std::printf( "apple_iokit %s: %.0f\n", ptGpuSensorColumns[i], sample.value[i] );
				if ( i >= PT_GPU_SYSTEM_MEMORY_ALLOCATED_BYTES ) {
					CHECK( std::floor( sample.value[i] ) == sample.value[i] );
					CHECK( std::string( gpu->Provenance( sensor ) ).find( "not process usage, resident memory or dedicated VRAM" ) != std::string::npos );
				}
			}
		}
		CHECK( !sample.valid[PT_GPU_MEMORY_USED_BYTES] );
		delete gpu;
	} else {
		CHECK( !failure.IsEmpty() );
		std::printf( "apple_iokit unavailable: %s\n", failure.c_str() );
	}
	target.name = "Apple DefinitelyNotThisGPU";
	gpu = PT_GPU_OpenTelemetry( target, failure );
	CHECK( gpu == NULL && failure.Find( "no matching" ) >= 0 );
	delete gpu;
	target.name = "NVIDIA GeForce RTX 4090";
	target.vendorId = 0x10de;
	gpu = PT_GPU_OpenTelemetry( target, failure );
	CHECK( gpu == NULL && failure.Find( "only Apple" ) >= 0 );
	delete gpu;
	target.name = "Apple";
	target.vendorId = 0x106b;
	target.pciBusId = "0000:01:00.0";
	gpu = PT_GPU_OpenTelemetry( target, failure );
	CHECK( gpu == NULL && !failure.IsEmpty() );
	delete gpu;
}
#endif

#ifndef _WIN32

static std::string root;

/*
========================
MakeDirs
========================
*/
static void MakeDirs( const std::string &path ) {
	for ( size_t slash = root.size() + 1; slash != std::string::npos; slash = path.find( '/', slash + 1 ) ) {
		mkdir( path.substr( 0, slash ).c_str(), 0755 );
	}
	mkdir( path.c_str(), 0755 );
}

/*
========================
WriteFile
========================
*/
static void WriteFile( const std::string &path, const std::string &text ) {
	MakeDirs( path.substr( 0, path.rfind( '/' ) ) );
	FILE *file = std::fopen( path.c_str(), "w" );
	if ( !file ) { std::fprintf( stderr, "cannot write %s\n", path.c_str() ); std::exit( 1 ); }
	std::fputs( text.c_str(), file );
	std::fclose( file );
}

#ifdef __APPLE__
static void TestApplePowerFiles() {
	char cwd[4096];
	CHECK( getcwd( cwd, sizeof( cwd ) ) != NULL );
	const std::string path = std::string( cwd ) + "/" + root + "/power";
	ptGpuTelemetrySample_t sample;
	idStr failure;
	sample.Clear();
	CHECK( !PT_GPU_ReadApplePowerSnapshot( path.c_str(), sample, failure ) );
	CHECK( !PT_GPU_ReadApplePowerSnapshot( "relative", sample, failure ) );
	const std::string timestamp = std::to_string( (long long)std::time( NULL ) );
	WriteFile( path, ApplePowerFixture( "GPU Power: 5678 mW\nGPU HW active frequency: 987 MHz", "ok", timestamp.c_str() ) );
	CHECK( chmod( path.c_str(), 0600 ) == 0 );
	CHECK( PT_GPU_ReadApplePowerSnapshot( path.c_str(), sample, failure ) && failure.IsEmpty() );
	CHECK( sample.valid[PT_GPU_POWER_W] && Near( sample.value[PT_GPU_POWER_W], 5.678 ) );
	CHECK( chmod( path.c_str(), 0666 ) == 0 );
	CHECK( !PT_GPU_ReadApplePowerSnapshot( path.c_str(), sample, failure ) );
	CHECK( chmod( path.c_str(), 0600 ) == 0 );
	const std::string link = path + "-link", fifo = path + "-fifo";
	CHECK( symlink( path.c_str(), link.c_str() ) == 0 );
	CHECK( !PT_GPU_ReadApplePowerSnapshot( link.c_str(), sample, failure ) );
	CHECK( mkfifo( fifo.c_str(), 0600 ) == 0 );
	CHECK( !PT_GPU_ReadApplePowerSnapshot( fifo.c_str(), sample, failure ) );
	WriteFile( path, std::string( 65537, 'X' ) );
	CHECK( !PT_GPU_ReadApplePowerSnapshot( path.c_str(), sample, failure ) );
	WriteFile( path, "D3PT_POWERMETRICS_V1\n" );
	CHECK( !PT_GPU_ReadApplePowerSnapshot( path.c_str(), sample, failure ) );
	WriteFile( path, ApplePowerFixture( "GPU Power: 1 mW", "ok", "1" ) );
	CHECK( !PT_GPU_ReadApplePowerSnapshot( path.c_str(), sample, failure ) );
	WriteFile( path, ApplePowerFixture( "", "denied", timestamp.c_str() ) );
	idGpuTelemetry *gpu = NULL;
	ptGpuTelemetryTarget_t target;
	target.name = "Apple";
	target.vendorId = 0x106b;
	gpu = PT_GPU_OpenTelemetry( target, failure, path.c_str() );
	if ( gpu ) {
		CHECK( std::string( gpu->Source() ) == "apple_iokit+apple_powermetrics" );
		CHECK( gpu->Offers( PT_GPU_POWER_W ) && gpu->Offers( PT_GPU_CORE_CLOCK_MHZ ) );
		CHECK( !gpu->Offers( PT_GPU_TEMPERATURE_C ) );
		CHECK( std::string( gpu->Provenance( PT_GPU_POWER_W ) ).find( "estimated" ) != std::string::npos );
		sample.Clear();
		gpu->Sample( sample );
		CHECK( !sample.valid[PT_GPU_POWER_W] && !sample.valid[PT_GPU_CORE_CLOCK_MHZ] );
		CHECK( sample.errors.Find( "privilege denied" ) >= 0 );
		delete gpu;
	}
}
#endif

/*
========================
RemoveEntry
========================
*/
static int RemoveEntry( const char *path, const struct stat *, int, struct FTW * ) {
	return std::remove( path );
}

/*
========================
TestAmdgpu
========================
*/
static void TestAmdgpu() {
	const std::string device = root + "/bus/pci/devices/0000:03:00.0";
	WriteFile( device + "/uevent", "DRIVER=amdgpu\nPCI_CLASS=30000\nPCI_ID=1002:73BF\nPCI_SLOT_NAME=0000:03:00.0\n" );
	WriteFile( device + "/gpu_busy_percent", "42\n" );
	WriteFile( device + "/mem_info_vram_used", "1073741824\n" );
	WriteFile( device + "/pp_dpm_mclk", "0: 96Mhz \n1: 456Mhz \n2: 1000Mhz *\n" );
	const std::string hwmon = device + "/hwmon/hwmon3";
	WriteFile( hwmon + "/temp1_input", "65000\n" );
	WriteFile( hwmon + "/power1_average", "150000000\n" );
	WriteFile( hwmon + "/freq1_input", "2100000000\n" );
	WriteFile( hwmon + "/pwm1", "128\n" );
	WriteFile( hwmon + "/pwm1_max", "255\n" );
	WriteFile( hwmon + "/fan1_input", "1500\n" );

	ptGpuTelemetryTarget_t target;
	target.name = "AMD Radeon RX 6800";
	target.pciBusId = "00000000:03:00.0";	// NVML/OpenCL form with an 8 digit domain
	target.vendorId = 0x1002;
	idStr failure;
	idGpuTelemetry *telemetry = PT_GPU_OpenSysfsTelemetry( root.c_str(), target, failure, ( root + "/noproc" ).c_str() );
	CHECK( telemetry != NULL );
	if ( !telemetry ) { std::fprintf( stderr, "amdgpu: %s\n", failure.c_str() ); return; }
	CHECK( std::string( telemetry->Source() ) == "amdgpu_sysfs" );
	CHECK( !telemetry->Offers( PT_GPU_CLOCK_LIMIT_REASONS ) && !telemetry->Offers( PT_GPU_POWER_PCT ) );

	ptGpuTelemetrySample_t sample;
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.errors.IsEmpty() );
	CHECK( sample.valid[PT_GPU_TEMPERATURE_C] && Near( sample.value[PT_GPU_TEMPERATURE_C], 65.0 ) );
	CHECK( sample.valid[PT_GPU_POWER_W] && Near( sample.value[PT_GPU_POWER_W], 150.0 ) );
	CHECK( sample.valid[PT_GPU_CORE_CLOCK_MHZ] && Near( sample.value[PT_GPU_CORE_CLOCK_MHZ], 2100.0 ) );
	CHECK( sample.valid[PT_GPU_MEMORY_CLOCK_MHZ] && Near( sample.value[PT_GPU_MEMORY_CLOCK_MHZ], 1000.0 ) );
	CHECK( sample.valid[PT_GPU_UTILIZATION_PCT] && Near( sample.value[PT_GPU_UTILIZATION_PCT], 42.0 ) );
	CHECK( sample.valid[PT_GPU_MEMORY_USED_BYTES] && Near( sample.value[PT_GPU_MEMORY_USED_BYTES], 1073741824.0 ) );
	CHECK( sample.valid[PT_GPU_FAN_PCT] && Near( sample.value[PT_GPU_FAN_PCT], 128.0 * 100.0 / 255.0 ) );
	CHECK( sample.valid[PT_GPU_FAN_RPM] && Near( sample.value[PT_GPU_FAN_RPM], 1500.0 ) );
	CHECK( !sample.valid[PT_GPU_CLOCK_LIMIT_REASONS] );

	// an offered sensor that stops being readable is reported, the rest still sample
	std::remove( ( device + "/gpu_busy_percent" ).c_str() );
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( !sample.valid[PT_GPU_UTILIZATION_PCT] );
	CHECK( sample.errors == "utilization:unreadable" );
	CHECK( sample.valid[PT_GPU_TEMPERATURE_C] );
	CHECK( PT_GPU_OfferedSensors( *telemetry ) == "temperature,power,core_clock,memory_clock,utilization,memory,fan,fan_rpm" );
	delete telemetry;
}

/*
========================
TestI915ByVendor
========================
*/
static void TestI915ByVendor() {
	// no PCI address: the only GPU of the target vendor under /sys/class/drm is used
	const std::string intel = root + "/class/drm/card0/device";
	WriteFile( intel + "/uevent", "DRIVER=i915\nPCI_ID=8086:7D55\nPCI_SLOT_NAME=0000:00:02.0\n" );
	WriteFile( intel + "/drm/card0/gt_act_freq_mhz", "1250\n" );
	WriteFile( intel + "/hwmon/hwmon5/energy1_input", "1000000\n" );
	const std::string amd = root + "/class/drm/card1/device";
	WriteFile( amd + "/uevent", "DRIVER=amdgpu\nPCI_ID=1002:73BF\nPCI_SLOT_NAME=0000:03:00.0\n" );
	WriteFile( amd + "/gpu_busy_percent", "7\n" );
	WriteFile( root + "/class/drm/card0-eDP-1/status", "connected\n" );	// connectors are not cards

	ptGpuTelemetryTarget_t target;
	target.name = "Intel(R) Graphics [0x7d55]";
	target.vendorId = 0x8086;
	idStr failure;
	idGpuTelemetry *telemetry = PT_GPU_OpenSysfsTelemetry( root.c_str(), target, failure, ( root + "/noproc" ).c_str() );
	CHECK( telemetry != NULL );
	if ( !telemetry ) { std::fprintf( stderr, "i915: %s\n", failure.c_str() ); return; }
	CHECK( std::string( telemetry->Source() ) == "i915_sysfs" );
	CHECK( telemetry->Offers( PT_GPU_POWER_W ) && telemetry->Offers( PT_GPU_CORE_CLOCK_MHZ ) );
	CHECK( !telemetry->Offers( PT_GPU_UTILIZATION_PCT ) && !telemetry->Offers( PT_GPU_TEMPERATURE_C ) );
	CHECK( !telemetry->Offers( PT_CPU_TEMPERATURE_C ) );
	// blank sensors are explained
	CHECK( telemetry->Unavailable().Find( "temperature:" ) >= 0 );
	CHECK( telemetry->Unavailable().Find( "utilization:no DRM client" ) >= 0 );

	// power comes from the energy counter, so the first sample has no rate and no error
	ptGpuTelemetrySample_t sample;
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.errors.IsEmpty() );
	CHECK( !sample.valid[PT_GPU_POWER_W] );
	CHECK( sample.valid[PT_GPU_CORE_CLOCK_MHZ] && Near( sample.value[PT_GPU_CORE_CLOCK_MHZ], 1250.0 ) );
	usleep( 100000 );
	WriteFile( intel + "/hwmon/hwmon5/energy1_input", "2000000\n" );	// +1 J
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.errors.IsEmpty() );
	CHECK( sample.valid[PT_GPU_POWER_W] && sample.value[PT_GPU_POWER_W] > 1.0 && sample.value[PT_GPU_POWER_W] < 10.5 );
	// counter wrap: no rate, no error
	WriteFile( intel + "/hwmon/hwmon5/energy1_input", "5\n" );
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( !sample.valid[PT_GPU_POWER_W] && sample.errors.IsEmpty() );
	delete telemetry;

	// without a vendor the two GPUs are ambiguous
	target.vendorId = 0;
	telemetry = PT_GPU_OpenSysfsTelemetry( root.c_str(), target, failure, ( root + "/noproc" ).c_str() );
	CHECK( telemetry == NULL );
	CHECK( failure.Find( "several GPUs" ) >= 0 );
	delete telemetry;
}

/*
========================
TestUnsupportedDriver
========================
*/
static void TestUnsupportedDriver() {
	WriteFile( root + "/bus/pci/devices/0000:01:00.0/uevent", "DRIVER=nvidia\nPCI_ID=10DE:1EB1\n" );
	ptGpuTelemetryTarget_t target;
	target.pciBusId = "0000:01:00.0";
	target.vendorId = 0x10de;
	idStr failure;
	idGpuTelemetry *telemetry = PT_GPU_OpenSysfsTelemetry( root.c_str(), target, failure, ( root + "/noproc" ).c_str() );
	CHECK( telemetry == NULL );
	CHECK( failure.Find( "nvidia" ) >= 0 );
	delete telemetry;
}

/*
========================
TestI915Fdinfo
========================
*/
static void TestI915Fdinfo() {
	const std::string device = root + "/bus/pci/devices/0000:00:02.0";
	WriteFile( device + "/uevent", "DRIVER=i915\nPCI_ID=8086:A7A0\nPCI_SLOT_NAME=0000:00:02.0\n" );
	WriteFile( device + "/drm/card1/gt_act_freq_mhz", "1300\n" );
	const std::string fdinfo = root + "/proc/self/fdinfo";
	const std::string client =
		"pos:\t0\nflags:\t02100002\ndrm-driver:\ti915\ndrm-client-id:\t7\ndrm-pdev:\t0000:00:02.0\n"
		"drm-engine-render:\t%llu ns\ndrm-engine-compute:\t%llu ns\ndrm-engine-capacity-video:\t2\n"
		"drm-total-system0:\t300 MiB\ndrm-resident-system0:\t%llu KiB\ndrm-resident-stolen-local0:\t0\n";
	char text[512];
	idStr::snPrintf( text, sizeof( text ), client.c_str(), 1000000000ULL, 5000000000ULL, 1024ULL );
	WriteFile( fdinfo + "/3", "pos:\t0\nflags:\t02\n" );		// not a DRM fd
	WriteFile( fdinfo + "/5", text );
	WriteFile( fdinfo + "/6", text );		// same client through a dup'ed fd: counted once
	WriteFile( fdinfo + "/9", "drm-driver:\ti915\ndrm-client-id:\t8\ndrm-pdev:\t0000:03:00.0\ndrm-engine-render:\t9 ns\n" );	// other GPU

	ptGpuTelemetryTarget_t target;
	target.pciBusId = "0000:00:02.0";
	target.vendorId = 0x8086;
	idStr failure;
	idGpuTelemetry *telemetry = PT_GPU_OpenSysfsTelemetry( root.c_str(), target, failure, ( root + "/proc/self" ).c_str() );
	CHECK( telemetry != NULL );
	if ( !telemetry ) { std::fprintf( stderr, "i915 fdinfo: %s\n", failure.c_str() ); return; }
	CHECK( std::string( telemetry->Source() ) == "i915_sysfs+fdinfo" );
	CHECK( telemetry->Offers( PT_GPU_UTILIZATION_PCT ) && telemetry->Offers( PT_GPU_MEMORY_USED_BYTES ) );

	usleep( 200000 );
	// compute engine +0.1 s busy in ~0.2 s wall: ~50% (sleep may run long, so a range)
	idStr::snPrintf( text, sizeof( text ), client.c_str(), 1000000000ULL, 5100000000ULL, 2048ULL );
	WriteFile( fdinfo + "/5", text );
	WriteFile( fdinfo + "/6", text );
	ptGpuTelemetrySample_t sample;
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.errors.IsEmpty() );
	CHECK( sample.valid[PT_GPU_UTILIZATION_PCT] && sample.value[PT_GPU_UTILIZATION_PCT] > 10.0 && sample.value[PT_GPU_UTILIZATION_PCT] <= 50.5 );
	CHECK( sample.valid[PT_GPU_MEMORY_USED_BYTES] && Near( sample.value[PT_GPU_MEMORY_USED_BYTES], 2048.0 * 1024.0 ) );

	// the client went away: reported, not zero-filled
	std::remove( ( fdinfo + "/5" ).c_str() );
	std::remove( ( fdinfo + "/6" ).c_str() );
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( !sample.valid[PT_GPU_UTILIZATION_PCT] && !sample.valid[PT_GPU_MEMORY_USED_BYTES] );
	CHECK( sample.errors == "utilization:no_drm_client;memory:no_drm_client" );
	delete telemetry;
}

/*
========================
TestXeFdinfoCycles
========================
*/
static void TestXeFdinfoCycles() {
	const std::string device = root + "/bus/pci/devices/0000:04:00.0";
	WriteFile( device + "/uevent", "DRIVER=xe\nPCI_ID=8086:E20B\nPCI_SLOT_NAME=0000:04:00.0\n" );
	WriteFile( device + "/tile0/gt0/freq0/act_freq", "2400\n" );
	const std::string fdinfo = root + "/proc/xe/fdinfo";
	const char *format = "drm-driver:\txe\ndrm-client-id:\t3\ndrm-pdev:\t0000:04:00.0\n"
		"drm-cycles-rcs:\t%llu\ndrm-total-cycles-rcs:\t%llu\ndrm-cycles-ccs:\t%llu\ndrm-total-cycles-ccs:\t%llu\n"
		"drm-resident-gtt:\t100 MiB\ndrm-resident-vram0:\t3 GiB\n";
	char text[512];
	idStr::snPrintf( text, sizeof( text ), format, 100ULL, 1000ULL, 0ULL, 1000ULL );
	WriteFile( fdinfo + "/4", text );

	ptGpuTelemetryTarget_t target;
	target.pciBusId = "0000:04:00.0";
	idStr failure;
	idGpuTelemetry *telemetry = PT_GPU_OpenSysfsTelemetry( root.c_str(), target, failure, ( root + "/proc/xe" ).c_str() );
	CHECK( telemetry != NULL );
	if ( !telemetry ) { std::fprintf( stderr, "xe fdinfo: %s\n", failure.c_str() ); return; }
	// ccs busy 750 of 1000 cycles, rcs 100 of 1000: busiest engine wins
	idStr::snPrintf( text, sizeof( text ), format, 200ULL, 2000ULL, 750ULL, 2000ULL );
	WriteFile( fdinfo + "/4", text );
	ptGpuTelemetrySample_t sample;
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.errors.IsEmpty() );
	CHECK( sample.valid[PT_GPU_UTILIZATION_PCT] && Near( sample.value[PT_GPU_UTILIZATION_PCT], 75.0 ) );
	// local memory is reported when the device has it
	CHECK( sample.valid[PT_GPU_MEMORY_USED_BYTES] && Near( sample.value[PT_GPU_MEMORY_USED_BYTES], 3.0 * 1024 * 1024 * 1024 ) );
	delete telemetry;
}

/*
========================
TestLinuxCpu
========================
*/
static void TestLinuxCpu() {
	const std::string sys = root + "/cpusys", proc = root + "/cpuproc";
	WriteFile( proc + "/stat", "cpu  100 0 100 700 100 0 0 0 0 0\ncpu0 50 0 50 350 50 0 0 0 0 0\nintr 1\n" );
	// a GPU hwmon first in the list must not be mistaken for the CPU
	WriteFile( sys + "/class/hwmon/hwmon0/name", "amdgpu\n" );
	WriteFile( sys + "/class/hwmon/hwmon0/temp1_input", "70000\n" );
	WriteFile( sys + "/class/hwmon/hwmon1/name", "k10temp\n" );
	WriteFile( sys + "/class/hwmon/hwmon1/temp1_input", "61000\n" );
	WriteFile( sys + "/class/hwmon/hwmon1/temp1_label", "Tctl\n" );
	WriteFile( sys + "/class/hwmon/hwmon1/temp3_input", "55500\n" );
	WriteFile( sys + "/class/hwmon/hwmon1/temp3_label", "Tccd1\n" );
	const std::string rapl = sys + "/class/powercap/intel-rapl:0";
	WriteFile( rapl + "/name", "package-0\n" );
	WriteFile( rapl + "/energy_uj", "262143000000\n" );
	WriteFile( rapl + "/max_energy_range_uj", "262143328850\n" );
	WriteFile( sys + "/class/powercap/intel-rapl-mmio:0/name", "package-0\n" );	// limits only, no energy
	WriteFile( sys + "/class/powercap/intel-rapl:0:0/name", "core\n" );		// subdomain, not summed
	WriteFile( sys + "/class/powercap/intel-rapl:0:0/energy_uj", "5\n" );

	idStr failure;
	idGpuTelemetry *telemetry = PT_CPU_OpenLinuxTelemetry( sys.c_str(), proc.c_str(), failure );
	CHECK( telemetry != NULL );
	if ( !telemetry ) { std::fprintf( stderr, "linux cpu: %s\n", failure.c_str() ); return; }
	CHECK( std::string( telemetry->Source() ) == "linux_cpu" );
	CHECK( PT_GPU_OfferedSensors( *telemetry ) == "cpu_temperature,cpu_utilization,cpu_power" );
	CHECK( telemetry->Unavailable().IsEmpty() );

	// rates need a previous reading: only the temperature in the first sample
	ptGpuTelemetrySample_t sample;
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.errors.IsEmpty() );
	CHECK( sample.valid[PT_CPU_TEMPERATURE_C] && Near( sample.value[PT_CPU_TEMPERATURE_C], 61.0 ) );
	CHECK( !sample.valid[PT_CPU_UTILIZATION_PCT] && !sample.valid[PT_CPU_POWER_W] );

	usleep( 100000 );
	// +300 busy (user+system+irq+softirq) +100 idle +0 iowait -> 75%
	WriteFile( proc + "/stat", "cpu  250 0 200 800 100 25 25 0 0 0\n" );
	// counter wrapped: 328850 uJ to the range end plus 1671150 -> 2 J
	WriteFile( rapl + "/energy_uj", "1671150\n" );
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.errors.IsEmpty() );
	CHECK( sample.valid[PT_CPU_UTILIZATION_PCT] && Near( sample.value[PT_CPU_UTILIZATION_PCT], 75.0 ) );
	CHECK( sample.valid[PT_CPU_POWER_W] && sample.value[PT_CPU_POWER_W] > 2.0 && sample.value[PT_CPU_POWER_W] < 20.5 );
	CHECK( !sample.valid[PT_GPU_TEMPERATURE_C] );
	delete telemetry;

	// coretemp package sensor, RAPL present but root-only, no /proc/stat
	const std::string intel = root + "/cpusys2";
	WriteFile( intel + "/class/hwmon/hwmon2/name", "coretemp\n" );
	WriteFile( intel + "/class/hwmon/hwmon2/temp2_input", "48000\n" );
	WriteFile( intel + "/class/hwmon/hwmon2/temp2_label", "Core 0\n" );
	WriteFile( intel + "/class/hwmon/hwmon2/temp1_input", "52000\n" );
	WriteFile( intel + "/class/hwmon/hwmon2/temp1_label", "Package id 0\n" );
	WriteFile( intel + "/class/powercap/intel-rapl:0/name", "package-0\n" );
	WriteFile( intel + "/class/powercap/intel-rapl:0/energy_uj", "1\n" );
	const bool root_user = geteuid() == 0;
	chmod( ( intel + "/class/powercap/intel-rapl:0/energy_uj" ).c_str(), 0 );
	telemetry = PT_CPU_OpenLinuxTelemetry( intel.c_str(), ( root + "/missing" ).c_str(), failure );
	CHECK( telemetry != NULL );
	if ( !telemetry ) return;
	CHECK( telemetry->Offers( PT_CPU_TEMPERATURE_C ) && !telemetry->Offers( PT_CPU_UTILIZATION_PCT ) );
	if ( !root_user ) {
		CHECK( !telemetry->Offers( PT_CPU_POWER_W ) );
		CHECK( telemetry->Unavailable().Find( "cpu_power:" ) >= 0 );
		CHECK( telemetry->Unavailable().Find( "readable by root only" ) >= 0 );
	}
	sample.Clear();
	telemetry->Sample( sample );
	CHECK( sample.valid[PT_CPU_TEMPERATURE_C] && Near( sample.value[PT_CPU_TEMPERATURE_C], 52.0 ) );
	delete telemetry;
	chmod( ( intel + "/class/powercap/intel-rapl:0/energy_uj" ).c_str(), 0644 );

	// nothing readable at all
	telemetry = PT_CPU_OpenLinuxTelemetry( ( root + "/nothing" ).c_str(), ( root + "/nothing" ).c_str(), failure );
	CHECK( telemetry == NULL );
	CHECK( failure.Find( "no readable CPU sensors" ) >= 0 );
	delete telemetry;
}

#endif // !_WIN32

/*
========================
main
========================
*/
int main() {
	TestParsing();
	TestLiveHistory();
#ifdef __APPLE__
	TestAppleStatistics();
	TestAppleMemoryStatistics();
	TestAppleCpuTicks();
	TestApplePowerParsing();
	TestMacOSRuntime();
	TestLiveWorker();
#endif
#ifndef _WIN32
	char directory[96];
	idStr::snPrintf( directory, sizeof( directory ), "./pt_gpu_telemetry_test-%ld", (long)getpid() );
	if ( mkdir( directory, 0700 ) != 0 ) { std::perror( "mkdir" ); return 1; }
	root = directory;
#ifdef __APPLE__
	TestApplePowerFiles();
#endif
	TestAmdgpu();
	TestI915ByVendor();
	TestUnsupportedDriver();
	TestI915Fdinfo();
	TestXeFdinfoCycles();
	TestLinuxCpu();
	nftw( directory, RemoveEntry, 16, FTW_DEPTH | FTW_PHYS );
#endif
	if ( failures ) {
		std::fprintf( stderr, "%d check(s) failed\n", failures );
		return 1;
	}
	std::printf( "pt_gpu_telemetry_test passed\n" );
	return 0;
}
