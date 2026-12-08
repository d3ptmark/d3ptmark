#ifndef __PT_EFFECTS_H__
#define __PT_EFFECTS_H__

#include <stddef.h>

struct ptEffectControl_t {
	const char		  *label;
	const char		  *enabled;
	const char		  *strength;
	const char		  *density;
	const char *const *parameters;
	int				   parameterCount;
};

static const char *const ptSkyParameters[] = {
	"r_ptSkyIntensity", "r_ptSkyColorZenithR", "r_ptSkyColorZenithG", "r_ptSkyColorZenithB",
	"r_ptSkyColorHorizonR", "r_ptSkyColorHorizonG", "r_ptSkyColorHorizonB",
	"r_ptSkyColorGroundR", "r_ptSkyColorGroundG", "r_ptSkyColorGroundB"
};
static const char *const ptBloomParameters[] = { "r_ptBloom", "r_ptBloomThreshold", "r_ptBloomRadius" };
static const char *const ptFlareParameters[] = { "r_ptLensFlare", "r_ptBloomThreshold", "r_ptBloomRadius" };
#ifdef PT_PHYSICAL
static const char *const ptMediumParameters[] = {
	"r_ptPhysicalFogDensity", "r_ptPhysicalFogAlbedo", "r_ptPhysicalFogAnisotropy",
	"r_ptPhysicalFogRadius", "r_ptPhysicalFogSteps"
};
#else
static const char *const ptMediumParameters[] = {
	"r_ptVolumetric", "r_ptVolumetricDensity", "r_ptVolumetricSteps",
	"r_ptVolumetricAnisotropy", "r_ptVolFalloff", "r_ptVolMaxDist"
};
#endif

static const ptEffectControl_t ptEffectControls[] = {
	{ "Sky", "r_ptSkyEnabled", "r_ptSkyIntensity", NULL, ptSkyParameters, sizeof( ptSkyParameters ) / sizeof( ptSkyParameters[0] ) },
	{ "Bloom", "r_ptBloomEnabled", "r_ptBloom", NULL, ptBloomParameters, sizeof( ptBloomParameters ) / sizeof( ptBloomParameters[0] ) },
	{ "Lens flare", "r_ptLensFlareEnabled", "r_ptLensFlare", NULL, ptFlareParameters, sizeof( ptFlareParameters ) / sizeof( ptFlareParameters[0] ) },
#ifdef PT_PHYSICAL
	{ "Physical fog", "r_ptPhysicalFogEnabled", "r_ptPhysicalFogDensity", NULL, ptMediumParameters, sizeof( ptMediumParameters ) / sizeof( ptMediumParameters[0] ) }
#else
	{ "Volume", "r_ptVolumetricEnabled", "r_ptVolumetric", "r_ptVolumetricDensity", ptMediumParameters, sizeof( ptMediumParameters ) / sizeof( ptMediumParameters[0] ) }
#endif
};

static const int PT_EFFECT_CONTROL_COUNT = sizeof( ptEffectControls ) / sizeof( ptEffectControls[0] );

static inline float PT_EffectStrength( bool enabled, float strength ) {
	return enabled ? strength : 0.0f;
}

static inline bool PT_EffectContributes( bool enabled, float strength, float density = 1.0f ) {
	return enabled && strength > 0.0f && density > 0.0f;
}

#endif
