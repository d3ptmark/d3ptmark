#include "sys/platform.h"
#include "framework/Common.h"
#include "framework/CVarSystem.h"
#include "renderer/tr_local.h"
#include "renderer_pt/pt_ui.h"
#include "renderer_pt/pt_live_telemetry.h"
#include "renderer_pt/pt_render.h"
#include "renderer_pt/pt_quality_preset.h"
#include "renderer_pt/pt_ui_controls.h"
#include "renderer_pt/pt_effects.h"
#include "renderer_pt/pt_physical.h"
#include "sys/sys_imgui.h"

#ifndef IMGUI_DISABLE

static const char	   *ptRequestedTab = NULL;
static idList<idCVar *> ptUIVariables;
static ptUIFilters_t	ptUIFilters;
static const char	   *ptUIUsage = "usage: r_ptUI [quality|effects|settings|telemetry"
#ifdef PT_PHYSICAL
							   "|physical"
#endif
							   "]";

static idLiveTelemetry	   *ptLiveTelemetry = NULL;
static ptTelemetryHistory_t ptLiveHistory;
static idStr				ptLiveTarget, ptLiveDevice, ptLiveApi;
static double				ptLiveNextDeviceCheck = 0;
static int					ptLiveDrawnGraphs	  = 0;
static unsigned int			ptLiveDrawnSequence	  = 0;

/*
========================
R_PT_ShutdownUI
========================
*/
void R_PT_ShutdownUI() {
	delete ptLiveTelemetry;
	ptLiveTelemetry = NULL;
	ptLiveHistory	= ptTelemetryHistory_t();
	ptLiveTarget.Clear();
	ptLiveNextDeviceCheck = 0;
	ptLiveDrawnGraphs	  = 0;
	ptLiveDrawnSequence	  = 0;
}

/*
========================
R_PT_UpdateUI
========================
*/
void R_PT_UpdateUI() {
	using namespace D3::ImGuiHooks;
	if ( !( GetOpenWindowsMask() & D3_ImGuiWin_PathTracer ) ) {
		if ( ptLiveTelemetry ) {
			R_PT_ShutdownUI();
		}
		return;
	}
	const double now = Sys_MillisecondsPrecise();
	if ( now < ptLiveNextDeviceCheck ) {
		return;
	}
	ptLiveNextDeviceCheck = now + 1000;
	// Backend queries are limited to once a second, never once per rendered frame.
	ptBackendDeviceInfo_t device	  = {};
	idCVar				 *draw		  = cvarSystem->Find( "r_ptDraw" );
	const bool			  pathTracing = draw && draw->GetBool() && RB_PT_GetBackend()
		&& RB_PT_GetBackend()->IsHealthy();
	ptGpuTelemetryTarget_t target;
	if ( pathTracing ) {
		if ( R_PT_GetDeviceInfo( device ) ) {
			target.name		= device.name;
			target.pciBusId = device.pciBusId;
			target.vendorId = device.vendorId ? device.vendorId : PT_GPU_VendorFromName( device.name );
		}
	} else {
		target.name		= glConfig.renderer_string ? glConfig.renderer_string : "";
		target.vendorId = PT_GPU_VendorFromName( idStr( glConfig.vendor_string ? glConfig.vendor_string : "" ) + " " + target.name );
	}
	idCVar	   *snapshot = cvarSystem->Find( "r_ptApplePowerSnapshot" );
	const char *path	 = snapshot ? snapshot->GetString() : "";
	const idStr api		 = pathTracing ? RB_PT_GetBackend()->Name() : "opengl";
	const idStr key		 = api + "|" + target.name + "|" + target.pciBusId
		+ idStr::Format( "|%u|", target.vendorId ) + path;
	if ( ptLiveTelemetry && ptLiveTarget == key ) {
		return;
	}
	R_PT_ShutdownUI();
	ptLiveNextDeviceCheck = now + 1000;
	ptLiveTarget		  = key;
	ptLiveDevice		  = target.name;
	ptLiveApi			  = api;
	ptLiveTelemetry		  = new idLiveTelemetry;
	const bool started	  = ptLiveTelemetry->Start( target, path );
	common->Printf( "[ptlive] %s: api=%s device=%s source=%s\n",
					started ? "sampling at 1 Hz" : "unavailable", api.c_str(), target.name.c_str(), ptLiveTelemetry->Info().source.c_str() );
}

static const char *const ptLiveLabels[PT_GPU_SENSOR_COUNT] = {
	"GPU temperature", "GPU power", "GPU active/core clock", "GPU memory clock",
	"GPU utilization", "GPU memory used", "GPU fan", "GPU clock limit reasons",
	"GPU power limit", "GPU fan speed", "CPU temperature", "CPU utilization (system-wide)", "CPU package power"
};
static const char *const ptLiveUnits[PT_GPU_SENSOR_COUNT] = {
	"C", "W", "MHz", "MHz", "%", "MiB", "%", "mask", "%", "RPM", "C", "%", "W"
};

/*
========================
PT_LiveValue
========================
*/
static double PT_LiveValue( int sensor, double value ) {
	return sensor == PT_GPU_MEMORY_USED_BYTES
		? value / ( 1024.0 * 1024.0 )
		: value;
}

