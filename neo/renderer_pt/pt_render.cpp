#include "sys/platform.h"

#ifdef HAVE_PATHTRACER

#include <mutex>

#include "framework/Common.h"
#include "framework/CmdSystem.h"
#include "renderer/tr_local.h"
#include "renderer_pt/pt_quality_preset.h"
#include "renderer_pt/pt_effects.h"
#include "renderer_pt/pt_ui.h"
#include "renderer_pt/pt_render.h"
#include "renderer_pt/pt_benchmark.h"
#include "renderer_pt/pt_capture_report.h"
#include "renderer_pt/pt_scene.h"
#include "renderer_pt/pt_physical.h"
#ifdef PT_PHYSICAL
#include "renderer_pt/pt_material_editor.h"
#endif

/*
===============================================================================

	Path tracer front end

	Owns the backend and the scene builder, translates cvars into
	ptRenderParams_t and composites the result into the view's viewport.
	Everything here is compute-API agnostic.

===============================================================================
*/

idCVar r_ptDraw( "r_ptDraw", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "draw 3D views with the path tracer instead of OpenGL" );
idCVar r_ptBackend( "r_ptBackend", "auto", CVAR_RENDERER | CVAR_ARCHIVE, "path tracer compute backend: auto, cuda, opencl" );
idCVar r_ptMode( "r_ptMode", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "0 = path tracing, 1 = BVH debug, 2 = textured combined, 3 = base color, 4 = albedo texture, 5 = normal map, 6 = specular map, 7 = Whitted ray tracing", 0, PT_MODE_COUNT - 1 );
idCVar r_ptDebug( "r_ptDebug", "0", CVAR_RENDERER | CVAR_BOOL, "print path tracer scene and GPU timing breakdown (excludes CPU scene build/readback)" );

// quality

/*
========================
PT_PresetCompletion
========================
*/
static void PT_PresetCompletion( const idCmdArgs &args, void ( *callback )( const char * ) ) {
	for ( int i = 0; i < PT_QUALITY_PRESET_COUNT; i++ ) {
		callback( va( "%s %s", args.Argv( 0 ), ptQualityPresets[i].name ) );
	}
	for ( int i = 0; i < PT_CUSTOM_QUALITY_PRESET_COUNT; i++ ) {
		callback( va( "%s %s", args.Argv( 0 ), ptCustomQualityPresets[i] ) );
	}
}

idCVar r_ptPreset( "r_ptPreset", "med", CVAR_RENDERER | CVAR_ARCHIVE,
				   "path tracer sampling, transport and denoising: gameplay_low/med/high/ultra/custom or cinematic_low/med/high/ultra/custom; legacy low/med/high/ultra/custom supported", PT_PresetCompletion );
idCVar r_ptRenderScale( "r_ptRenderScale", "0.58", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "trace resolution relative to the viewport", 0.1f, 1.0f );
idCVar r_ptSamplesPerPixel( "r_ptSamplesPerPixel", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "samples per pixel per frame; capture sample targets control offline convergence", 1, 64 );
idCVar r_ptMaxDepth( "r_ptMaxDepth", "2", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "maximum ray bounces", 1, 16 );
idCVar r_ptMaxLightSamples( "r_ptMaxLightSamples", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "lights sampled per hit, picked by estimated contribution", 1, 8 );
idCVar r_ptIndirectProb( "r_ptIndirectProb", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "legacy one-bounce GI probability when r_ptMaxDepth is 1; unused in the physical renderer", 0.0f, 1.0f );

