#include "sys/platform.h"

#ifdef PT_PHYSICAL

#include "framework/Common.h"
#include "framework/CmdSystem.h"
#include "renderer/tr_local.h"
#include "renderer_pt/pt_physical.h"
#include "renderer_pt/pt_effects.h"
#include "renderer_pt/pt_material_editor.h"
#include "renderer_pt/pt_render.h"
#include "renderer_pt/pt_ui.h"
#include "sys/sys_imgui.h"

extern idCVar r_ptDraw;
extern idCVar r_ptMode;
extern idCVar r_ptToneMapMode;
extern idCVar r_ptDenoise;
extern idCVar r_ptBloom;
extern idCVar r_ptBloomEnabled;
extern idCVar r_ptBloomThreshold;
extern idCVar r_ptBloomRadius;
extern idCVar r_ptLensFlare;
extern idCVar r_ptLensFlareEnabled;

static idCVar r_ptPhysicalMetersPerUnit( "r_ptPhysicalMetersPerUnit", "0.0254", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
										 "physical scale: meters per Doom unit (default assumes inches)", 0.001f, 1.0f );
static idCVar r_ptPhysicalLightLumens( "r_ptPhysicalLightLumens", "1500", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
									   "lumens represented by a unit-white engine light stage", 1.0f, 1000000.0f );
static idCVar r_ptPhysicalSunLux( "r_ptPhysicalSunLux", "50000", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
								  "illuminance in lux represented by a unit-white directional light", 1.0f, 150000.0f );
static idCVar r_ptPhysicalEmissionNits( "r_ptPhysicalEmissionNits", "100", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
										"cd/m^2 represented by unit-white material emission", 0.0f, 100000.0f );
static idCVar r_ptPhysicalIor( "r_ptPhysicalIor", "1.5", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
							   "opaque dielectric index of refraction; legacy specular RGB is not F0", 1.01f, 2.5f );
static idCVar r_ptPhysicalRoughnessScale( "r_ptPhysicalRoughnessScale", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
										  "scale for approximate roughness derived from legacy specular maps", 0.1f, 2.0f );
static idCVar r_ptPhysicalISO( "r_ptPhysicalISO", "800", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
							   "photographic ISO sensitivity", 25.0f, 25600.0f );
static idCVar r_ptPhysicalShutter( "r_ptPhysicalShutter", "0.03333333", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
								   "shutter time in seconds, exposure only (no motion blur)", 0.000125f, 30.0f );
static idCVar r_ptPhysicalFNumber( "r_ptPhysicalFNumber", "2.8", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
								   "lens f-number for exposure and depth of field", 1.0f, 32.0f );
static idCVar r_ptPhysicalExposureCompensation( "r_ptPhysicalExposureCompensation", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
												"photographic exposure compensation in stops", -10.0f, 10.0f );
static idCVar r_ptPhysicalFocalLength( "r_ptPhysicalFocalLength", "35", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
									   "lens focal length in millimeters; determines horizontal field of view", 10.0f, 200.0f );
static idCVar r_ptPhysicalSensorWidth( "r_ptPhysicalSensorWidth", "36", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
									   "sensor width in millimeters; sensor height follows the viewport aspect", 8.0f, 70.0f );
static idCVar r_ptPhysicalFocusDistance( "r_ptPhysicalFocusDistance", "3", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
										 "focus plane distance in meters along camera forward", 0.25f, 1000.0f );
static idCVar r_ptPhysicalDOF( "r_ptPhysicalDOF", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
							   "thin-lens depth of field (off preserves exposure and temporal denoising; on is a custom/capture choice)" );
static idCVar r_ptPhysicalFogEnabled( "r_ptPhysicalFogEnabled", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
									  "enable physical fog independently of its configured extinction density" );
static idCVar r_ptPhysicalFogDensity( "r_ptPhysicalFogDensity", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
									  "physical fog extinction per meter; r_ptPhysicalFogEnabled is the on/off switch (zero contributes nothing)", 0.0f, 10.0f );
static idCVar r_ptPhysicalFogAlbedo( "r_ptPhysicalFogAlbedo", "0.9", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
									 "physical fog scattering/extinction ratio", 0.0f, 1.0f );