/*
========================
PT_DrawSensorGraph
========================
*/
static void PT_DrawSensorGraph( int sensor, const ptLiveTelemetryInfo_t &info ) {
	ImGui::PushID( sensor );
	ImGui::TextUnformatted( ptLiveLabels[sensor] );
	if ( ImGui::IsItemHovered() && !info.provenance[sensor].IsEmpty() ) {
		ImGui::SetTooltip( "%s", info.provenance[sensor].c_str() );
	}
	const int							 count	= ptLiveHistory.count;
	const ptTelemetryHistory_t::entry_t *latest = count ? &ptLiveHistory.Get( count - 1 ) : NULL;
	if ( !latest || !latest->sample.valid[sensor] ) {
		const idStr reason = latest ? PT_TelemetrySensorReason( latest->sample.errors, (ptGpuSensor_t)sensor ) : "";
		ImGui::TextWrapped( "Unavailable: %s", reason.IsEmpty() ? "waiting for a valid sample (rate sensors need two readings)" : reason.c_str() );
	} else {
		ImGui::Text( "%.2f %s", PT_LiveValue( sensor, latest->sample.value[sensor] ), ptLiveUnits[sensor] );
	}
	float maximum = sensor == PT_GPU_UTILIZATION_PCT || sensor == PT_CPU_UTILIZATION_PCT ? 100.0f : 1.0f;
	for ( int i = 0; i < count; i++ ) {
		const auto &entry = ptLiveHistory.Get( i );
		if ( entry.sample.valid[sensor] ) {
			maximum = Max( maximum, (float)PT_LiveValue( sensor, entry.sample.value[sensor] ) );
		}
	}
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const ImVec2 size( Max( 1.0f, ImGui::GetContentRegionAvail().x ), 55 );
	ImGui::InvisibleButton( "history", size );
	ImDrawList *draw = ImGui::GetWindowDrawList();
	draw->AddRectFilled( origin, ImVec2( origin.x + size.x, origin.y + size.y ), ImGui::GetColorU32( ImGuiCol_FrameBg ) );
	// Use real elapsed times and never join across invalid samples.
	for ( int i = 0; latest && i < count; i++ ) {
		const auto &entry = ptLiveHistory.Get( i );
		if ( !entry.sample.valid[sensor] ) {
			continue;
		}
		const float	 x = origin.x + size.x * (float)( 1.0 + ( entry.seconds - latest->seconds ) / 120.0 );
		const float	 y = origin.y + size.y * ( 1.0f - (float)PT_LiveValue( sensor, entry.sample.value[sensor] ) / maximum );
		const ImVec2 point( x, y );
		if ( i && ptLiveHistory.Get( i - 1 ).sample.valid[sensor] ) {
			const auto	&previous = ptLiveHistory.Get( i - 1 );
			const ImVec2 from( origin.x + size.x * (float)( 1.0 + ( previous.seconds - latest->seconds ) / 120.0 ),
							   origin.y + size.y * ( 1.0f - (float)PT_LiveValue( sensor, previous.sample.value[sensor] ) / maximum ) );
			// A stalled read must not imply measurements during the missing interval.
			if ( entry.seconds - previous.seconds <= 2.5 && from.x >= origin.x ) {
				draw->AddLine( from, point, ImGui::GetColorU32( ImGuiCol_PlotLines ), 1.5f );
			}
		}
		if ( x >= origin.x ) {
			draw->AddCircleFilled( point, 1.5f, ImGui::GetColorU32( ImGuiCol_PlotLines ) );
		}
	}
	ImGui::TextDisabled( "120 s history | 0 - %.2f %s", maximum, ptLiveUnits[sensor] );
	ImGui::PopID();
}

/*
========================
PT_DrawTelemetryTab
========================
*/
static void PT_DrawTelemetryTab() {
	if ( !ptLiveTelemetry ) {
		ImGui::TextUnformatted( "Starting live telemetry..." );
		return;
	}
	ptLiveTelemetry->Read( ptLiveHistory );
	const auto &info = ptLiveTelemetry->Info();
	ImGui::TextWrapped( "%s: %s | %s", ptLiveApi.c_str(), ptLiveDevice.c_str(), info.source.c_str() );
	ImGui::TextWrapped( "Live sensors at ~1 Hz, no capture required. Hover labels for provenance. Missing samples are gaps, not zeros." );
	if ( !info.failure.IsEmpty() ) {
		ImGui::TextWrapped( "%s", info.failure.c_str() );
	}
	ptLiveDrawnGraphs = 0;
	if ( ImGui::BeginChild( "telemetry-history" ) ) {
		for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
			if ( info.offered[i] ) {
				PT_DrawSensorGraph( i, info );
				ptLiveDrawnGraphs++;
			}
		}
		if ( ImGui::CollapsingHeader( "Unavailable sensors", ImGuiTreeNodeFlags_DefaultOpen ) ) {
			for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
				if ( info.offered[i] ) {
					continue;
				}
				const idStr reason = PT_TelemetrySensorReason( info.unavailable, (ptGpuSensor_t)i );
				ImGui::TextWrapped( "%s: unavailable - %s", ptLiveLabels[i], reason.IsEmpty() ? "provider does not expose this sensor" : reason.c_str() );
			}
		}
	}
	ImGui::EndChild();
	ptLiveDrawnSequence = ptLiveHistory.sequence;
}

