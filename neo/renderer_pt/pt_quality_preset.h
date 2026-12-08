#ifndef __PT_QUALITY_PRESET_H__
#define __PT_QUALITY_PRESET_H__

#include "idlib/Str.h"

struct ptQualitySettings_t {
	float renderScale;
	int	  samplesPerPixel;
	int	  maxDepth;
	int	  maxLightSamples;
	int	  denoiseEnabled;
	int	  denoiseTAA;
	int	  denoiseMotion;
	float denoiseStrength;
	float indirectProb;
	int	  rrEnabled;
	int	  rrMinBounces;
	float rrSurvivalMin;
	float earlyTermThreshold;
	float fireflyClamp;
	float throughputClamp;
	int	  accumulation;
	int	  resetOnSceneChange;
	int	  volumetricSteps;
	int	  physicalFogSteps;
	int	  physicalDOF;
};

enum ptQualityControlGroup_t {
	PT_QUALITY_SAMPLING,
	PT_QUALITY_RECONSTRUCTION,
	PT_QUALITY_TRANSPORT,
	PT_QUALITY_HISTORY,
	PT_QUALITY_INTEGRATION
};

struct ptQualityCVarBinding_t {
	const char *name;
	float ptQualitySettings_t::*floatField;
	int ptQualitySettings_t::*intField;
	ptQualityControlGroup_t	  group;
};

// One active-build registry drives application, matching, callbacks and the UI.
static const ptQualityCVarBinding_t ptQualityCVarBindings[] = {
	{ "r_ptRenderScale", &ptQualitySettings_t::renderScale, NULL, PT_QUALITY_SAMPLING },
	{ "r_ptSamplesPerPixel", NULL, &ptQualitySettings_t::samplesPerPixel, PT_QUALITY_SAMPLING },
	{ "r_ptMaxDepth", NULL, &ptQualitySettings_t::maxDepth, PT_QUALITY_SAMPLING },
	{ "r_ptMaxLightSamples", NULL, &ptQualitySettings_t::maxLightSamples, PT_QUALITY_SAMPLING },
	{ "r_ptDenoise", NULL, &ptQualitySettings_t::denoiseEnabled, PT_QUALITY_RECONSTRUCTION },
	{ "r_ptDenoiseTAA", NULL, &ptQualitySettings_t::denoiseTAA, PT_QUALITY_RECONSTRUCTION },
	{ "r_ptDenoiseMotion", NULL, &ptQualitySettings_t::denoiseMotion, PT_QUALITY_RECONSTRUCTION },
	{ "r_ptDenoiseStrength", &ptQualitySettings_t::denoiseStrength, NULL, PT_QUALITY_RECONSTRUCTION },
#ifndef PT_PHYSICAL
	{ "r_ptIndirectProb", &ptQualitySettings_t::indirectProb, NULL, PT_QUALITY_TRANSPORT },
#endif
	{ "r_ptRussianRoulette", NULL, &ptQualitySettings_t::rrEnabled, PT_QUALITY_TRANSPORT },
	{ "r_ptRRMinBounces", NULL, &ptQualitySettings_t::rrMinBounces, PT_QUALITY_TRANSPORT },
	{ "r_ptRRSurvivalMin", &ptQualitySettings_t::rrSurvivalMin, NULL, PT_QUALITY_TRANSPORT },
	{ "r_ptEarlyTermThreshold", &ptQualitySettings_t::earlyTermThreshold, NULL, PT_QUALITY_TRANSPORT },
#ifndef PT_PHYSICAL
	{ "r_ptFireflyClamp", &ptQualitySettings_t::fireflyClamp, NULL, PT_QUALITY_TRANSPORT },
#endif
	{ "r_ptThroughputClamp", &ptQualitySettings_t::throughputClamp, NULL, PT_QUALITY_TRANSPORT },
	{ "r_ptAccumulation", NULL, &ptQualitySettings_t::accumulation, PT_QUALITY_HISTORY },
	{ "r_ptResetOnSceneChange", NULL, &ptQualitySettings_t::resetOnSceneChange, PT_QUALITY_HISTORY },
#ifdef PT_PHYSICAL
	{ "r_ptPhysicalFogSteps", NULL, &ptQualitySettings_t::physicalFogSteps, PT_QUALITY_INTEGRATION },
	{ "r_ptPhysicalDOF", NULL, &ptQualitySettings_t::physicalDOF, PT_QUALITY_RECONSTRUCTION },
#else
	{ "r_ptVolumetricSteps", NULL, &ptQualitySettings_t::volumetricSteps, PT_QUALITY_INTEGRATION },
#endif
};

static const int PT_QUALITY_CVAR_COUNT = sizeof( ptQualityCVarBindings ) / sizeof( ptQualityCVarBindings[0] );

enum ptQualityFamily_t {
	PT_QUALITY_LEGACY,
	PT_QUALITY_GAMEPLAY,
	PT_QUALITY_CINEMATIC
};