// path termination
idCVar r_ptRussianRoulette( "r_ptRussianRoulette", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "Russian roulette path termination" );
idCVar r_ptRRMinBounces( "r_ptRRMinBounces", "2", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "bounces before Russian roulette starts", 0, 16 );
idCVar r_ptRRSurvivalMin( "r_ptRRSurvivalMin", "0.1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "minimum Russian roulette survival probability", 0.01f, 0.95f );
idCVar r_ptEarlyTermThreshold( "r_ptEarlyTermThreshold", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "Russian roulette for paths below this throughput after a bounce (unbiased, adds variance; 0 = off)", 0.0f, 0.5f );
idCVar r_ptFireflyClamp( "r_ptFireflyClamp", "5.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "legacy per-sample radiance clamp (0 = off); unused in the physical renderer" );
idCVar r_ptThroughputClamp( "r_ptThroughputClamp", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "Russian roulette for paths below this throughput after shading (unbiased, adds variance; 0 = off)", 0.0f, 1.0f );

// accumulation
idCVar r_ptAccumulation( "r_ptAccumulation", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "accumulate samples over frames while the view is static" );
idCVar r_ptResetOnSceneChange( "r_ptResetOnSceneChange", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "scene resets: 0 = none, 1 = raw mean on structure changes (per-pixel denoiser validation), 2 = raw mean and denoiser on any content change", 0, 2 );

// shading
idCVar r_ptRayOffset( "r_ptRayOffset", "0.001", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "ray origin offset against self intersection", 0.0001f, 0.1f );
idCVar r_ptEmissionBoost( "r_ptEmissionBoost", "1.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "emission multiplier" );
idCVar r_ptSpecularBoost( "r_ptSpecularBoost", "2.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "specular BRDF multiplier (Doom 3 uses 2x)" );
idCVar r_ptSoftShadowScale( "r_ptSoftShadowScale", "0.2", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "soft shadow jitter (0 = hard shadows)" );

// display
idCVar r_ptDenoise( "r_ptDenoise", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "SVGF temporal/variance-guided denoising for path tracing (raw accumulation is preserved)" );
idCVar r_ptDenoiseTAA( "r_ptDenoiseTAA", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "Realtime final HDR temporal antialiasing after SVGF denoising (raw accumulation and emission are preserved)" );
idCVar r_ptDenoiseMotion( "r_ptDenoiseMotion", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "Reproject denoiser surface history using verified previous geometry (off keeps moving surfaces spatial-only)" );
idCVar r_ptDenoiseStrength( "r_ptDenoiseStrength", "1.25", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "SVGF variance-guided luminance sigma scale: higher values smooth more", 0.05f, 4.0f );
idCVar r_ptDenoiseDebug( "r_ptDenoiseDebug", "0", CVAR_RENDERER | CVAR_INTEGER, "Denoising diagnostics: 0 beauty, 1 coverage, 2 history, 3 relative noise, 4 rejection, 5 diffuse, 6 specular, 7 volume", 0, 7 );
idCVar r_ptDenoiseDebugSignal( "r_ptDenoiseDebugSignal", "0", CVAR_RENDERER | CVAR_INTEGER, "Signal for history/noise/rejection diagnostics: 0 diffuse, 1 specular, 2 volume", 0, 2 );
idCVar r_ptExposure( "r_ptExposure", "1.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "exposure multiplier" );
idCVar r_ptGamma( "r_ptGamma", "2.2", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "output gamma, textures and colors are decoded with 2.2", 0.1f, 10.0f );
idCVar r_ptToneMapMode( "r_ptToneMapMode", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "0 = Reinhard, 1 = ACES, 2 = Uncharted 2", 0, 2 );
idCVar r_ptBloomEnabled( "r_ptBloomEnabled", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "enable HDR bloom independently of its configured strength" );
idCVar r_ptBloom( "r_ptBloom", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "HDR bloom strength; r_ptBloomEnabled is the on/off switch (zero contributes nothing)", 0.0f, 1.0f );
idCVar r_ptBloomThreshold( "r_ptBloomThreshold", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "bloom threshold after photographic exposure, before tone mapping", 0.01f, 100.0f );
idCVar r_ptBloomRadius( "r_ptBloomRadius", "0.025", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "bloom radius as a fraction of image height", 0.001f, 0.1f );
idCVar r_ptLensFlareEnabled( "r_ptLensFlareEnabled", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "enable lens ghosts independently of their configured strength" );
idCVar r_ptLensFlare( "r_ptLensFlare", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "lens ghost strength; r_ptLensFlareEnabled is the on/off switch (zero contributes nothing)", 0.0f, 1.0f );

// sky
idCVar r_ptSkyEnabled( "r_ptSkyEnabled", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "enable the sky environment independently of its configured intensity" );
idCVar r_ptSkyIntensity( "r_ptSkyIntensity",
#ifdef PT_PHYSICAL
						 "25.0",
#else
						 "1.0",
#endif
						 CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "sky environment intensity; r_ptSkyEnabled is the on/off switch (physical mode also lights bounce misses)" );
idCVar r_ptSkyColorZenithR( "r_ptSkyColorZenithR", "0.45", CVAR_RENDERER | CVAR_FLOAT, "Martian sky zenith red (linear RGB)" );
idCVar r_ptSkyColorZenithG( "r_ptSkyColorZenithG", "0.28", CVAR_RENDERER | CVAR_FLOAT, "Martian sky zenith green (linear RGB)" );
idCVar r_ptSkyColorZenithB( "r_ptSkyColorZenithB", "0.18", CVAR_RENDERER | CVAR_FLOAT, "Martian sky zenith blue (linear RGB)" );
idCVar r_ptSkyColorHorizonR( "r_ptSkyColorHorizonR", "0.65", CVAR_RENDERER | CVAR_FLOAT, "Martian dusty horizon red (linear RGB)" );
idCVar r_ptSkyColorHorizonG( "r_ptSkyColorHorizonG", "0.45", CVAR_RENDERER | CVAR_FLOAT, "Martian dusty horizon green (linear RGB)" );
idCVar r_ptSkyColorHorizonB( "r_ptSkyColorHorizonB", "0.30", CVAR_RENDERER | CVAR_FLOAT, "Martian dusty horizon blue (linear RGB)" );
idCVar r_ptSkyColorGroundR( "r_ptSkyColorGroundR", "0.12", CVAR_RENDERER | CVAR_FLOAT, "Martian regolith ground red (linear RGB)" );
idCVar r_ptSkyColorGroundG( "r_ptSkyColorGroundG", "0.06", CVAR_RENDERER | CVAR_FLOAT, "Martian regolith ground green (linear RGB)" );
idCVar r_ptSkyColorGroundB( "r_ptSkyColorGroundB", "0.03", CVAR_RENDERER | CVAR_FLOAT, "Martian regolith ground blue (linear RGB)" );

// volumetrics
idCVar r_ptVolumetricEnabled( "r_ptVolumetricEnabled", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "enable legacy volumetric scattering independently of intensity/density; unused in physical mode" );
idCVar r_ptVolumetric( "r_ptVolumetric", "0.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "legacy scattering intensity; r_ptVolumetricEnabled is the on/off switch (zero contributes nothing)" );
idCVar r_ptVolumetricDensity( "r_ptVolumetricDensity", "0.008", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "volumetric fog density" );
idCVar r_ptVolumetricSteps( "r_ptVolumetricSteps", "6", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "legacy fog ray march steps; physical fog uses r_ptPhysicalFogSteps", 1, 128 );
idCVar r_ptVolumetricAnisotropy( "r_ptVolumetricAnisotropy", "0.6", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "Henyey-Greenstein anisotropy", -0.999f, 0.999f );
idCVar r_ptVolFalloff( "r_ptVolFalloff", "2.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "volumetric distance falloff exponent" );
idCVar r_ptVolMaxDist( "r_ptVolMaxDist", "500.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "volumetric max sampling distance" );

extern void R_PT_Compare_f( const idCmdArgs &args );
extern void R_PT_Sequence_f( const idCmdArgs &args );
extern void R_PT_Abort_f( const idCmdArgs &args );

/*
================
Backend registry

To add a backend, implement idPathTracerBackend and append its factory here.
================
*/
static const ptBackendFactory_t ptBackendFactories[] = {
#ifdef HAVE_CUDA
	{ "cuda", PT_CUDA_IsAvailable, PT_CUDA_CreateBackend, PT_CUDA_GetDeviceInfo },
#endif
#ifdef HAVE_OPENCL
	{ "opencl", PT_OpenCL_IsAvailable, PT_OpenCL_CreateBackend, PT_OpenCL_GetDeviceInfo },
#endif
	{ NULL, NULL, NULL, NULL }
};

typedef struct {
	idPathTracerBackend *backend;
	idPathTracerScene	*scene;
	bool				 initFailed; // latched until r_ptBackend changes or vid_restart

	// last traced view, for accumulation invalidation
	ptRenderParams_t prevParams;
	unsigned int	 prevContentHash;
	unsigned int	 prevStructureHash;
	float			 prevLightScale;
	bool			 havePrev;

	// display
	GLuint		 glTexture;
	int			 texWidth;
	int			 texHeight;
	idList<byte> pixels;
} ptFrontEnd_t;

static ptFrontEnd_t pt;
static unsigned int ptBackendGeneration = 0;

// R_IssueRenderCommands executes the backend inline, while ImGui builds the next
// frame in NewFrame. Still publish a locked value copy: UI must never inspect pt.
static std::mutex	 ptUISummaryMutex;
static ptUISummary_t ptUISummary = {};

static void PT_PublishUISummary( const ptUISummary_t &summary ) {
	std::lock_guard<std::mutex> lock( ptUISummaryMutex );
	ptUISummary = summary;
}

static void PT_ClearUISummary( ptUISummaryStatus_t status, int frameNumber ) {
	ptUISummary_t summary = {};
	summary.status		  = status;
	summary.frameNumber	  = frameNumber;
	PT_PublishUISummary( summary );
}

/*
========================
PT_UISummaryConfigMarker
========================
*/
static unsigned int PT_UISummaryConfigMarker() {
	static const char *const names[] = {
		"r_ptDraw",
		"r_ptBackend",
		"r_ptRenderScale",
		"r_ptSamplesPerPixel",
		"r_ptMode",
		"r_ptDenoise",
		"r_ptDenoiseTAA",
		"r_ptDenoiseDebug",
		"r_ptDenoiseDebugSignal",
		"r_ptDenoiseMotion",
#ifdef PT_PHYSICAL
		"r_ptPhysicalDOF",
		"r_ptPhysicalFocalLength",
		"r_ptPhysicalFNumber",
		"r_ptPhysicalMetersPerUnit",
#endif
	};
	unsigned int hash = 2166136261u;
	for ( unsigned int i = 0; i < sizeof( names ) / sizeof( names[0] ); i++ ) {
		const char *value = cvarSystem->GetCVarString( names[i] );
		do {
			hash = ( hash ^ (unsigned char)*value ) * 16777619u;
		} while ( *value++ );
	}
	return hash;
}

/*
========================
R_PT_GetUISummary
========================
*/
ptUISummary_t R_PT_GetUISummary( void ) {
	ptUISummary_t summary;
	{
		std::lock_guard<std::mutex> lock( ptUISummaryMutex );
		summary = ptUISummary;
	}
	// Common::Frame builds ImGui before UpdateScreen calls BeginFrame (++frameCount).
	// Thus normal UI sees the last completed backend frame with this exact number.
	// Menus/2D-only frames issue no main DrawView and must age the snapshot out.
	if ( summary.frameNumber != tr.frameCount ) {
		summary = ptUISummary_t();
	}
	if ( !r_ptDraw.GetBool() ) {
		summary		   = ptUISummary_t();
		summary.status = PT_UI_SUMMARY_RASTER;
	}
	summary.controlsMatch = summary.status == PT_UI_SUMMARY_READY
		&& summary.configMarker == PT_UISummaryConfigMarker();
	return summary;
}

static bool		   ptApplyingPreset = false;
static const char *ptLastPresetName = "med";
static idCVar	  *ptQualityCVars[PT_QUALITY_CVAR_COUNT];

/*
========================
PT_PresetChanged
========================
*/
static void PT_PresetChanged( const idCVar &cvar ) {
	if ( ptApplyingPreset ) {
		return;
	}
	const char *customName = PT_FindCustomQualityPreset( cvar.GetString() );
	if ( customName ) {
		ptLastPresetName = customName;
		return;
	}
	const ptQualityPreset_t *preset = PT_FindQualityPreset( cvar.GetString() );
	if ( !preset ) {
		common->Warning( "invalid r_ptPreset '%s'; use gameplay_low/med/high/ultra/custom or cinematic_low/med/high/ultra/custom (legacy low/med/high/ultra/custom also supported)", cvar.GetString() );
		ptApplyingPreset = true;
		r_ptPreset.SetString( ptLastPresetName );
		ptApplyingPreset = false;
		return;
	}

	ptLastPresetName = preset->name;
	ptApplyingPreset = true;
	for ( int i = 0; i < PT_QUALITY_CVAR_COUNT; i++ ) {
		const ptQualityCVarBinding_t &binding = ptQualityCVarBindings[i];
		if ( binding.floatField ) {
			ptQualityCVars[i]->SetFloat( preset->settings.*binding.floatField );
		} else {
			ptQualityCVars[i]->SetInteger( preset->settings.*binding.intField );
		}
	}
	ptApplyingPreset = false;
}

/*
========================
PT_QualityChanged
========================
*/
static void PT_QualityChanged( const idCVar & ) {
	if ( ptApplyingPreset || PT_FindCustomQualityPreset( r_ptPreset.GetString() ) ) {
		return;
	}
	const ptQualityPreset_t *preset = PT_FindQualityPreset( r_ptPreset.GetString() );
	if ( !preset ) {
		common->Warning( "cannot update quality for invalid r_ptPreset '%s'", r_ptPreset.GetString() );
		return;
	}
	ptQualitySettings_t current = preset->settings;
	for ( int i = 0; i < PT_QUALITY_CVAR_COUNT; i++ ) {
		const ptQualityCVarBinding_t &binding = ptQualityCVarBindings[i];
		if ( binding.floatField ) {
			current.*binding.floatField = ptQualityCVars[i]->GetFloat();
		} else {
			current.*binding.intField = ptQualityCVars[i]->GetInteger();
		}
	}
	if ( !PT_QualitySettingsEqual( current, preset->settings ) ) {
		r_ptPreset.SetString( preset->customName );
	}
}

/*
========================
PT_InitQualityPresets
========================
*/
static void PT_InitQualityPresets() {
	for ( int i = 0; i < PT_QUALITY_CVAR_COUNT; i++ ) {
		ptQualityCVars[i] = cvarSystem->Find( ptQualityCVarBindings[i].name );
		if ( !ptQualityCVars[i] ) {
			common->FatalError( "could not find preset CVar '%s'", ptQualityCVarBindings[i].name );
		}
	}
	if ( !CVar_RegisterChangeCallback( r_ptPreset, PT_PresetChanged ) ) {
		common->FatalError( "could not register r_ptPreset callback" );
	}
	for ( int i = 0; i < PT_QUALITY_CVAR_COUNT; i++ ) {
		if ( !CVar_RegisterChangeCallback( *ptQualityCVars[i], PT_QualityChanged ) ) {
			common->FatalError( "could not register %s quality callback", ptQualityCVars[i]->GetName() );
		}
	}
	PT_PresetChanged( r_ptPreset );
}

/*
========================
RB_PT_InvalidateImages
========================
*/
void RB_PT_InvalidateImages( void ) {
	if ( pt.backend ) {
		pt.backend->ResetAccumulation();
	}
	if ( pt.scene ) {
		pt.scene->Clear();
	}
	pt.havePrev = false;
}

/*
========================
PT_FindFactory
========================
*/
static const ptBackendFactory_t *PT_FindFactory( const char *name ) {
	const bool any = ( name[0] == '\0' || idStr::Icmp( name, "auto" ) == 0 );
	for ( int i = 0; ptBackendFactories[i].name; i++ ) {
		const ptBackendFactory_t &f = ptBackendFactories[i];
		if ( any ? f.isAvailable() : idStr::Icmp( name, f.name ) == 0 ) {
			return &f;
		}
	}
	return NULL;
}

/*
========================
R_PT_GetDeviceInfo
========================
*/
bool R_PT_GetDeviceInfo( ptBackendDeviceInfo_t &info ) {
	const ptBackendFactory_t *factory = NULL;
	if ( pt.backend ) {
		for ( int i = 0; ptBackendFactories[i].name && !factory; i++ ) {
			if ( idStr::Icmp( ptBackendFactories[i].name, pt.backend->Name() ) == 0 ) {
				factory = &ptBackendFactories[i];
			}
		}
	} else {
		factory = PT_FindFactory( r_ptBackend.GetString() );
	}
	memset( &info, 0, sizeof( info ) );
	return factory && factory->getDeviceInfo && factory->getDeviceInfo( info );
}

/*
========================
PT_DestroyBackend
========================
*/
static void PT_DestroyBackend() {
	++ptBackendGeneration;
	PT_ClearUISummary( PT_UI_SUMMARY_NO_FRAME, -1 );
	if ( pt.backend ) {
		pt.backend->Shutdown();
		delete pt.backend;
		pt.backend = NULL;
	}
	if ( pt.scene ) {
		delete pt.scene;
		pt.scene = NULL;
	}
	pt.havePrev = false;
}

/*
========================
PT_EnsureBackend
========================
*/
static bool PT_EnsureBackend() {
	if ( r_ptBackend.IsModified() ) {
		r_ptBackend.ClearModified();
		PT_DestroyBackend();
		pt.initFailed = false;
	}

	if ( pt.backend ) {
		if ( pt.backend->IsHealthy() ) {
			return true;
		}
		common->Warning( "Path tracer: backend '%s' failed, falling back to OpenGL (vid_restart or change r_ptBackend to retry)\n", pt.backend->Name() );
		PT_DestroyBackend();
		pt.initFailed = true;
		return false;
	}

	if ( pt.initFailed ) {
		return false;
	}

	const ptBackendFactory_t *factory = PT_FindFactory( r_ptBackend.GetString() );
	if ( !factory || !factory->isAvailable() ) {
		common->Warning( "Path tracer: backend '%s' is not available, using OpenGL\n", r_ptBackend.GetString() );
		pt.initFailed = true;
		return false;
	}

	pt.backend = factory->create();
	if ( !pt.backend || !pt.backend->Init( glConfig.vidWidth, glConfig.vidHeight ) ) {
		common->Warning( "Path tracer: backend '%s' failed to initialize, using OpenGL\n", factory->name );
		PT_DestroyBackend();
		pt.initFailed = true;
		return false;
	}

	pt.scene = new idPathTracerScene();
	common->Printf( "Path tracer active (backend '%s'), 'r_ptDraw 0' switches back to OpenGL\n", pt.backend->Name() );
	return true;
}

/*
========================
RB_PT_GetBackend
========================
*/
idPathTracerBackend *RB_PT_GetBackend( void ) {
	return pt.backend;
}

/*
========================
RB_PT_IsSupported
========================
*/
bool RB_PT_IsSupported( void ) {
	if ( pt.backend ) {
		return pt.backend->IsHealthy();
	}
	const ptBackendFactory_t *factory = PT_FindFactory( r_ptBackend.GetString() );
	return factory && factory->isAvailable();
}

/*
========================
RB_PT_IsActive
========================
*/
bool RB_PT_IsActive( void ) {
	return r_ptDraw.GetBool() && pt.backend && pt.backend->IsHealthy();
}

/*
========================
PT_Info_f
========================
*/
static void PT_Info_f( const idCmdArgs &args ) {
	common->Printf( "compiled backends:" );
	for ( int i = 0; ptBackendFactories[i].name; i++ ) {
		common->Printf( " %s%s", ptBackendFactories[i].name, ptBackendFactories[i].isAvailable() ? "" : " (unavailable)" );
	}
	common->Printf( "\n" );
	if ( !pt.backend ) {
		common->Printf( "no active backend%s\n", pt.initFailed ? " (initialization failed)" : "" );
		return;
	}
	common->Printf( "active backend: %s%s\n", pt.backend->Name(), pt.backend->IsHealthy() ? "" : " (FAILED)" );
	pt.backend->PrintInfo();
}

/*
========================
PT_Reset_f
========================
*/
static void PT_Reset_f( const idCmdArgs &args ) {
	if ( pt.backend ) {
		pt.backend->ResetAccumulation();
	}
	if ( pt.scene ) {
		pt.scene->Clear();
	}
}

/*
========================
R_PT_InitCommands

Called once from R_InitCommands, not on every vid_restart.
========================
*/
void R_PT_InitCommands( void ) {
	PT_InitQualityPresets();
	R_PT_InitUI();
#ifdef PT_PHYSICAL
	R_PT_InitPhysical();
#endif
	cmdSystem->AddCommand( "r_ptInfo", PT_Info_f, CMD_FL_RENDERER, "prints path tracer backend information" );
	cmdSystem->AddCommand( "r_ptReset", PT_Reset_f, CMD_FL_RENDERER, "restarts accumulation and drops cached materials / textures" );
	cmdSystem->AddCommand( "r_ptCompare", R_PT_Compare_f, CMD_FL_RENDERER, "saves an OpenGL and a converged path traced screenshot of the current view" );
	cmdSystem->AddCommand( "r_ptSequence", R_PT_Sequence_f, CMD_FL_RENDERER, "path traces a range of demo frames to screenshots" );
	cmdSystem->AddCommand( "r_ptBenchmark", R_PT_Benchmark_f, CMD_FL_RENDERER, "benchmark and save every recorded render demo frame at a fixed spp target", idCmdSystem::ArgCompletion_DemoName );
	cmdSystem->AddCommand( "r_ptAbort", R_PT_Abort_f, CMD_FL_RENDERER, "aborts r_ptCompare / r_ptSequence / r_ptBenchmark" );
}

/*
========================
RB_PT_Init

Called whenever the GL context is (re)created. The backend itself is created
lazily, so toggling r_ptDraw at runtime works. A full vid_restart does not go
through RB_PT_Shutdown: the compute backend survives (it does not depend on the
GL context), but the blit texture died with the old context and the scene's
texture cache must be re-read from the reloaded images.
========================
*/
void RB_PT_Init( void ) {
	PT_ClearUISummary( PT_UI_SUMMARY_NO_FRAME, -1 );
	pt.glTexture = 0;
	pt.texWidth = pt.texHeight = 0;
	pt.initFailed			   = false;
	if ( pt.scene ) {
		pt.scene->Clear();
	}
	if ( pt.backend ) {
		pt.backend->ResetAccumulation();
	}
}

/*
========================
RB_PT_Shutdown
========================
*/
void RB_PT_Shutdown( void ) {
	R_PT_ReportEnd( false, "renderer_shutdown" );
	PT_DestroyBackend();
	if ( pt.glTexture ) {
		qglDeleteTextures( 1, &pt.glTexture );
		pt.glTexture = 0;
	}
	pt.texWidth = pt.texHeight = 0;
	pt.pixels.Clear();
}

/*
========================
PT_SetupParams
========================
*/
static void PT_SetupParams( ptRenderParams_t &p, const viewDef_t *viewDef, int traceWidth, int traceHeight ) {
	memset( &p, 0, sizeof( p ) );

	const renderView_t &rv	 = viewDef->renderView;
	const idMat3	   &axis = rv.viewaxis;
	for ( int i = 0; i < 3; i++ ) {
		p.camPos[i]		= rv.vieworg[i];
		p.camForward[i] = axis[0][i];
		p.camRight[i]	= -axis[1][i];
		p.camUp[i]		= axis[2][i];
	}
	p.fovX		 = rv.fov_x;
	p.fovY		 = rv.fov_y;
	p.width		 = traceWidth;
	p.height	 = traceHeight;
	p.renderMode = r_ptMode.GetInteger();

	p.samplesPerPixel = r_ptSamplesPerPixel.GetInteger();
	if ( RB_PT_IsCapturing() ) {
		p.samplesPerPixel = RB_PT_GetCaptureBatch();
	}
	p.maxDepth		  = r_ptMaxDepth.GetInteger();
	p.maxLightSamples = r_ptMaxLightSamples.GetInteger();
	p.indirectProb	  = r_ptIndirectProb.GetFloat();

	p.rrEnabled			 = r_ptRussianRoulette.GetBool() ? 1 : 0;
	p.rrMinBounces		 = r_ptRRMinBounces.GetInteger();
	p.rrSurvivalMin		 = r_ptRRSurvivalMin.GetFloat();
	p.earlyTermThreshold = r_ptEarlyTermThreshold.GetFloat();
	p.throughputClamp	 = r_ptThroughputClamp.GetFloat();
	p.fireflyClamp		 = Max( 0.0f, r_ptFireflyClamp.GetFloat() );

	p.rayOffset		  = r_ptRayOffset.GetFloat();
	p.emissionBoost	  = Max( 0.0f, r_ptEmissionBoost.GetFloat() );
	p.specularBoost	  = Max( 0.0f, r_ptSpecularBoost.GetFloat() );
	p.softShadowScale = Max( 0.0f, r_ptSoftShadowScale.GetFloat() );

	p.skyIntensity	= PT_EffectStrength( r_ptSkyEnabled.GetBool(), Max( 0.0f, r_ptSkyIntensity.GetFloat() ) );
	p.skyZenith[0]	= r_ptSkyColorZenithR.GetFloat();
	p.skyZenith[1]	= r_ptSkyColorZenithG.GetFloat();
	p.skyZenith[2]	= r_ptSkyColorZenithB.GetFloat();
	p.skyHorizon[0] = r_ptSkyColorHorizonR.GetFloat();
	p.skyHorizon[1] = r_ptSkyColorHorizonG.GetFloat();
	p.skyHorizon[2] = r_ptSkyColorHorizonB.GetFloat();
	p.skyGround[0]	= r_ptSkyColorGroundR.GetFloat();
	p.skyGround[1]	= r_ptSkyColorGroundG.GetFloat();
	p.skyGround[2]	= r_ptSkyColorGroundB.GetFloat();

	p.volDensity	= PT_EffectStrength( r_ptVolumetricEnabled.GetBool(), Max( 0.0f, r_ptVolumetricDensity.GetFloat() ) );
	p.volSteps		= r_ptVolumetricSteps.GetInteger();
	p.volAnisotropy = r_ptVolumetricAnisotropy.GetFloat();
	p.volFalloff	= Max( 0.0f, r_ptVolFalloff.GetFloat() );
	p.volMaxDist	= Max( 0.0f, r_ptVolMaxDist.GetFloat() );

	p.denoiseEnabled	  = r_ptDenoise.GetBool() ? 1 : 0;
	p.denoiseTAA		  = r_ptDenoiseTAA.GetBool() ? 1 : 0;
	p.denoiseMotion		  = r_ptDenoiseMotion.GetBool() ? 1 : 0;
	p.captureTargetFrames = RB_PT_GetCaptureTargetFrames();
	p.denoiseStrength	  = r_ptDenoiseStrength.GetFloat();
	p.denoiseDebug		  = r_ptDenoiseDebug.GetInteger();
	p.denoiseDebugSignal  = r_ptDenoiseDebugSignal.GetInteger();
	p.exposure			  = Max( 0.001f, r_ptExposure.GetFloat() );
	p.gamma				  = r_ptGamma.GetFloat();
	p.toneMapMode		  = r_ptToneMapMode.GetInteger();
	p.bloomStrength		  = PT_EffectStrength( r_ptBloomEnabled.GetBool(), r_ptBloom.GetFloat() );
	p.bloomThreshold	  = r_ptBloomThreshold.GetFloat();
	p.bloomRadius		  = r_ptBloomRadius.GetFloat();
	p.lensFlareStrength	  = PT_EffectStrength( r_ptLensFlareEnabled.GetBool(), r_ptLensFlare.GetFloat() );
#ifdef PT_PHYSICAL
	R_PT_PhysicalParams( p );
#endif
}

/*
========================
PT_TraceSettingsChanged
========================
*/
static bool PT_TraceSettingsChanged( const ptRenderParams_t &a, const ptRenderParams_t &b ) {
#ifdef PT_PHYSICAL
	if ( PT_PhysicalTraceChanged( a, b ) ) {
		return true;
	}
#endif
	for ( int i = 0; i < 3; i++ ) {
		if ( a.skyZenith[i] != b.skyZenith[i] || a.skyHorizon[i] != b.skyHorizon[i] || a.skyGround[i] != b.skyGround[i] ) {
			return true;
		}
	}
	return a.width != b.width || a.height != b.height || a.renderMode != b.renderMode
		|| a.captureTargetFrames != b.captureTargetFrames
		|| ( a.captureTargetFrames > 0 && ( a.denoiseEnabled != b.denoiseEnabled || ( a.denoiseDebug != 0 ) != ( b.denoiseDebug != 0 ) ) )
		|| a.samplesPerPixel != b.samplesPerPixel || a.maxDepth != b.maxDepth
		|| a.maxLightSamples != b.maxLightSamples || a.indirectProb != b.indirectProb
		|| a.rrEnabled != b.rrEnabled || a.rrMinBounces != b.rrMinBounces || a.rrSurvivalMin != b.rrSurvivalMin
		|| a.earlyTermThreshold != b.earlyTermThreshold || a.throughputClamp != b.throughputClamp || a.fireflyClamp != b.fireflyClamp
		|| a.rayOffset != b.rayOffset || a.emissionBoost != b.emissionBoost || a.specularBoost != b.specularBoost
		|| a.softShadowScale != b.softShadowScale || a.skyIntensity != b.skyIntensity
		|| a.volDensity != b.volDensity || a.volSteps != b.volSteps || a.volAnisotropy != b.volAnisotropy
		|| a.volFalloff != b.volFalloff || a.volMaxDist != b.volMaxDist;
}

/*
========================
PT_ViewChanged
========================
*/
static bool PT_ViewChanged( const ptRenderParams_t &a, const ptRenderParams_t &b ) {
	const float eps = 1e-4f;
	for ( int i = 0; i < 3; i++ ) {
		if ( idMath::Fabs( a.camPos[i] - b.camPos[i] ) > eps || idMath::Fabs( a.camForward[i] - b.camForward[i] ) > eps || idMath::Fabs( a.camUp[i] - b.camUp[i] ) > eps ) {
			return true;
		}
	}
	return idMath::Fabs( a.fovX - b.fovX ) > eps || idMath::Fabs( a.fovY - b.fovY ) > eps;
}

/*
========================
PT_BlitToViewport

Uploads the traced image into a texture and stretches it over the view's
viewport with bilinear filtering.
========================
*/
static void PT_BlitToViewport( const byte *rgba, int width, int height ) {
	// let the engine bring TMU 0 into a known 2D state, then take over the binding
	GL_SelectTexture( 0 );
	globalImages->whiteImage->Bind();

	if ( !pt.glTexture ) {
		qglGenTextures( 1, &pt.glTexture );
		pt.texWidth = pt.texHeight = 0;
	}
	qglBindTexture( GL_TEXTURE_2D, pt.glTexture );
	backEnd.glState.tmu[0].current2DMap = -1; // force the next idImage::Bind to rebind

	if ( width != pt.texWidth || height != pt.texHeight ) {
		qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		qglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba );
		pt.texWidth	 = width;
		pt.texHeight = height;
	} else {
		qglTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba );
	}

	GL_TexEnv( GL_REPLACE );
	GL_State( GLS_DEPTHFUNC_ALWAYS );
	GL_Cull( CT_TWO_SIDED );

	qglMatrixMode( GL_PROJECTION );
	qglPushMatrix();
	qglLoadIdentity();
	qglOrtho( 0, 1, 0, 1, -1, 1 );
	qglMatrixMode( GL_MODELVIEW );
	qglPushMatrix();
	qglLoadIdentity();

	qglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	qglBegin( GL_QUADS );
	qglTexCoord2f( 0.0f, 0.0f );
	qglVertex2f( 0.0f, 0.0f );
	qglTexCoord2f( 1.0f, 0.0f );
	qglVertex2f( 1.0f, 0.0f );
	qglTexCoord2f( 1.0f, 1.0f );
	qglVertex2f( 1.0f, 1.0f );
	qglTexCoord2f( 0.0f, 1.0f );
	qglVertex2f( 0.0f, 1.0f );
	qglEnd();

	qglMatrixMode( GL_PROJECTION );
	qglPopMatrix();
	qglMatrixMode( GL_MODELVIEW );
	qglPopMatrix();

	GL_TexEnv( GL_MODULATE );
}

/*
========================
PT_CancelFailedCapture
========================
*/
static void PT_CancelFailedCapture() {
	if ( !tr.takingScreenshot && !R_PT_BenchmarkActive() ) {
		RB_PT_CancelCaptures();
	}
}

/*
========================
RB_PT_DrawView

Returns false when the view should be drawn by the OpenGL renderer instead
(path tracer disabled or failed, 2D views and subviews such as mirrors,
remote cameras and portal skies).
========================
*/
bool RB_PT_DrawView( void ) {
	const viewDef_t *viewDef = backEnd.viewDef;
	if ( !r_ptDraw.GetBool() || !viewDef || !viewDef->viewEntitys || viewDef->isSubview ) {
		if ( viewDef && viewDef->viewEntitys && !viewDef->isSubview ) {
			PT_ClearUISummary( PT_UI_SUMMARY_RASTER, backEnd.frameCount );
		}
		return false;
	}
	ptUISummary_t	   previousSummary;
	const unsigned int previousBackendGeneration = ptBackendGeneration;
	{
		std::lock_guard<std::mutex> lock( ptUISummaryMutex );
		previousSummary = ptUISummary;
	}
	// Every early return below is a failed main PT view, not a usable old image.
	PT_ClearUISummary( PT_UI_SUMMARY_FAILED, backEnd.frameCount );
	if ( !PT_EnsureBackend() ) {
		PT_ClearUISummary( PT_UI_SUMMARY_FAILED, backEnd.frameCount );
		PT_CancelFailedCapture();
		return false;
	}
	const double reportRenderStart = Sys_MillisecondsPrecise();
	double		 sceneMilliseconds = 0;

	if ( !pt.backend->Resize( glConfig.vidWidth, glConfig.vidHeight ) ) {
		return false;
	}

	// trace resolution follows the viewport, not the window
	const int vpWidth  = viewDef->viewport.x2 + 1 - viewDef->viewport.x1;
	const int vpHeight = viewDef->viewport.y2 + 1 - viewDef->viewport.y1;
	if ( vpWidth <= 0 || vpHeight <= 0 ) {
		return false;
	}
	const float scale		= r_ptRenderScale.GetFloat();
	const int	traceWidth	= idMath::ClampInt( Min( vpWidth, PT_MIN_RENDER_SIZE ), Min( vpWidth, glConfig.vidWidth ), idMath::Ftoi( vpWidth * scale ) );
	const int	traceHeight = idMath::ClampInt( Min( vpHeight, PT_MIN_RENDER_SIZE ), Min( vpHeight, glConfig.vidHeight ), idMath::Ftoi( vpHeight * scale ) );

	ptRenderParams_t params;
	PT_SetupParams( params, viewDef, traceWidth, traceHeight );
	const unsigned int summaryConfigMarker = PT_UISummaryConfigMarker();

#ifdef PT_PHYSICAL
	static unsigned int materialRevision		= 0;
	const unsigned int	currentMaterialRevision = R_PT_MaterialOverrideRevision();
	if ( materialRevision != currentMaterialRevision ) {
		pt.scene->InvalidateMaterials();
		pt.backend->ResetAccumulation();
		pt.havePrev		 = false;
		materialRevision = currentMaterialRevision;
	}
#endif

	const float lightScale	  = Max( 0.0f, r_lightScale.GetFloat() );
	const bool	frozenCapture = params.captureTargetFrames > 0 && pt.havePrev && pt.prevParams.captureTargetFrames > 0
		&& pt.backend->GetAccumulatedFrames() > 0 && !PT_TraceSettingsChanged( params, pt.prevParams )
		&& lightScale == pt.prevLightScale;
	if ( frozenCapture ) {
		for ( int c = 0; c < 3; c++ ) {
			params.camPos[c]	 = pt.prevParams.camPos[c];
			params.camForward[c] = pt.prevParams.camForward[c];
			params.camRight[c]	 = pt.prevParams.camRight[c];
			params.camUp[c]		 = pt.prevParams.camUp[c];
		}
		params.fovX = pt.prevParams.fovX;
		params.fovY = pt.prevParams.fovY;
	} else {
		const double sceneStart = Sys_MillisecondsPrecise();
		// Capture reuses this snapshot until the next cinematic tick resets accumulation.
		pt.scene->BeginFrame();
		for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
			pt.scene->AddDrawSurface( viewDef->drawSurfs[i] );
		}
#ifdef PT_PHYSICAL
		if ( PT_PhysicalActive( &params ) ) {
			pt.scene->AddPhysicalLights( viewDef );
		} else
#endif
		{
			for ( const viewLight_t *vLight = viewDef->viewLights; vLight; vLight = vLight->next ) {
				pt.scene->AddViewLight( vLight );
			}
		}
		pt.scene->EndFrame();
		const bool uploaded = pt.backend->UploadScene( *pt.scene );
		pt.scene->ReleasePendingTextures();
		if ( !uploaded ) {
			PT_CancelFailedCapture();
			pt.scene->Clear();
			return false;
		}
		sceneMilliseconds = Sys_MillisecondsPrecise() - sceneStart;
	}

	bool resetHistory = !pt.havePrev || PT_TraceSettingsChanged( params, pt.prevParams )
		|| lightScale != pt.prevLightScale;
	const int  scenePolicy	= r_ptResetOnSceneChange.GetInteger();
	const bool sceneChanged = ( scenePolicy >= 1 && pt.scene->StructureHash() != pt.prevStructureHash )
		|| ( scenePolicy == 2 && pt.scene->ContentHash() != pt.prevContentHash );
	// Visibility/particle counts reset the raw mean, not otherwise valid world-space history.
	resetHistory |= scenePolicy == 2 && sceneChanged;
	const bool reset = resetHistory || sceneChanged || !r_ptAccumulation.GetBool() || PT_ViewChanged( params, pt.prevParams );
	if ( reset ) {
		pt.backend->ResetAccumulation( resetHistory );
	}
	pt.prevParams		 = params;
	pt.prevContentHash	 = pt.scene->ContentHash();
	pt.prevStructureHash = pt.scene->StructureHash();
	pt.prevLightScale	 = lightScale;
	pt.havePrev			 = true;

	const int previousAccumulated = pt.backend->GetAccumulatedFrames();
	if ( !pt.backend->Render( params ) ) {
		PT_CancelFailedCapture();
		return false;
	}

	pt.pixels.SetNum( traceWidth * traceHeight * 4, false );
	const double readbackStart = Sys_MillisecondsPrecise();
	if ( !pt.backend->ReadPixels( pt.pixels.Ptr(), traceWidth, traceHeight ) ) {
		PT_CancelFailedCapture();
		return false;
	}
	const double readbackMilliseconds = Sys_MillisecondsPrecise() - readbackStart;

	RB_BeginDrawingView();
	PT_BlitToViewport( pt.pixels.Ptr(), traceWidth, traceHeight );
	const int accumulated = pt.backend->GetAccumulatedFrames();
	if ( accumulated == 0 ) {
		PT_ClearUISummary( PT_UI_SUMMARY_EMPTY, backEnd.frameCount );
	} else {
		ptUISummary_t summary		= PT_UISummaryForDispatch( params );
		const bool	  reusedCapture = params.renderMode == PT_MODE_PATHTRACE
			&& params.captureTargetFrames > 0 && previousAccumulated >= params.captureTargetFrames;
		if ( reusedCapture ) {
			// Render() returned an existing image without applying the new params.
			if ( previousBackendGeneration == ptBackendGeneration
				 && PT_UISummaryCanReuseCapture( previousSummary, params ) ) {
				summary					 = previousSummary;
				summary.samplesThisFrame = 0;
			} else {
				summary = ptUISummary_t();
			}
		} else {
			summary.configMarker = summaryConfigMarker;
			idStr::Copynz( summary.backendName, pt.backend->Name(), sizeof( summary.backendName ) );
		}
		summary.frameNumber	   = backEnd.frameCount;
		summary.viewportWidth  = vpWidth;
		summary.viewportHeight = vpHeight;
		PT_PublishUISummary( summary );
	}
	if ( R_PT_ReportActive() && !tr.takingScreenshot && pt.backend->GetAccumulatedFrames() == previousAccumulated + 1 ) {
		ptBackendStats_t stats;
		pt.backend->GetStats( stats );
		R_PT_ReportRendered( params, stats, sceneMilliseconds,
							 Sys_MillisecondsPrecise() - reportRenderStart, readbackMilliseconds );
	}
	if ( R_PT_BenchmarkActive() && !tr.takingScreenshot ) {
		ptBackendStats_t stats;
		pt.backend->GetStats( stats );
		R_PT_BenchmarkRendered( pt.backend->GetAccumulatedFrames(), stats.traceMs, traceWidth, traceHeight );
	}

	if ( r_ptDebug.GetBool() ) {
		ptBackendStats_t stats;
		pt.backend->GetStats( stats );
		common->Printf( "pt: %dx%d, %d tris, %d lights, %d frames, GPU %.2f ms (path %.2f, denoise %.2f, post %.2f, tone %.2f)\n",
						traceWidth, traceHeight, stats.numTriangles, stats.numLights, pt.backend->GetAccumulatedFrames(),
						stats.traceMs, stats.pathMs, stats.denoiseMs, stats.postprocessMs, stats.toneMapMs );
	}
	return true;
}

/*
========================
RB_PT_SaveImage
========================
*/
bool RB_PT_SaveImage( const char *fileName, int format ) {
	const int width = pt.texWidth, height = pt.texHeight;
	if ( width <= 0 || height <= 0 || pt.pixels.Num() != width * height * 4 ) {
		common->Warning( "No complete path-traced image available for '%s'", fileName );
		return false;
	}
	idList<byte> rgb;
	rgb.SetNum( width * height * 3 );
	for ( int y = 0; y < height; y++ ) {
		for ( int x = 0; x < width; x++ ) {
			const byte *source = pt.pixels.Ptr() + ( ( height - 1 - y ) * width + x ) * 4;
			memcpy( rgb.Ptr() + ( y * width + x ) * 3, source, 3 );
		}
	}
	return R_WriteScreenshotImage( fileName, rgb.Ptr(), width, height, format );
}

#endif // HAVE_PATHTRACER