/*
========================
PT_TelemetryStatus_f
========================
*/
static void PT_TelemetryStatus_f( const idCmdArgs & ) {
	if ( !ptLiveTelemetry ) {
		common->Printf( "[ptlive] not running; open r_ptUI telemetry\n" );
		return;
	}
	ptLiveTelemetry->Read( ptLiveHistory );
	const auto &info = ptLiveTelemetry->Info();
	common->Printf( "[ptlive] api=%s device=%s source=%s samples=%u retained=%d capture=%d last_drawn_graphs=%d last_drawn_sequence=%u\n",
					ptLiveApi.c_str(), ptLiveDevice.c_str(), info.source.c_str(), ptLiveHistory.sequence, ptLiveHistory.count,
					RB_PT_IsCapturing(), ptLiveDrawnGraphs, ptLiveDrawnSequence );
	for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
		int valid = 0;
		for ( int j = 0; j < ptLiveHistory.count; j++ ) {
			if ( ptLiveHistory.Get( j ).sample.valid[i] ) {
				valid++;
			}
		}
		const auto *last	 = ptLiveHistory.count ? &ptLiveHistory.Get( ptLiveHistory.count - 1 ) : NULL;
		const bool	measured = last && last->sample.valid[i];
		const idStr reason	 = info.offered[i] && last ? PT_TelemetrySensorReason( last->sample.errors, (ptGpuSensor_t)i )
													   : PT_TelemetrySensorReason( info.unavailable, (ptGpuSensor_t)i );
		common->Printf( "[ptlive] %s valid=%d latest=%s%s%s reason=%s\n", ptGpuSensorColumns[i], valid,
						measured ? idStr::Format( "%.6f", last->sample.value[i] ).c_str() : "unavailable",
						measured ? " " : "", measured ? "(raw sensor units)" : "", reason.c_str() );
	}
	common->Printf( "[ptlive] provider_failure=%s\n", info.failure.c_str() );
}

/*
========================
PT_CollectUIVariable
========================
*/
static void PT_CollectUIVariable( const char *name ) {
	if ( idStr::Icmpn( name, "r_pt", 4 ) != 0 ) {
		return;
	}
	idCVar *var = cvarSystem->Find( name );
	if ( !var ) {
		common->Warning( "path tracer UI could not find registered CVar '%s'", name );
		return;
	}
	ptUIVariables.Append( var );
}

/*
========================
PT_RefreshUIVariables
========================
*/
static void PT_RefreshUIVariables() {
	ptUIVariables.Clear();
	cvarSystem->CommandCompletion( PT_CollectUIVariable );
	idCVar *highDPI = cvarSystem->Find( "r_windowHighDPI" );
	if ( highDPI ) {
		ptUIVariables.Append( highDPI );
	} else {
		common->Warning( "path tracer UI could not find r_windowHighDPI" );
	}
	ptUIVariables.Sort( []( idCVar *const *a, idCVar *const *b ) {
		return idStr::Icmp( ( *a )->GetName(), ( *b )->GetName() );
	} );
}

/*
========================
PT_DrawPreset
========================
*/
static void PT_DrawPreset( idCVar &var ) {
	if ( ImGui::BeginCombo( "##value", var.GetString() ) ) {
		for ( int i = 0; i < PT_QUALITY_PRESET_COUNT; i++ ) {
			const char *name = ptQualityPresets[i].name;
			if ( ImGui::Selectable( name, idStr::Icmp( name, var.GetString() ) == 0 ) ) {
				var.SetString( name );
			}
		}
		for ( int i = 0; i < PT_CUSTOM_QUALITY_PRESET_COUNT; i++ ) {
			const char *name = ptCustomQualityPresets[i];
			if ( ImGui::Selectable( name, idStr::Icmp( name, var.GetString() ) == 0 ) ) {
				var.SetString( name );
			}
		}
		ImGui::EndCombo();
	}
}

/*
========================
PT_DrawUIChoice
========================
*/
static void PT_DrawUIChoice( idCVar &var ) {
	const char *label	= PT_UIChoiceLabel( var.GetName(), var.GetInteger() );
	const idStr preview = label ? idStr( label ) : idStr::Format( "Unknown (%s)", var.GetString() );
	if ( ImGui::BeginCombo( "##value", preview.c_str() ) ) {
		for ( const ptUIChoice_t &choice : ptUIChoices ) {
			if ( idStr::Icmp( var.GetName(), choice.name ) != 0 ) {
				continue;
			}
			const bool selected = var.GetInteger() == choice.value;
			if ( ImGui::Selectable( choice.label, selected ) ) {
				var.SetInteger( choice.value );
			}
			if ( selected ) {
				ImGui::SetItemDefaultFocus();
			}
		}
		ImGui::EndCombo();
	}
}

