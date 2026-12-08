#ifndef __PT_UI_CONTROLS_H__
#define __PT_UI_CONTROLS_H__

#include <stdlib.h>

#include "idlib/Str.h"
#include "framework/CVarSystem.h"
#include "renderer_pt/pt_quality_preset.h"
#include "renderer_pt/pt_types.h"

enum ptUIGroup_t {
	PT_UI_SAMPLING,
	PT_UI_DENOISE,
	PT_UI_LIGHTING,
	PT_UI_CAMERA,
	PT_UI_EFFECTS,
	PT_UI_HARDWARE,
	PT_UI_DEBUG,
	PT_UI_CAPTURE,
	PT_UI_OTHER,
	PT_UI_GROUP_COUNT
};

static const char *const ptUIGroups[] = {
	"Sampling", "Denoise", "Lighting", "Camera", "Effects", "Hardware", "Debug", "Capture", "Other"
};

struct ptUILabel_t {
	const char *name;
	const char *label;
	ptUIGroup_t group;
	bool		advanced;
};

static const ptUILabel_t ptUILabels[] = {
	{ "r_ptDraw", "Path tracer", PT_UI_SAMPLING, false },
	{ "r_ptBackend", "Compute backend", PT_UI_HARDWARE, true },
	{ "r_ptMode", "Render mode", PT_UI_SAMPLING, false },
	{ "r_ptDebug", "Print GPU timings", PT_UI_DEBUG, true },
	{ "r_ptPreset", "Quality preset", PT_UI_SAMPLING, false },
	{ "r_ptRenderScale", "Render scale", PT_UI_SAMPLING, false },
	{ "r_ptSamplesPerPixel", "Samples per frame", PT_UI_SAMPLING, false },
	{ "r_ptMaxDepth", "Max bounces", PT_UI_SAMPLING, false },
	{ "r_ptMaxLightSamples", "Light samples", PT_UI_SAMPLING, false },
	{ "r_ptIndirectProb", "One-bounce GI chance", PT_UI_SAMPLING, true },
	{ "r_ptRussianRoulette", "Russian roulette", PT_UI_SAMPLING, true },
	{ "r_ptRRMinBounces", "Roulette start bounce", PT_UI_SAMPLING, true },
	{ "r_ptRRSurvivalMin", "Min survival chance", PT_UI_SAMPLING, true },
	{ "r_ptEarlyTermThreshold", "Early roulette threshold", PT_UI_SAMPLING, true },
	{ "r_ptFireflyClamp", "Firefly clamp", PT_UI_SAMPLING, true },
	{ "r_ptThroughputClamp", "Throughput roulette threshold", PT_UI_SAMPLING, true },
	{ "r_ptAccumulation", "Static accumulation", PT_UI_DENOISE, true },
	{ "r_ptResetOnSceneChange", "History reset", PT_UI_DENOISE, true },
	{ "r_ptRayOffset", "Ray offset", PT_UI_SAMPLING, true },
	{ "r_ptEmissionBoost", "Emission boost", PT_UI_LIGHTING, false },
	{ "r_ptSpecularBoost", "Specular boost", PT_UI_LIGHTING, true },
	{ "r_ptSoftShadowScale", "Shadow softness", PT_UI_LIGHTING, false },
	{ "r_ptDenoise", "SVGF denoising", PT_UI_DENOISE, false },
	{ "r_ptDenoiseTAA", "Temporal AA", PT_UI_DENOISE, false },
	{ "r_ptDenoiseMotion", "Surface motion history", PT_UI_DENOISE, false },
	{ "r_ptDenoiseStrength", "Denoise smoothing", PT_UI_DENOISE, false },
	{ "r_ptDenoiseDebug", "Denoise view", PT_UI_DEBUG, true },
	{ "r_ptDenoiseDebugSignal", "Diagnostic signal", PT_UI_DEBUG, true },
	{ "r_ptExposure", "Exposure", PT_UI_CAMERA, false },
	{ "r_ptGamma", "Output gamma", PT_UI_CAMERA, true },
	{ "r_ptToneMapMode", "Tone mapping", PT_UI_CAMERA, false },
	{ "r_ptBloomEnabled", "Bloom", PT_UI_EFFECTS, false },
	{ "r_ptBloom", "Bloom strength", PT_UI_EFFECTS, false },
	{ "r_ptBloomThreshold", "Highlight threshold", PT_UI_EFFECTS, true },
	{ "r_ptBloomRadius", "Bloom / flare radius", PT_UI_EFFECTS, true },
	{ "r_ptLensFlareEnabled", "Lens flare", PT_UI_EFFECTS, false },
	{ "r_ptLensFlare", "Lens flare strength", PT_UI_EFFECTS, false },
	{ "r_ptSkyEnabled", "Sky", PT_UI_EFFECTS, false },
	{ "r_ptSkyIntensity", "Sky intensity", PT_UI_EFFECTS, false },
	{ "r_ptSkyColorZenithR", "Sky zenith red", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorZenithG", "Sky zenith green", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorZenithB", "Sky zenith blue", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorHorizonR", "Sky horizon red", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorHorizonG", "Sky horizon green", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorHorizonB", "Sky horizon blue", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorGroundR", "Sky ground red", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorGroundG", "Sky ground green", PT_UI_EFFECTS, true },
	{ "r_ptSkyColorGroundB", "Sky ground blue", PT_UI_EFFECTS, true },
	{ "r_ptVolumetricEnabled", "Legacy volume", PT_UI_EFFECTS, false },
	{ "r_ptVolumetric", "Volume strength", PT_UI_EFFECTS, false },
	{ "r_ptVolumetricDensity", "Volume density", PT_UI_EFFECTS, false },
	{ "r_ptVolumetricSteps", "Volume steps", PT_UI_EFFECTS, true },
	{ "r_ptVolumetricAnisotropy", "Volume anisotropy", PT_UI_EFFECTS, true },
	{ "r_ptVolFalloff", "Volume falloff", PT_UI_EFFECTS, true },
	{ "r_ptVolMaxDist", "Volume distance", PT_UI_EFFECTS, true },
	{ "r_ptPhysicalMetersPerUnit", "Meters per unit", PT_UI_LIGHTING, true },
	{ "r_ptPhysicalLightLumens", "Light lumens", PT_UI_LIGHTING, true },
	{ "r_ptPhysicalSunLux", "Sun lux", PT_UI_LIGHTING, true },
	{ "r_ptPhysicalEmissionNits", "Emission nits", PT_UI_LIGHTING, true },
	{ "r_ptPhysicalIor", "Dielectric IOR", PT_UI_LIGHTING, true },
	{ "r_ptPhysicalRoughnessScale", "Roughness scale", PT_UI_LIGHTING, true },
	{ "r_ptPhysicalISO", "ISO", PT_UI_CAMERA, false },
	{ "r_ptPhysicalShutter", "Shutter seconds", PT_UI_CAMERA, false },
	{ "r_ptPhysicalFNumber", "F-number", PT_UI_CAMERA, false },
	{ "r_ptPhysicalExposureCompensation", "Exposure stops", PT_UI_CAMERA, false },
	{ "r_ptPhysicalFocalLength", "Focal length (mm)", PT_UI_CAMERA, false },
	{ "r_ptPhysicalSensorWidth", "Sensor width (mm)", PT_UI_CAMERA, true },
	{ "r_ptPhysicalFocusDistance", "Focus distance (m)", PT_UI_CAMERA, false },
	{ "r_ptPhysicalDOF", "Depth of field", PT_UI_CAMERA, false },
	{ "r_ptPhysicalFogEnabled", "Physical fog", PT_UI_EFFECTS, false },
	{ "r_ptPhysicalFogDensity", "Fog density", PT_UI_EFFECTS, false },
	{ "r_ptPhysicalFogAlbedo", "Fog albedo", PT_UI_EFFECTS, true },
	{ "r_ptPhysicalFogAnisotropy", "Fog anisotropy", PT_UI_EFFECTS, true },
	{ "r_ptPhysicalFogRadius", "Fog radius (m)", PT_UI_EFFECTS, true },
	{ "r_ptPhysicalFogSteps", "Fog steps", PT_UI_EFFECTS, true },
	{ "r_ptPhysicalAutoMaterials", "Auto materials", PT_UI_LIGHTING, true },
	{ "r_ptOpenCLPlatform", "OpenCL platform", PT_UI_HARDWARE, true },
	{ "r_ptOpenCLDevice", "OpenCL device", PT_UI_HARDWARE, true },
	{ "r_ptOpenCLCache", "OpenCL cache", PT_UI_HARDWARE, true },
	{ "r_ptCaptureReport", "Capture reports", PT_UI_CAPTURE, false },
	{ "r_ptCaptureTelemetry", "Capture sensors", PT_UI_CAPTURE, false },
	{ "r_ptApplePowerSnapshot", "Apple power snapshot", PT_UI_CAPTURE, true },
	{ "r_windowHighDPI", "High-DPI window", PT_UI_HARDWARE, true }
};

struct ptUIChoice_t {
	const char *name;
	int			value;
	const char *label;
};

static const ptUIChoice_t ptUIChoices[] = {
	{ "r_ptMode", PT_MODE_PATHTRACE, "Path tracing" },
	{ "r_ptMode", PT_MODE_BVH_DEBUG, "BVH debug" },
	{ "r_ptMode", PT_MODE_TEX_COMBINED, "Textured" },
	{ "r_ptMode", PT_MODE_TEX_BASECOLOR, "Base color" },
	{ "r_ptMode", PT_MODE_TEX_ALBEDO, "Albedo texture" },
	{ "r_ptMode", PT_MODE_TEX_NORMAL, "Normal map" },
	{ "r_ptMode", PT_MODE_TEX_SPECULAR, "Specular map" },
	{ "r_ptMode", PT_MODE_WHITTED, "Whitted tracing" },
	{ "r_ptToneMapMode", PT_TONEMAP_REINHARD, "Reinhard" },
	{ "r_ptToneMapMode", PT_TONEMAP_ACES, "ACES" },
	{ "r_ptToneMapMode", PT_TONEMAP_UNCHARTED2, "Uncharted 2" },
	{ "r_ptResetOnSceneChange", 0, "None" },
	{ "r_ptResetOnSceneChange", 1, "Structure: raw only" },
	{ "r_ptResetOnSceneChange", 2, "Content: all history" },
	{ "r_ptDenoiseDebug", 0, "Beauty" },
	{ "r_ptDenoiseDebug", 1, "Coverage" },
	{ "r_ptDenoiseDebug", 2, "History" },
	{ "r_ptDenoiseDebug", 3, "Relative noise" },
	{ "r_ptDenoiseDebug", 4, "Rejection" },
	{ "r_ptDenoiseDebug", 5, "Diffuse" },
	{ "r_ptDenoiseDebug", 6, "Specular" },
	{ "r_ptDenoiseDebug", 7, "Volume" },
	{ "r_ptDenoiseDebugSignal", 0, "Diffuse" },
	{ "r_ptDenoiseDebugSignal", 1, "Specular" },
	{ "r_ptDenoiseDebugSignal", 2, "Volume" }
};

static inline const ptUILabel_t *PT_UIControl( const char *name ) {
	for ( const ptUILabel_t &entry : ptUILabels ) {
		if ( idStr::Icmp( name, entry.name ) == 0 ) {
			return &entry;
		}
	}
	return NULL;
}

static inline const char *PT_UIControlLabel( const char *name ) {
	const ptUILabel_t *entry = PT_UIControl( name );
	return entry ? entry->label : name;
}

static inline bool PT_UIIsPresetControlled( const char *name ) {
	for ( const ptQualityCVarBinding_t &binding : ptQualityCVarBindings ) {
		if ( idStr::Icmp( name, binding.name ) == 0 ) {
			return true;
		}
	}
	return false;
}

struct ptUIFilters_t {
	bool advanced, showInactive, changedOnly;

	ptUIFilters_t()
		: advanced( false ), showInactive( false ), changedOnly( false ) {}
};

static inline bool PT_UIVisible( const ptUIFilters_t &filters, const char *name, bool inactive, bool changed ) {
	const ptUILabel_t *entry = PT_UIControl( name );
	return ( filters.advanced || ( entry && !entry->advanced ) )
		&& ( filters.showInactive || !inactive ) && ( !filters.changedOnly || changed );
}

static inline bool PT_UIDefaultMatches( const char *value, const char *defaults, int flags ) {
	if ( flags & CVAR_BOOL ) {
		return ( atoi( value ) != 0 ) == ( atoi( defaults ) != 0 );
	}
	if ( flags & CVAR_INTEGER ) {
		return atoi( value ) == atoi( defaults );
	}
	if ( flags & CVAR_FLOAT ) {
		return (float)atof( value ) == (float)atof( defaults );
	}
	return idStr::Icmp( value, defaults ) == 0;
}

static inline bool PT_UICanReset( int flags, bool hasDefault, bool changed, bool capturing ) {
	return hasDefault && changed && !capturing && ( flags & ( CVAR_ROM | CVAR_INIT ) ) == 0;
}

static inline bool PT_UIHasChoices( const char *name ) {
	for ( const ptUIChoice_t &entry : ptUIChoices ) {
		if ( idStr::Icmp( name, entry.name ) == 0 ) {
			return true;
		}
	}
	return false;
}

static inline const char *PT_UIChoiceLabel( const char *name, int value ) {
	for ( const ptUIChoice_t &entry : ptUIChoices ) {
		if ( idStr::Icmp( name, entry.name ) == 0 && value == entry.value ) {
			return entry.label;
		}
	}
	return NULL;
}

static inline bool PT_UIResetScope( const char *name ) {
	return idStr::Icmpn( name, "r_pt", 4 ) == 0 || idStr::Icmp( name, "r_windowHighDPI" ) == 0;
}

template <typename Variable>
static inline void PT_UIResetDefaults( Variable *const *variables, int count ) {
	Variable *preset = NULL;
	for ( int i = 0; i < count; i++ ) {
		Variable &var = *variables[i];
		if ( !PT_UIResetScope( var.GetName() ) || ( var.GetFlags() & ( CVAR_ROM | CVAR_INIT ) ) != 0 ) {
			continue;
		}
		if ( idStr::Icmp( var.GetName(), "r_ptPreset" ) == 0 ) {
			preset = &var;
		} else {
			var.SetString( NULL );
		}
	}
	// Quality callbacks can select Custom; restore the default preset last.
	if ( preset ) {
		preset->SetString( NULL );
	}
}

static inline const char *PT_UIInactiveReason( const char *name, float ( *value )( const char * ) ) {
	const bool pathTracing = value( "r_ptMode" ) == PT_MODE_PATHTRACE;
#ifdef PT_PHYSICAL
	const bool legacyVolume = idStr::Icmpn( name, "r_ptVol", 7 ) == 0;
	if ( pathTracing && ( legacyVolume || idStr::Icmp( name, "r_ptExposure" ) == 0 || idStr::Icmp( name, "r_ptEmissionBoost" ) == 0 || idStr::Icmp( name, "r_ptSpecularBoost" ) == 0 || idStr::Icmp( name, "r_ptSoftShadowScale" ) == 0 || idStr::Icmp( name, "r_ptFireflyClamp" ) == 0 || idStr::Icmp( name, "r_ptIndirectProb" ) == 0 ) ) {
		return "Ignored: physical renderer";
	}
	if ( idStr::Icmpn( name, "r_ptPhysical", 12 ) == 0 && idStr::Icmp( name, "r_ptPhysicalAutoMaterials" ) != 0 ) {
		if ( !pathTracing ) {
			return "Inactive: path tracing only";
		}
		if ( idStr::Icmp( name, "r_ptPhysicalFocusDistance" ) == 0 && !value( "r_ptPhysicalDOF" ) ) {
			return "Inactive: DOF off";
		}
	}
	if ( idStr::Icmpn( name, "r_ptPhysicalFog", 15 ) == 0 && idStr::Icmp( name, "r_ptPhysicalFogEnabled" ) != 0
		 && !value( "r_ptPhysicalFogEnabled" ) ) {
		return "Inactive: fog off";
	}
#endif
	if ( idStr::Icmpn( name, "r_ptDenoise", 11 ) == 0 ) {
		if ( !pathTracing ) {
			return "Inactive: path tracing only";
		}
		const int debug = (int)value( "r_ptDenoiseDebug" );
		if ( idStr::Icmp( name, "r_ptDenoiseDebugSignal" ) == 0 && ( debug < 2 || debug > 4 ) ) {
			return "Inactive: view ignores signal";
		}
		if ( idStr::Icmp( name, "r_ptDenoiseTAA" ) == 0 && debug != 0 ) {
			return "Inactive: debug view";
		}
#ifdef PT_PHYSICAL
		if ( idStr::Icmp( name, "r_ptDenoiseMotion" ) == 0 && value( "r_ptPhysicalDOF" ) ) {
			return "Inactive: DOF on";
		}
#endif
		if ( ( idStr::Icmp( name, "r_ptDenoiseTAA" ) == 0 || idStr::Icmp( name, "r_ptDenoiseMotion" ) == 0
			   || idStr::Icmp( name, "r_ptDenoiseStrength" ) == 0 )
			 && !value( "r_ptDenoise" ) && debug == 0 ) {
			return "Inactive: SVGF off";
		}
	}
	if ( ( idStr::Icmp( name, "r_ptRRMinBounces" ) == 0 || idStr::Icmp( name, "r_ptRRSurvivalMin" ) == 0 )
		 && !value( "r_ptRussianRoulette" ) ) {
		return "Inactive: roulette off";
	}
#ifndef PT_PHYSICAL
	if ( idStr::Icmp( name, "r_ptIndirectProb" ) == 0 && value( "r_ptMaxDepth" ) > 1 ) {
		return "Inactive: needs one bounce";
	}
#endif
	if ( idStr::Icmpn( name, "r_ptSky", 7 ) == 0 && idStr::Icmp( name, "r_ptSkyEnabled" ) != 0
		 && !value( "r_ptSkyEnabled" ) ) {
		return "Inactive: sky off";
	}
	if ( idStr::Icmpn( name, "r_ptVol", 7 ) == 0 && idStr::Icmp( name, "r_ptVolumetricEnabled" ) != 0
		 && !value( "r_ptVolumetricEnabled" ) ) {
		return "Inactive: volume off";
	}
	if ( idStr::Icmp( name, "r_ptBloom" ) == 0 && !value( "r_ptBloomEnabled" ) ) {
		return "Inactive: bloom off";
	}
	if ( idStr::Icmp( name, "r_ptLensFlare" ) == 0 && !value( "r_ptLensFlareEnabled" ) ) {
		return "Inactive: flare off";
	}
	// Highlight extraction and blur feed both effects.
	if ( ( idStr::Icmp( name, "r_ptBloomThreshold" ) == 0 || idStr::Icmp( name, "r_ptBloomRadius" ) == 0 )
		 && !value( "r_ptBloomEnabled" ) && !value( "r_ptLensFlareEnabled" ) ) {
		return "Inactive: lens effects off";
	}
	return NULL;
}

#endif
