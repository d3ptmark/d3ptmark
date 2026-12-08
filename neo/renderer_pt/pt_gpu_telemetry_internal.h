#ifndef __PT_GPU_TELEMETRY_INTERNAL_H__
#define __PT_GPU_TELEMETRY_INTERNAL_H__

#include "renderer_pt/pt_gpu_telemetry.h"
#include "idlib/containers/List.h"
#include "idlib/containers/StrList.h"
#include "idlib/Lib.h"

namespace ptTelemetry {

static const unsigned int PT_PCI_VENDOR_NVIDIA = 0x10de;
static const unsigned int PT_PCI_VENDOR_AMD	   = 0x1002;
static const unsigned int PT_PCI_VENDOR_INTEL  = 0x8086;
static const unsigned int PT_PCI_VENDOR_APPLE  = 0x106b;

double Seconds();
idStr  Lower( const idStr &text );
bool   Contains( const idStr &text, const char *what );
bool   StartsWith( const idStr &text, const char *prefix );
bool   EndsWith( const idStr &text, const char *suffix );
idStr  From( const idStr &text, int start );
idStr  Trim( const idStr &text );
void   SplitLines( const idStr &text, idStrList &lines );
bool   SameDeviceName( const char *a, const char *b );
idStr  Code( long long code );

idGpuTelemetry *OpenNVML( const ptGpuTelemetryTarget_t &target, idStr &failure );
idGpuTelemetry *OpenWindowsGpu( const ptGpuTelemetryTarget_t &target, idStr &failure );
idGpuTelemetry *OpenWindowsCpu( idStr &failure );
idGpuTelemetry *OpenAppleGpu( const ptGpuTelemetryTarget_t &target, idStr &failure, const char *snapshot );
idGpuTelemetry *OpenAppleCpu( idStr &failure );

}

#endif