/*
========================
PT_UIValue
========================
*/
static float PT_UIValue( const char *name ) {
	return cvarSystem->GetCVarFloat( name );
}

/*
========================
PT_UIVariableChanged
========================
*/
static bool PT_UIVariableChanged( const idCVar &var ) {
	const char *defaults = CVar_GetDefaultString( var );
	return !defaults || !PT_UIDefaultMatches( var.GetString(), defaults, var.GetFlags() );
}

/*
========================
R_PT_DrawCVarReset
========================
*/
bool R_PT_DrawCVarReset( idCVar &var ) {
	const char *defaults = CVar_GetDefaultString( var );
	bool		reset	 = false;
	ImGui::PushID( var.GetName() );
	ImGui::BeginDisabled( !PT_UICanReset( var.GetFlags(), defaults != NULL,
										  PT_UIVariableChanged( var ), RB_PT_IsCapturing() ) );
	if ( ImGui::SmallButton( "Reset" ) ) {
		var.SetString( NULL );
		reset = true;
	}
	if ( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) ) {
		ImGui::SetTooltip( "Default: %s", defaults ? defaults : "Unavailable" );
	}
	ImGui::EndDisabled();
	ImGui::PopID();
	return reset;
}

/*
========================
PT_UIVariableVisible
========================
*/
static bool PT_UIVariableVisible( const idCVar &var ) {
	return PT_UIVisible( ptUIFilters, var.GetName(), PT_UIInactiveReason( var.GetName(), PT_UIValue ) != NULL,
						 PT_UIVariableChanged( var ) );
}

/*
========================
PT_BeginControlsTable
========================
*/
static bool PT_BeginControlsTable( const char *name ) {
	if ( !ImGui::BeginTable( name, 4, ImGuiTableFlags_SizingStretchProp ) ) {
		return false;
	}
	ImGui::TableSetupColumn( "Setting", ImGuiTableColumnFlags_WidthStretch );
	ImGui::TableSetupColumn( "Value", ImGuiTableColumnFlags_WidthStretch );
	ImGui::TableSetupColumn( "Scope", ImGuiTableColumnFlags_WidthFixed, 78.0f );
	ImGui::TableSetupColumn( "Reset", ImGuiTableColumnFlags_WidthFixed, 40.0f );
	return true;
}

/*
========================
PT_DrawUIFilters
========================
*/
static void PT_DrawUIFilters() {
	ImGui::Checkbox( "Advanced", &ptUIFilters.advanced );
	if ( ImGui::IsItemHovered() ) {
		ImGui::SetTooltip( "Ray, history and hardware" );
	}
	ImGui::SameLine();
	ImGui::Checkbox( "Show inactive", &ptUIFilters.showInactive );
	if ( ImGui::IsItemHovered() ) {
		ImGui::SetTooltip( "Includes ignored controls" );
	}
	ImGui::SameLine();
	ImGui::Checkbox( "Changed only", &ptUIFilters.changedOnly );
	if ( ImGui::IsItemHovered() ) {
		ImGui::SetTooltip( "Compared with native defaults" );
	}
}