static idCVar r_ptPhysicalFogAnisotropy( "r_ptPhysicalFogAnisotropy", "0.3", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
										 "physical fog Henyey-Greenstein anisotropy", -0.95f, 0.95f );
static idCVar r_ptPhysicalFogRadius( "r_ptPhysicalFogRadius", "30", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT,
									 "radius in meters of the camera-centered physical fog volume", 0.1f, 1000.0f );
static idCVar r_ptPhysicalFogSteps( "r_ptPhysicalFogSteps", "6", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER,
									"stratified physical single-scattering integration steps per segment", 1, 128 );

/*
========================
R_PT_InitPhysical
========================
*/
void R_PT_InitPhysical() {
	R_PT_InitMaterialEditor();
	common->Printf( "PT_PHYSICAL: experimental photometric lighting and photographic camera enabled; r_ptUI physical opens controls\n" );
}

/*
========================
R_PT_PhysicalCamera
========================
*/
void R_PT_PhysicalCamera( viewDef_t *view ) {
	R_PT_UpdateMaterialPick( view );
	if ( view->isSubview || !r_ptDraw.GetBool() || r_ptMode.GetInteger() != PT_MODE_PATHTRACE ) {
		return;
	}
	const float width  = view->viewport.x2 + 1 - view->viewport.x1;
	const float height = view->viewport.y2 + 1 - view->viewport.y1;
	if ( width <= 0.0f || height <= 0.0f ) {
		return;
	}
	const float sensorWidth = r_ptPhysicalSensorWidth.GetFloat();
	const float focalLength = r_ptPhysicalFocalLength.GetFloat();
	view->renderView.fov_x	= PT_PhysicalFov( sensorWidth, focalLength );
	view->renderView.fov_y	= PT_PhysicalFov( sensorWidth * height / width, focalLength );
}

/*
========================
R_PT_PhysicalParams
========================
*/
void R_PT_PhysicalParams( ptRenderParams_t &p ) {
	if ( p.renderMode != PT_MODE_PATHTRACE ) {
		return;
	}
	p.physicalMetersPerUnit	 = r_ptPhysicalMetersPerUnit.GetFloat();
	p.physicalLightLumens	 = r_ptPhysicalLightLumens.GetFloat();
	p.physicalSunLux		 = r_ptPhysicalSunLux.GetFloat();
	p.physicalIor			 = r_ptPhysicalIor.GetFloat();
	p.physicalRoughnessScale = r_ptPhysicalRoughnessScale.GetFloat();
	p.physicalApertureRadius = r_ptPhysicalDOF.GetBool()
		? PT_PhysicalApertureRadius( r_ptPhysicalFocalLength.GetFloat(), r_ptPhysicalFNumber.GetFloat(), p.physicalMetersPerUnit )
		: 0.0f;
	p.physicalFocusDistance	 = r_ptPhysicalFocusDistance.GetFloat() / p.physicalMetersPerUnit;
	p.exposure				 = PT_PhysicalExposure( r_ptPhysicalFNumber.GetFloat(), r_ptPhysicalShutter.GetFloat(),
													r_ptPhysicalISO.GetFloat(), r_ptPhysicalExposureCompensation.GetFloat() );
	p.emissionBoost			 = r_ptPhysicalEmissionNits.GetFloat();
	p.specularBoost			 = 1.0f;
	p.softShadowScale		 = 0.0f;
	p.fireflyClamp			 = 0.0f;
	p.indirectProb			 = 0.0f;
	p.volDensity			 = 0.0f;
	p.physicalFogDensity	 = PT_EffectStrength( r_ptPhysicalFogEnabled.GetBool(), r_ptPhysicalFogDensity.GetFloat() );
	p.physicalFogAlbedo		 = r_ptPhysicalFogAlbedo.GetFloat();
	p.physicalFogAnisotropy	 = r_ptPhysicalFogAnisotropy.GetFloat();
	p.physicalFogRadius		 = r_ptPhysicalFogRadius.GetFloat() / p.physicalMetersPerUnit;
	p.physicalFogSteps		 = r_ptPhysicalFogSteps.GetInteger();
}