static ID_INLINE ptQualitySettings_t PT_MakeQualitySettings( ptQualityFamily_t family, int tier ) {
	assert( tier >= 0 && tier < 4 );

	struct budget_t {
		float scale;
		int	  spp, depth, lights;
		float strength;
		int	  volume;
	};

	// Named profiles are live budgets; long convergence belongs to capture sample targets.
	const budget_t gameplay[] = {
		{ 0.50f, 1, 2, 1, 1.50f, 4 },
		{ 0.58f, 1, 2, 1, 1.25f, 6 },
		{ 0.67f, 1, 2, 1, 1.00f, 8 },
		{ 0.75f, 1, 3, 1, 0.85f, 12 }
	};
	const budget_t cinematic[] = {
		{ 0.50f, 1, 2, 1, 1.50f, 6 },
		{ 0.58f, 1, 3, 1, 1.25f, 8 },
		{ 0.67f, 2, 3, 1, 1.00f, 12 },
		{ 0.75f, 2, 3, 2, 0.85f, 16 }
	};
	const budget_t	   &budget	 = family == PT_QUALITY_CINEMATIC ? cinematic[tier] : gameplay[tier];
	ptQualitySettings_t settings = {};
	settings.renderScale		 = budget.scale;
	settings.samplesPerPixel	 = budget.spp;
	settings.maxDepth			 = budget.depth;
	settings.maxLightSamples	 = budget.lights;
	settings.denoiseEnabled = settings.denoiseTAA = settings.denoiseMotion = 1;
	settings.denoiseStrength											   = budget.strength;
	settings.indirectProb												   = 1.0f;
	settings.rrEnabled													   = 1;
	settings.rrMinBounces												   = 2;
	settings.rrSurvivalMin												   = 0.1f;
	// Extra throughput roulette amplifies sparse-frame noise; ordinary RR bounds longer paths.
	settings.fireflyClamp		= family == PT_QUALITY_CINEMATIC ? 0.0f : ( tier < 2 ? 5.0f : 10.0f );
	settings.accumulation		= 1;
	settings.resetOnSceneChange = 1;
	settings.volumetricSteps	= budget.volume;
	// Thin-lens jitter invalidates surface history; DOF remains an explicit custom/capture choice.
	settings.physicalDOF	  = 0;
	settings.physicalFogSteps = settings.volumetricSteps;
	return settings;
}

struct ptQualityPreset_t {
	const char		   *name;
	ptQualitySettings_t settings;
	const char		   *customName;
};

static const ptQualityPreset_t ptQualityPresets[] = {
	{ "low", PT_MakeQualitySettings( PT_QUALITY_LEGACY, 0 ), "custom" },
	{ "med", PT_MakeQualitySettings( PT_QUALITY_LEGACY, 1 ), "custom" },
	{ "high", PT_MakeQualitySettings( PT_QUALITY_LEGACY, 2 ), "custom" },
	{ "ultra", PT_MakeQualitySettings( PT_QUALITY_LEGACY, 3 ), "custom" },
	{ "gameplay_low", PT_MakeQualitySettings( PT_QUALITY_GAMEPLAY, 0 ), "gameplay_custom" },
	{ "gameplay_med", PT_MakeQualitySettings( PT_QUALITY_GAMEPLAY, 1 ), "gameplay_custom" },
	{ "gameplay_high", PT_MakeQualitySettings( PT_QUALITY_GAMEPLAY, 2 ), "gameplay_custom" },
	{ "gameplay_ultra", PT_MakeQualitySettings( PT_QUALITY_GAMEPLAY, 3 ), "gameplay_custom" },
	{ "cinematic_low", PT_MakeQualitySettings( PT_QUALITY_CINEMATIC, 0 ), "cinematic_custom" },
	{ "cinematic_med", PT_MakeQualitySettings( PT_QUALITY_CINEMATIC, 1 ), "cinematic_custom" },
	{ "cinematic_high", PT_MakeQualitySettings( PT_QUALITY_CINEMATIC, 2 ), "cinematic_custom" },
	{ "cinematic_ultra", PT_MakeQualitySettings( PT_QUALITY_CINEMATIC, 3 ), "cinematic_custom" }
};

static const int PT_QUALITY_PRESET_COUNT = sizeof( ptQualityPresets ) / sizeof( ptQualityPresets[0] );

static const char *const ptCustomQualityPresets[]		= { "custom", "gameplay_custom", "cinematic_custom" };
static const int		 PT_CUSTOM_QUALITY_PRESET_COUNT = sizeof( ptCustomQualityPresets ) / sizeof( ptCustomQualityPresets[0] );

static ID_INLINE const char *PT_FindCustomQualityPreset( const char *name ) {
	if ( name ) {
		for ( int i = 0; i < PT_CUSTOM_QUALITY_PRESET_COUNT; i++ ) {
			if ( idStr::Icmp( name, ptCustomQualityPresets[i] ) == 0 ) {
				return ptCustomQualityPresets[i];
			}
		}
	}
	return NULL;
}

static ID_INLINE const ptQualityPreset_t *PT_FindQualityPreset( const char *name ) {
	if ( !name ) {
		return NULL;
	}
	for ( int i = 0; i < PT_QUALITY_PRESET_COUNT; i++ ) {
		if ( idStr::Icmp( name, ptQualityPresets[i].name ) == 0 ) {
			return &ptQualityPresets[i];
		}
	}
	return NULL;
}

static ID_INLINE int PT_QualityCaptureBatch( const char *name, int configuredSamples ) {
	// Named live profiles need not force one-sample offline dispatches; custom batching stays explicit.
	return PT_FindQualityPreset( name ) ? 8 : configuredSamples;
}

static ID_INLINE bool PT_QualitySettingsEqual( const ptQualitySettings_t &a, const ptQualitySettings_t &b ) {
	for ( int i = 0; i < PT_QUALITY_CVAR_COUNT; i++ ) {
		const ptQualityCVarBinding_t &binding = ptQualityCVarBindings[i];
		if ( binding.floatField && a.*binding.floatField != b.*binding.floatField ) {
			return false;
		}
		if ( binding.intField && a.*binding.intField != b.*binding.intField ) {
			return false;
		}
	}
	return true;
}

#endif /* !__PT_QUALITY_PRESET_H__ */