/*
========================
PT_DrawUIVariable
========================
*/
static void PT_DrawUIVariable( idCVar &var ) {
	if ( !PT_UIVariableVisible( var ) ) {
		return;
	}
	const char *defaults = CVar_GetDefaultString( var );
	const bool	changed	 = PT_UIVariableChanged( var );
	ImGui::PushID( var.GetName() );
	ImGui::TableNextRow();
	ImGui::TableSetColumnIndex( 0 );
	ImGui::Text( "%s%s", PT_UIControlLabel( var.GetName() ), changed ? " *" : "" );
	if ( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) ) {
		ImGui::SetTooltip( "%s\n%s\nDefault: %s", var.GetName(), var.GetDescription(), defaults ? defaults : "Unavailable" );
	}
	ImGui::TableSetColumnIndex( 1 );
	ImGui::SetNextItemWidth( -1 );
	const int flags = var.GetFlags();
	ImGui::BeginDisabled( ( flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 );
	if ( idStr::Icmp( var.GetName(), "r_ptPreset" ) == 0 ) {
		PT_DrawPreset( var );
	} else if ( PT_UIHasChoices( var.GetName() ) ) {
		PT_DrawUIChoice( var );
	} else if ( flags & CVAR_BOOL ) {
		bool value = var.GetBool();
		if ( ImGui::Checkbox( value ? "On###value" : "Off###value", &value ) ) {
			var.SetBool( value );
		}
	} else if ( flags & CVAR_INTEGER ) {
		int		   value   = var.GetInteger();
		const bool changed = var.GetMinValue() < var.GetMaxValue()
			? ImGui::SliderInt( "##value", &value, (int)var.GetMinValue(), (int)var.GetMaxValue(), "%d", ImGuiSliderFlags_AlwaysClamp )
			: ImGui::InputInt( "##value", &value );
		if ( changed ) {
			var.SetInteger( value );
		}
	} else if ( flags & CVAR_FLOAT ) {
		float	   value   = var.GetFloat();
		const bool changed = var.GetMinValue() < var.GetMaxValue()
			? ImGui::SliderFloat( "##value", &value, var.GetMinValue(), var.GetMaxValue(), "%.6g", ImGuiSliderFlags_AlwaysClamp )
			: ImGui::InputFloat( "##value", &value, 0, 0, "%.6g" );
		if ( changed ) {
			if ( !FLOAT_IS_NAN( value ) ) {
				var.SetFloat( value ); // also rejects infinities
			} else {
				common->Warning( "path tracer UI requires a finite value for '%s'", var.GetName() );
			}
		}
	} else if ( var.GetValueStrings() ) {
		if ( ImGui::BeginCombo( "##value", var.GetString() ) ) {
			for ( const char **value = var.GetValueStrings(); *value; value++ ) {
				if ( ImGui::Selectable( *value, idStr::Icmp( *value, var.GetString() ) == 0 ) ) {
					var.SetString( *value );
				}
			}
			ImGui::EndCombo();
		}
	} else {
		idList<char> value;
		value.SetNum( idStr::Length( var.GetString() ) + 512 );
		idStr::Copynz( value.Ptr(), var.GetString(), value.Num() );
		if ( ImGui::InputText( "##value", value.Ptr(), (size_t)value.Num(), ImGuiInputTextFlags_EnterReturnsTrue ) ) {
			var.SetString( value.Ptr() );
		}
	}
	if ( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) ) {
		ImGui::SetTooltip( "%s\n%s\nValue: %s\nDefault: %s", var.GetName(), var.GetDescription(), var.GetString(),
						   defaults ? defaults : "Unavailable" );
	}
	ImGui::EndDisabled();
	const char *reason = ( flags & CVAR_ROM ) ? "Read-only" : ( ( flags & CVAR_INIT ) ? "Startup only" : PT_UIInactiveReason( var.GetName(), PT_UIValue ) );
	if ( reason ) {
		ImGui::TextDisabled( "%s", reason );
	}
	ImGui::TableSetColumnIndex( 2 );
	const bool managed = PT_UIIsPresetControlled( var.GetName() );
	const bool profile = idStr::Icmp( var.GetName(), "r_ptPreset" ) == 0;
	ImGui::TextDisabled( "%s", managed ? "Preset" : ( profile ? "Profile" : "Independent" ) );
	if ( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) ) {
		ImGui::SetTooltip( "%s", managed ? "Changed by quality presets" : ( profile ? "Selects a quality preset" : "Kept when presets change" ) );
	}
	ImGui::TableSetColumnIndex( 3 );
	R_PT_DrawCVarReset( var );
	ImGui::PopID();
}

/*
========================
PT_DrawQualityGroup
========================
*/
static void PT_DrawQualityGroup( const char *title, ptQualityControlGroup_t group, bool expanded ) {
	bool visible = false;
	for ( const ptQualityCVarBinding_t &binding : ptQualityCVarBindings ) {
		idCVar *var = cvarSystem->Find( binding.name );
		if ( binding.group == group && var && PT_UIVariableVisible( *var ) ) {
			visible = true;
		}
	}
	if ( !visible ) {
		return;
	}
	if ( !ImGui::CollapsingHeader( title, expanded ? ImGuiTreeNodeFlags_DefaultOpen : 0 ) ) {
		return;
	}
	if ( PT_BeginControlsTable( title ) ) {
		for ( int i = 0; i < PT_QUALITY_CVAR_COUNT; i++ ) {
			const ptQualityCVarBinding_t &binding = ptQualityCVarBindings[i];
			if ( binding.group != group ) {
				continue;
			}
			idCVar *var = cvarSystem->Find( binding.name );
			if ( var ) {
				PT_DrawUIVariable( *var );
			} else {
				common->Warning( "path tracer UI could not find quality CVar '%s'", binding.name );
			}
		}
		ImGui::EndTable();
	}
}