/*
========================
PT_PhysicalSlider
========================
*/
static void PT_PhysicalSlider( const char *label, idCVar &var, float minimum, float maximum, const char *format,
							   bool logarithmic = false, bool editable = true ) {
	ImGui::BeginDisabled( !editable );
	float value = var.GetFloat();
	if ( ImGui::SliderFloat( label, &value, minimum, maximum, format,
							 ImGuiSliderFlags_AlwaysClamp | ( logarithmic ? ImGuiSliderFlags_Logarithmic : 0 ) ) ) {
		var.SetFloat( value );
	}
	if ( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) ) {
		ImGui::SetTooltip( "%s\n%s", var.GetName(), var.GetDescription() );
	}
	// Reset stays available when the effect is off.
	ImGui::EndDisabled();
	ImGui::SameLine();
	R_PT_DrawCVarReset( var );
}

/*
========================
PT_PhysicalCheckbox
========================
*/
static bool PT_PhysicalCheckbox( const char *label, idCVar &var ) {
	bool enabled = var.GetBool();
	if ( ImGui::Checkbox( label, &enabled ) ) {
		var.SetBool( enabled );
	}
	if ( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) ) {
		ImGui::SetTooltip( "%s\n%s", var.GetName(), var.GetDescription() );
	}
	ImGui::SameLine();
	R_PT_DrawCVarReset( var );
	return var.GetBool();
}

/*
========================
PT_PhysicalEffectToggle
========================
*/
static bool PT_PhysicalEffectToggle( const char *label, idCVar &var, float strength ) {
	const bool enabled = PT_PhysicalCheckbox( label, var );
	if ( enabled && FLOAT_IS_NAN( strength ) ) {
		ImGui::TextDisabled( "Invalid: nonfinite value" );
	} else if ( enabled && !PT_EffectContributes( enabled, strength ) ) {
		ImGui::TextDisabled( "Inactive: zero strength/density" );
	}
	return enabled;
}