/*
========================
PT_DrawQualityTab
========================
*/
static void PT_DrawQualityTab( bool capturing ) {
	PT_DrawUIFilters();
	ImGui::TextWrapped( "Live presets. Manual edits select Custom." );
	ImGui::TextWrapped( "Scene, exposure and hardware stay independent." );
	ImGui::Text( "Window: %g x %g | drawable: %d x %d pixels",
				 (double)glConfig.winWidth, (double)glConfig.winHeight, glConfig.vidWidth, glConfig.vidHeight );
	ImGui::TextWrapped( "Scale uses drawable pixels. High DPI needs vid_restart." );
	ImGui::TextWrapped( "GPU timings: r_ptDebug 1." );
	ImGui::BeginDisabled( capturing );
	if ( PT_BeginControlsTable( "quality" ) ) {
		const char *names[] = { "r_ptDraw", "r_ptMode", "r_ptPreset", "r_windowHighDPI" };
		for ( const char *name : names ) {
			idCVar *var = cvarSystem->Find( name );
			if ( var ) {
				PT_DrawUIVariable( *var );
			} else {
				common->Warning( "path tracer UI could not find quality CVar '%s'", name );
			}
		}
		ImGui::EndTable();
	}
	PT_DrawQualityGroup( "Sampling budget", PT_QUALITY_SAMPLING, true );
	PT_DrawQualityGroup( "Reconstruction", PT_QUALITY_RECONSTRUCTION, true );
#ifdef PT_PHYSICAL
	idCVar *dof = cvarSystem->Find( "r_ptPhysicalDOF" );
	if ( dof && dof->GetBool() ) {
		ImGui::TextWrapped( "DOF on: surface history disabled." );
	}
#endif
	idCVar *debug = cvarSystem->Find( "r_ptDenoiseDebug" );
	if ( debug && debug->GetInteger() != 0 ) {
		ImGui::TextDisabled( "Debug view active" );
		ImGui::SameLine();
		if ( ImGui::Button( "Beauty" ) ) {
			debug->SetInteger( 0 );
		}
	}
	if ( ptUIFilters.advanced && PT_BeginControlsTable( "diagnostics" ) ) {
		const char *names[] = { "r_ptDenoiseDebug", "r_ptDenoiseDebugSignal" };
		for ( const char *name : names ) {
			idCVar *var = cvarSystem->Find( name );
			if ( var ) {
				PT_DrawUIVariable( *var );
			} else {
				common->Warning( "path tracer UI could not find diagnostic CVar '%s'", name );
			}
		}
		ImGui::EndTable();
	}
	PT_DrawQualityGroup( "Advanced path termination", PT_QUALITY_TRANSPORT, false );
	PT_DrawQualityGroup( "Advanced history policy", PT_QUALITY_HISTORY, false );
	PT_DrawQualityGroup( "Volume integration", PT_QUALITY_INTEGRATION, false );
	ImGui::EndDisabled();
}

/*
========================
PT_DrawEffectsTab
========================
*/
static void PT_DrawEffectsTab( bool capturing ) {
	PT_DrawUIFilters();
	ImGui::TextWrapped( "Switches retain values. Zero strength stays inactive." );
	ImGui::BeginDisabled( capturing );
	int matches = 0;
	for ( int i = 0; i < PT_EFFECT_CONTROL_COUNT; i++ ) {
		const ptEffectControl_t &effect	  = ptEffectControls[i];
		idCVar					*toggle	  = cvarSystem->Find( effect.enabled );
		idCVar					*strength = cvarSystem->Find( effect.strength );
		idCVar					*density  = effect.density ? cvarSystem->Find( effect.density ) : NULL;
		if ( !toggle || !strength || ( effect.density && !density ) ) {
			common->Warning( "path tracer UI could not find controls for '%s'", effect.label );
			continue;
		}
		idList<idCVar *> parameters;
		if ( PT_UIVariableVisible( *toggle ) ) {
			parameters.Append( toggle );
		}
		for ( int p = 0; p < effect.parameterCount; p++ ) {
			idCVar *var = cvarSystem->Find( effect.parameters[p] );
			if ( !var ) {
				common->Warning( "path tracer UI could not find effect CVar '%s'", effect.parameters[p] );
			} else if ( PT_UIVariableVisible( *var ) ) {
				parameters.Append( var );
			}
		}
		if ( parameters.Num() == 0 ) {
			continue;
		}
		matches++;
		ImGui::PushID( effect.enabled );
		const bool	enabled = toggle->GetBool();
		const float amount = strength->GetFloat(), extinction = density ? density->GetFloat() : 1.0f;
		const bool	finite		= !FLOAT_IS_NAN( amount ) && !FLOAT_IS_NAN( extinction );
		const bool	contributes = PT_EffectContributes( enabled, amount, extinction );
		const char *state		= !enabled ? "OFF" : ( !finite ? "INVALID" : ( contributes ? "ON" : "INACTIVE" ) );
		const idStr heading		= idStr::Format( "%s: %s###effect", effect.label, state );
		if ( ImGui::CollapsingHeader( heading.c_str(), ImGuiTreeNodeFlags_DefaultOpen ) && PT_BeginControlsTable( "parameters" ) ) {
			for ( idCVar *var : parameters ) {
				PT_DrawUIVariable( *var );
			}
			ImGui::EndTable();
		}
		ImGui::PopID();
	}
	if ( !matches ) {
		ImGui::TextUnformatted( "No matches. Check filters." );
	}
	ImGui::EndDisabled();
}

/*
========================
PT_DrawSettingsTab
========================
*/
static void PT_DrawSettingsTab( bool capturing ) {
	static ImGuiTextFilter filter;
	PT_DrawUIFilters();
	filter.Draw( "Search" );
	ImGui::TextWrapped( "Hover: details. Ctrl-click: value. Enter: apply." );
	ImGui::TextWrapped( "Inactive values remain editable." );
	ImGui::BeginDisabled( capturing );
	if ( ImGui::BeginChild( "variables" ) ) {
		idList<idCVar *> groups[PT_UI_GROUP_COUNT];
		int				 matches = 0;
		for ( idCVar *var : ptUIVariables ) {
			if ( !PT_UIVariableVisible( *var ) ) {
				continue;
			}
			const ptUILabel_t *control	  = PT_UIControl( var->GetName() );
			const ptUIGroup_t  group	  = control ? control->group : PT_UI_OTHER;
			const idStr		   searchable = idStr( var->GetName() ) + " " + PT_UIControlLabel( var->GetName() )
				+ " " + var->GetDescription() + " " + ptUIGroups[group];
			if ( !filter.PassFilter( searchable.c_str() ) ) {
				continue;
			}
			groups[group].Append( var );
			matches++;
		}
		ImGui::TextDisabled( "%d / %d settings", matches, ptUIVariables.Num() );
		if ( !matches ) {
			ImGui::TextUnformatted( "No matches. Check filters." );
		}
		for ( int g = 0; g < PT_UI_GROUP_COUNT; g++ ) {
			if ( groups[g].Num() == 0 ) {
				continue;
			}
			if ( filter.IsActive() ) {
				ImGui::SetNextItemOpen( true, ImGuiCond_Always );
			}
			if ( !ImGui::CollapsingHeader( ptUIGroups[g], ImGuiTreeNodeFlags_DefaultOpen ) ) {
				continue;
			}
			if ( PT_BeginControlsTable( ptUIGroups[g] ) ) {
				for ( idCVar *var : groups[g] ) {
					PT_DrawUIVariable( *var );
				}
				ImGui::EndTable();
			}
		}
	}
	ImGui::EndChild();
	ImGui::EndDisabled();
}

/*
========================
PT_ResetUISettings
========================
*/
static bool PT_ResetUISettings() {
	PT_RefreshUIVariables();
	idCVar *highDPI = cvarSystem->Find( "r_windowHighDPI" );
	if ( !highDPI ) {
		common->Warning( "cannot reset PT settings: r_windowHighDPI is missing" );
		return false;
	}
	PT_UIResetDefaults( ptUIVariables.Ptr(), ptUIVariables.Num() );
	common->Printf( "PT UI defaults restored.\n" );
	return true;
}