/*
========================
R_PT_DrawPhysicalControls
========================
*/
void R_PT_DrawPhysicalControls() {
	ImGui::PushItemWidth( ImGui::GetContentRegionAvail().x * 0.5f );
	ImGui::TextWrapped( "PT_PHYSICAL is a build-time model. Global controls are archived CVars; material previews require explicit Save." );
	ImGui::BeginDisabled( RB_PT_IsCapturing() );
	if ( !r_ptDraw.GetBool() || r_ptMode.GetInteger() != PT_MODE_PATHTRACE ) {
		ImGui::TextWrapped( "Select path tracing to preview these settings." );
		if ( ImGui::Button( "Use physical path tracing" ) ) {
			r_ptDraw.SetBool( true );
			r_ptMode.SetInteger( PT_MODE_PATHTRACE );
		}
	}
	R_PT_DrawMaterialEditor();
	if ( ImGui::CollapsingHeader( "Photographic camera", ImGuiTreeNodeFlags_DefaultOpen ) ) {
		PT_PhysicalSlider( "ISO", r_ptPhysicalISO, 25, 25600, "%.0f", true );
		PT_PhysicalSlider( "Shutter (seconds)", r_ptPhysicalShutter, 0.000125f, 30, "%.5f s", true );
		PT_PhysicalSlider( "Aperture", r_ptPhysicalFNumber, 1, 32, "f/%.1f", true );
		PT_PhysicalSlider( "Compensation", r_ptPhysicalExposureCompensation, -10, 10, "%+.2f EV" );
		PT_PhysicalSlider( "Focal length", r_ptPhysicalFocalLength, 10, 200, "%.1f mm" );
		PT_PhysicalSlider( "Sensor width", r_ptPhysicalSensorWidth, 8, 70, "%.1f mm" );
		const bool dof = PT_PhysicalCheckbox( "Depth of field", r_ptPhysicalDOF );
		PT_PhysicalSlider( "Focus distance", r_ptPhysicalFocusDistance, 0.25f, 1000, "%.2f m", true );
		if ( !dof ) {
			ImGui::TextDisabled( "Inactive: DOF off" );
		}
		ImGui::Text( "EV100: %.2f   horizontal FOV: %.1f degrees",
					 PT_PhysicalEV100( r_ptPhysicalFNumber.GetFloat(), r_ptPhysicalShutter.GetFloat(), r_ptPhysicalISO.GetFloat() ),
					 PT_PhysicalFov( r_ptPhysicalSensorWidth.GetFloat(), r_ptPhysicalFocalLength.GetFloat() ) );
		ImGui::TextWrapped( "Shutter controls exposure, not motion blur. Lens blur converges progressively; real-time temporal denoising is disabled with DOF." );
	}
	if ( ImGui::CollapsingHeader( "Asset calibration", ImGuiTreeNodeFlags_DefaultOpen ) ) {
		PT_PhysicalSlider( "Light flux", r_ptPhysicalLightLumens, 1, 1000000, "%.0f lm", true );
		PT_PhysicalSlider( "Directional illuminance", r_ptPhysicalSunLux, 1, 150000, "%.0f lux", true );
		PT_PhysicalSlider( "Emissive luminance", r_ptPhysicalEmissionNits, 0, 100000, "%.1f cd/m^2", true );
		PT_PhysicalSlider( "World scale", r_ptPhysicalMetersPerUnit, 0.001f, 1, "%.4f m/unit", true );
		PT_PhysicalSlider( "Dielectric IOR", r_ptPhysicalIor, 1.01f, 2.5f, "%.2f" );
		PT_PhysicalSlider( "Roughness scale", r_ptPhysicalRoughnessScale, 0.1f, 2, "%.2f" );
		ImGui::TextWrapped( "Doom 3 assets are not measured PBR data. Specular maps approximate roughness, not metalness. Legacy light volumes, boosts, firefly clamps and volumetrics are not used." );
	}
	int toneMap = r_ptToneMapMode.GetInteger();
	if ( ImGui::CollapsingHeader( "Atmosphere and lens effects", ImGuiTreeNodeFlags_DefaultOpen ) ) {
		const bool bloom	  = PT_PhysicalEffectToggle( "Enable bloom", r_ptBloomEnabled, r_ptBloom.GetFloat() );
		const bool highlights = bloom || r_ptLensFlareEnabled.GetBool();
		PT_PhysicalSlider( "Bloom", r_ptBloom, 0, 1, "%.3f", false, bloom );
		PT_PhysicalSlider( "Highlight threshold", r_ptBloomThreshold, 0.01f, 100, "%.2f", true, highlights );
		PT_PhysicalSlider( "Bloom radius / height", r_ptBloomRadius, 0.001f, 0.1f, "%.3f", true, highlights );
		const bool flare = PT_PhysicalEffectToggle( "Enable lens ghosts", r_ptLensFlareEnabled, r_ptLensFlare.GetFloat() );
		PT_PhysicalSlider( "Lens ghosts", r_ptLensFlare, 0, 1, "%.3f", false, flare );
		const bool fog = PT_PhysicalEffectToggle( "Enable fog", r_ptPhysicalFogEnabled, r_ptPhysicalFogDensity.GetFloat() );
		PT_PhysicalSlider( "Fog extinction", r_ptPhysicalFogDensity, 0, 1, "%.4f /m", false, fog );
		PT_PhysicalSlider( "Fog scattering albedo", r_ptPhysicalFogAlbedo, 0, 1, "%.2f", false, fog );
		PT_PhysicalSlider( "Fog anisotropy", r_ptPhysicalFogAnisotropy, -0.95f, 0.95f, "%.2f", false, fog );
		PT_PhysicalSlider( "Fog sphere radius", r_ptPhysicalFogRadius, 0.1f, 1000, "%.1f m", true, fog );
		int steps = r_ptPhysicalFogSteps.GetInteger();
		ImGui::BeginDisabled( !fog );
		if ( ImGui::SliderInt( "Fog integration steps", &steps, 1, 128 ) ) {
			r_ptPhysicalFogSteps.SetInteger( steps );
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		R_PT_DrawCVarReset( r_ptPhysicalFogSteps );
		ImGui::TextWrapped( "Fog is a bounded camera-centered homogeneous volume with shadowed single scattering, not multiple scattering. Lens ghosts are an artistic screen-space approximation. Toggles default on for saved-config compatibility; zero default strengths/density contribute nothing." );
	}
	if ( ImGui::Combo( "Tone mapping", &toneMap, "Reinhard\0ACES\0Uncharted 2\0" ) ) {
		r_ptToneMapMode.SetInteger( toneMap );
	}
	ImGui::SameLine();
	R_PT_DrawCVarReset( r_ptToneMapMode );
	PT_PhysicalCheckbox( "Denoise", r_ptDenoise );
	ImGui::EndDisabled();
	ImGui::PopItemWidth();
}

#endif