/*
========================
PT_DrawResetSettings
========================
*/
static void PT_DrawResetSettings( bool capturing ) {
	ImGui::BeginDisabled( capturing );
	if ( ImGui::Button( "Reset to defaults##ptSettings" ) ) {
		ImGui::OpenPopup( "Reset all settings?" );
	}
	ImGui::EndDisabled();
	if ( ImGui::BeginPopupModal( "Reset all settings?", NULL, ImGuiWindowFlags_AlwaysAutoResize ) ) {
		ImGui::TextUnformatted( "PT controls + High DPI." );
		ImGui::TextUnformatted( "Material edits are kept." );
		ImGui::TextUnformatted( "High DPI may need vid_restart." );
		ImGui::BeginDisabled( capturing );
		if ( ImGui::Button( "Reset" ) && PT_ResetUISettings() ) {
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		if ( ImGui::Button( "Cancel" ) ) {
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}

/*
========================
PT_DrawLiveSummary
========================
*/
static void PT_DrawLiveSummary() {
	const ptUISummary_t summary = R_PT_GetUISummary();
	if ( summary.status != PT_UI_SUMMARY_READY ) {
		const char *status = "No frame";
		if ( summary.status == PT_UI_SUMMARY_RASTER ) {
			status = "OpenGL";
		} else if ( summary.status == PT_UI_SUMMARY_FAILED ) {
			status = "Render failed";
		} else if ( summary.status == PT_UI_SUMMARY_EMPTY ) {
			status = "Empty scene";
		}
		ImGui::TextDisabled( "PT: %s", status );
		return;
	}
	const char *mode = PT_UIChoiceLabel( "r_ptMode", summary.renderMode );
	ImGui::TextDisabled( "Last frame: %s / %s", summary.backendName, mode ? mode : "Unknown" );
	ImGui::Text( "Trace: %d x %d | %d spp", summary.traceWidth, summary.traceHeight, summary.samplesPerDispatch );
	const char *svgf = summary.svgf == PT_UI_SVGF_OFF ? "OFF" : ( summary.svgf == PT_UI_SVGF_DEBUG_FORCED ? "Debug" : "ON" );
	ImGui::Text( "SVGF: %s | TAA: %s", svgf, summary.finalTAA ? "ON" : "OFF" );
	if ( summary.capture ) {
		ImGui::TextDisabled( "Capture: %d new samples", summary.samplesThisFrame );
	}
	if ( summary.surfaceHistoryDisabledByDOF ) {
		ImGui::TextDisabled( "Surface history: OFF (DOF)" );
	}
	if ( !summary.controlsMatch ) {
		ImGui::TextDisabled( "Summary controls changed" );
	}
}

/*
========================
R_PT_DrawUI
========================
*/
void R_PT_DrawUI() {
	using namespace D3::ImGuiHooks;
	bool open = true;
	ImGui::SetNextWindowSize( ImVec2( 720, 650 ), ImGuiCond_FirstUseEver );
	if ( ptRequestedTab ) {
		ImGui::SetNextWindowCollapsed( false );
	}
	if ( ImGui::Begin( "Path Tracer", &open ) ) {
		const bool capturing = RB_PT_IsCapturing();
		if ( capturing ) {
			ImGui::TextWrapped( "Capture in progress: tuning is locked until capture completes or r_ptAbort." );
		}
		PT_DrawResetSettings( capturing );
		PT_DrawLiveSummary();
		if ( ImGui::BeginTabBar( "ptTabs" ) ) {
			if ( ImGui::BeginTabItem( "Quality", NULL, ptRequestedTab && idStr::Icmp( ptRequestedTab, "quality" ) == 0 ? ImGuiTabItemFlags_SetSelected : 0 ) ) {
				PT_DrawQualityTab( capturing );
				ImGui::EndTabItem();
			}
			if ( ImGui::BeginTabItem( "Effects", NULL, ptRequestedTab && idStr::Icmp( ptRequestedTab, "effects" ) == 0 ? ImGuiTabItemFlags_SetSelected : 0 ) ) {
				PT_DrawEffectsTab( capturing );
				ImGui::EndTabItem();
			}
#ifdef PT_PHYSICAL
			if ( ImGui::BeginTabItem( "Physical", NULL, ptRequestedTab && idStr::Icmp( ptRequestedTab, "physical" ) == 0 ? ImGuiTabItemFlags_SetSelected : 0 ) ) {
				R_PT_DrawPhysicalControls();
				ImGui::EndTabItem();
			}
#endif
			if ( ImGui::BeginTabItem( "All CVars", NULL, ptRequestedTab && idStr::Icmp( ptRequestedTab, "settings" ) == 0 ? ImGuiTabItemFlags_SetSelected : 0 ) ) {
				PT_DrawSettingsTab( capturing );
				ImGui::EndTabItem();
			}
			if ( ImGui::BeginTabItem( "Telemetry", NULL, ptRequestedTab && idStr::Icmp( ptRequestedTab, "telemetry" ) == 0 ? ImGuiTabItemFlags_SetSelected : 0 ) ) {
				PT_DrawTelemetryTab();
				ImGui::EndTabItem();
			}
			ptRequestedTab = NULL;
			ImGui::EndTabBar();
		}
	}
	ImGui::End();
	if ( !open ) {
		CloseWindow( D3_ImGuiWin_PathTracer );
	}
}

/*
========================
R_PT_OpenUI
========================
*/
void R_PT_OpenUI( const char *tab ) {
	using namespace D3::ImGuiHooks;
	const char *requested = NULL;
	if ( tab ) {
		if ( idStr::Icmp( tab, "quality" ) == 0 ) {
			requested = "quality";
		} else if ( idStr::Icmp( tab, "effects" ) == 0 ) {
			requested = "effects";
		} else if ( idStr::Icmp( tab, "settings" ) == 0 ) {
			requested = "settings";
		} else if ( idStr::Icmp( tab, "telemetry" ) == 0 ) {
			requested = "telemetry";
		}
#ifdef PT_PHYSICAL
		else if ( idStr::Icmp( tab, "physical" ) == 0 ) {
			requested = "physical";
		}
#endif
		else {
			common->Warning( "%s (unknown tab '%s')", ptUIUsage, tab );
			return;
		}
	}
	ptRequestedTab = requested;
	PT_RefreshUIVariables();
	OpenWindow( D3_ImGuiWin_PathTracer );
	R_PT_UpdateUI();
	common->Printf( "Path tracer UI opened%s%s (%d CVars)\n", tab ? ": " : "", tab ? tab : "", ptUIVariables.Num() );
}
#endif

#ifdef IMGUI_DISABLE
/*
========================
R_PT_ShutdownUI
========================
*/
void R_PT_ShutdownUI() {
}
#endif

/*
========================
PT_UI_f
========================
*/
static void PT_UI_f( const idCmdArgs &args ) {
	using namespace D3::ImGuiHooks;
	if ( !IsImguiEnabled() ) {
		common->Warning( "r_ptUI requires an initialized ImGui context (build with IMGUI=ON)" );
		return;
	}
#ifndef IMGUI_DISABLE
	const char *tab = args.Argc() == 2 ? args.Argv( 1 ) : NULL;
	if ( args.Argc() > 2 ) {
		common->Warning( "%s", ptUIUsage );
		return;
	}
	if ( !tab && ( GetOpenWindowsMask() & D3_ImGuiWin_PathTracer ) ) {
		CloseWindow( D3_ImGuiWin_PathTracer );
		common->Printf( "Path tracer UI closed\n" );
		return;
	}
	R_PT_OpenUI( tab );
#endif
}

/*
========================
R_PT_InitUI
========================
*/
void R_PT_InitUI() {
	cmdSystem->AddCommand( "r_ptUI", PT_UI_f, CMD_FL_RENDERER, "toggle path tracer controls, or open a quality/effects/settings/telemetry"
#ifdef PT_PHYSICAL
															   "/physical"
#endif
															   " tab" );
#ifndef IMGUI_DISABLE
	cmdSystem->AddCommand( "r_ptTelemetryStatus", PT_TelemetryStatus_f, CMD_FL_RENDERER, "print live graph history and per-sensor availability (open r_ptUI telemetry first)" );
#endif
}
