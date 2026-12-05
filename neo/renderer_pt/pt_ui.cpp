// STL headers must come before idlib: idlib/Str.h redefines snprintf/vsnprintf
// (use_idStr_snPrintf), which breaks the using-declarations in MSVC's <cstdio>.

#include "sys/platform.h"
#include "framework/Common.h"
#include "framework/CVarSystem.h"
#include "renderer/tr_local.h"
#include "renderer_pt/pt_ui.h"
#include "renderer_pt/pt_live_telemetry.h"
#include "renderer_pt/pt_render.h"
#include "renderer_pt/pt_quality_preset.h"
#include "renderer_pt/pt_physical.h"
#include "sys/sys_imgui.h"

#ifndef IMGUI_DISABLE

static const char *ptRequestedTab = NULL;
static idList<idCVar *> ptUIVariables;
static const char *ptUIUsage = "usage: r_ptUI [quality|settings|telemetry"
#ifdef PT_PHYSICAL
	"|physical"
#endif
	"]";

static idLiveTelemetry *ptLiveTelemetry = NULL;
static ptTelemetryHistory_t ptLiveHistory;
static idStr ptLiveTarget, ptLiveDevice, ptLiveApi;
static double ptLiveNextDeviceCheck = 0;
static int ptLiveDrawnGraphs = 0;
static unsigned int ptLiveDrawnSequence = 0;

void R_PT_ShutdownUI() {
	delete ptLiveTelemetry;
	ptLiveTelemetry = NULL;
	ptLiveHistory = ptTelemetryHistory_t();
	ptLiveTarget.Clear();
	ptLiveNextDeviceCheck = 0;
	ptLiveDrawnGraphs = 0;
	ptLiveDrawnSequence = 0;
}

void R_PT_UpdateUI() {
	using namespace D3::ImGuiHooks;
	if ( !( GetOpenWindowsMask() & D3_ImGuiWin_PathTracer ) ) {
		if ( ptLiveTelemetry ) R_PT_ShutdownUI();
		return;
	}
	const double now = Sys_MillisecondsPrecise();
	if ( now < ptLiveNextDeviceCheck ) return;
	ptLiveNextDeviceCheck = now + 1000;
	// Backend queries are limited to once a second, never once per rendered frame.
	ptBackendDeviceInfo_t device = {};
	idCVar *draw = cvarSystem->Find( "r_ptDraw" );
	const bool pathTracing = draw && draw->GetBool() && RB_PT_GetBackend()
		&& RB_PT_GetBackend()->IsHealthy();
	ptGpuTelemetryTarget_t target;
	if ( pathTracing ) {
		if ( R_PT_GetDeviceInfo( device ) ) {
			target.name = device.name;
			target.pciBusId = device.pciBusId;
			target.vendorId = device.vendorId ? device.vendorId : PT_GPU_VendorFromName( device.name );
		}
	} else {
		target.name = glConfig.renderer_string ? glConfig.renderer_string : "";
		target.vendorId = PT_GPU_VendorFromName( idStr( glConfig.vendor_string ? glConfig.vendor_string : "" ) + " " + target.name );
	}
	idCVar *snapshot = cvarSystem->Find( "r_ptApplePowerSnapshot" );
	const char *path = snapshot ? snapshot->GetString() : "";
	const idStr api = pathTracing ? RB_PT_GetBackend()->Name() : "opengl";
	const idStr key = api + "|" + target.name + "|" + target.pciBusId
		+ idStr::Format( "|%u|", target.vendorId ) + path;
	if ( ptLiveTelemetry && ptLiveTarget == key ) return;
	R_PT_ShutdownUI();
	ptLiveNextDeviceCheck = now + 1000;
	ptLiveTarget = key;
	ptLiveDevice = target.name;
	ptLiveApi = api;
	ptLiveTelemetry = new idLiveTelemetry;
	const bool started = ptLiveTelemetry->Start( target, path );
	common->Printf( "[ptlive] %s: api=%s device=%s source=%s\n",
		started ? "sampling at 1 Hz" : "unavailable", api.c_str(), target.name.c_str(), ptLiveTelemetry->Info().source.c_str() );
}

static const char *const ptLiveLabels[PT_GPU_SENSOR_COUNT] = {
	"GPU temperature", "GPU power", "GPU active/core clock", "GPU memory clock",
	"GPU utilization", "GPU resident memory", "GPU fan", "GPU clock limit reasons",
	"GPU power limit", "GPU fan speed", "CPU temperature", "CPU utilization (system-wide)", "CPU package power",
	"GPU driver system memory allocated", "GPU driver system memory in use", "GPU driver system memory in use (driver)"
};
static const char *const ptLiveUnits[PT_GPU_SENSOR_COUNT] = {
	"C", "W", "MHz", "MHz", "%", "MiB", "%", "mask", "%", "RPM", "C", "%", "W", "MiB", "MiB", "MiB"
};
static double PT_LiveValue( int sensor, double value ) {
	return sensor == PT_GPU_MEMORY_USED_BYTES || sensor >= PT_GPU_SYSTEM_MEMORY_ALLOCATED_BYTES
		? value / ( 1024.0 * 1024.0 ) : value;
}

static void PT_DrawSensorGraph( int sensor, const ptLiveTelemetryInfo_t &info ) {
	ImGui::PushID( sensor );
	ImGui::TextUnformatted( ptLiveLabels[sensor] );
	if ( ImGui::IsItemHovered() && !info.provenance[sensor].IsEmpty() ) {
		ImGui::SetTooltip( "%s", info.provenance[sensor].c_str() );
	}
	const int count = ptLiveHistory.count;
	const ptTelemetryHistory_t::entry_t *latest = count ? &ptLiveHistory.Get( count - 1 ) : NULL;
	if ( !latest || !latest->sample.valid[sensor] ) {
		const idStr reason = latest ? PT_TelemetrySensorReason( latest->sample.errors, (ptGpuSensor_t)sensor ) : "";
		ImGui::TextWrapped( "Unavailable: %s", reason.IsEmpty() ? "waiting for a valid sample (rate sensors need two readings)" : reason.c_str() );
	} else ImGui::Text( "%.2f %s", PT_LiveValue( sensor, latest->sample.value[sensor] ), ptLiveUnits[sensor] );
	float maximum = sensor == PT_GPU_UTILIZATION_PCT || sensor == PT_CPU_UTILIZATION_PCT ? 100.0f : 1.0f;
	for ( int i = 0; i < count; i++ ) {
		const auto &entry = ptLiveHistory.Get( i );
		if ( entry.sample.valid[sensor] ) maximum = Max( maximum, (float)PT_LiveValue( sensor, entry.sample.value[sensor] ) );
	}
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const ImVec2 size( Max( 1.0f, ImGui::GetContentRegionAvail().x ), 55 );
	ImGui::InvisibleButton( "history", size );
	ImDrawList *draw = ImGui::GetWindowDrawList();
	draw->AddRectFilled( origin, ImVec2( origin.x + size.x, origin.y + size.y ), ImGui::GetColorU32( ImGuiCol_FrameBg ) );
	// Use real elapsed times and never join across invalid samples.
	for ( int i = 0; latest && i < count; i++ ) {
		const auto &entry = ptLiveHistory.Get( i );
		if ( !entry.sample.valid[sensor] ) continue;
		const float x = origin.x + size.x * (float)( 1.0 + ( entry.seconds - latest->seconds ) / 120.0 );
		const float y = origin.y + size.y * ( 1.0f - (float)PT_LiveValue( sensor, entry.sample.value[sensor] ) / maximum );
		const ImVec2 point( x, y );
		if ( i && ptLiveHistory.Get( i - 1 ).sample.valid[sensor] ) {
			const auto &previous = ptLiveHistory.Get( i - 1 );
			const ImVec2 from( origin.x + size.x * (float)( 1.0 + ( previous.seconds - latest->seconds ) / 120.0 ),
				origin.y + size.y * ( 1.0f - (float)PT_LiveValue( sensor, previous.sample.value[sensor] ) / maximum ) );
			// A stalled read must not imply measurements during the missing interval.
			if ( entry.seconds - previous.seconds <= 2.5 && from.x >= origin.x ) draw->AddLine( from, point, ImGui::GetColorU32( ImGuiCol_PlotLines ), 1.5f );
		}
		if ( x >= origin.x ) draw->AddCircleFilled( point, 1.5f, ImGui::GetColorU32( ImGuiCol_PlotLines ) );
	}
	ImGui::TextDisabled( "120 s history | 0 - %.2f %s", maximum, ptLiveUnits[sensor] );
	ImGui::PopID();
}

static void PT_DrawTelemetryTab() {
	if ( !ptLiveTelemetry ) { ImGui::TextUnformatted( "Starting live telemetry..." ); return; }
	ptLiveTelemetry->Read( ptLiveHistory );
	const auto &info = ptLiveTelemetry->Info();
	ImGui::TextWrapped( "%s: %s | %s", ptLiveApi.c_str(), ptLiveDevice.c_str(), info.source.c_str() );
	ImGui::TextWrapped( "Live sensors at ~1 Hz, no capture required. Hover labels for provenance. Missing samples are gaps, not zeros." );
	if ( !info.failure.IsEmpty() ) ImGui::TextWrapped( "%s", info.failure.c_str() );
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
				if ( info.offered[i] ) continue;
				const idStr reason = PT_TelemetrySensorReason( info.unavailable, (ptGpuSensor_t)i );
				ImGui::TextWrapped( "%s: unavailable - %s", ptLiveLabels[i], reason.IsEmpty() ? "provider does not expose this sensor" : reason.c_str() );
			}
		}
	}
	ImGui::EndChild();
	ptLiveDrawnSequence = ptLiveHistory.sequence;
}

static void PT_TelemetryStatus_f( const idCmdArgs & ) {
	if ( !ptLiveTelemetry ) { common->Printf( "[ptlive] not running; open r_ptUI telemetry\n" ); return; }
	ptLiveTelemetry->Read( ptLiveHistory );
	const auto &info = ptLiveTelemetry->Info();
	common->Printf( "[ptlive] api=%s device=%s source=%s samples=%u retained=%d capture=%d last_drawn_graphs=%d last_drawn_sequence=%u\n",
		ptLiveApi.c_str(), ptLiveDevice.c_str(), info.source.c_str(), ptLiveHistory.sequence, ptLiveHistory.count,
		RB_PT_IsCapturing(), ptLiveDrawnGraphs, ptLiveDrawnSequence );
	for ( int i = 0; i < PT_GPU_SENSOR_COUNT; i++ ) {
		int valid = 0;
		for ( int j = 0; j < ptLiveHistory.count; j++ ) if ( ptLiveHistory.Get( j ).sample.valid[i] ) valid++;
		const auto *last = ptLiveHistory.count ? &ptLiveHistory.Get( ptLiveHistory.count - 1 ) : NULL;
		const bool measured = last && last->sample.valid[i];
		const idStr reason = info.offered[i] && last ? PT_TelemetrySensorReason( last->sample.errors, (ptGpuSensor_t)i )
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
	if ( idStr::Icmpn( name, "r_pt", 4 ) != 0 ) return;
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
			if ( ImGui::Selectable( name, idStr::Icmp( name, var.GetString() ) == 0 ) ) var.SetString( name );
		}
		for ( int i = 0; i < PT_CUSTOM_QUALITY_PRESET_COUNT; i++ ) {
			const char *name = ptCustomQualityPresets[i];
			if ( ImGui::Selectable( name, idStr::Icmp( name, var.GetString() ) == 0 ) ) var.SetString( name );
		}
		ImGui::EndCombo();
	}
}

/*
========================
PT_DrawUIVariable
========================
*/
static void PT_DrawUIVariable( idCVar &var ) {
	ImGui::PushID( var.GetName() );
	ImGui::TableNextRow();
	ImGui::TableSetColumnIndex( 0 );
	ImGui::TextUnformatted( var.GetName() );
	if ( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", var.GetDescription() );
	ImGui::TableSetColumnIndex( 1 );
	ImGui::SetNextItemWidth( -1 );
	const int flags = var.GetFlags();
	ImGui::BeginDisabled( ( flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 );
	if ( idStr::Icmp( var.GetName(), "r_ptPreset" ) == 0 ) {
		PT_DrawPreset( var );
	} else if ( flags & CVAR_BOOL ) {
		bool value = var.GetBool();
		if ( ImGui::Checkbox( "##value", &value ) ) var.SetBool( value );
	} else if ( flags & CVAR_INTEGER ) {
		int value = var.GetInteger();
		const bool changed = var.GetMinValue() < var.GetMaxValue()
			? ImGui::SliderInt( "##value", &value, (int)var.GetMinValue(), (int)var.GetMaxValue(), "%d", ImGuiSliderFlags_AlwaysClamp )
			: ImGui::InputInt( "##value", &value );
		if ( changed ) var.SetInteger( value );
	} else if ( flags & CVAR_FLOAT ) {
		float value = var.GetFloat();
		const bool changed = var.GetMinValue() < var.GetMaxValue()
			? ImGui::SliderFloat( "##value", &value, var.GetMinValue(), var.GetMaxValue(), "%.6g", ImGuiSliderFlags_AlwaysClamp )
			: ImGui::InputFloat( "##value", &value, 0, 0, "%.6g" );
		if ( changed ) {
			if ( !FLOAT_IS_NAN( value ) ) var.SetFloat( value );	// also rejects infinities
			else common->Warning( "path tracer UI requires a finite value for '%s'", var.GetName() );
		}
	} else if ( var.GetValueStrings() ) {
		if ( ImGui::BeginCombo( "##value", var.GetString() ) ) {
			for ( const char **value = var.GetValueStrings(); *value; value++ ) {
				if ( ImGui::Selectable( *value, idStr::Icmp( *value, var.GetString() ) == 0 ) ) var.SetString( *value );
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
		ImGui::SetTooltip( "%s\nCurrent: %s", var.GetDescription(), var.GetString() );
	}
	ImGui::EndDisabled();
	ImGui::PopID();
}

/*
========================
PT_DrawQualityTab
========================
*/
static void PT_DrawQualityTab( bool capturing ) {
	ImGui::TextWrapped( "Presets change quality budgets only. Editing a budget selects the family's custom mode." );
	ImGui::Text( "Window: %g x %g | drawable: %d x %d pixels",
		(double)glConfig.winWidth, (double)glConfig.winHeight, glConfig.vidWidth, glConfig.vidHeight );
	ImGui::TextWrapped( "Render scale applies to drawable pixels. Retina can quadruple the traced pixel count. High-DPI changes require a full vid_restart." );
	ImGui::BeginDisabled( capturing );
	if ( ImGui::BeginTable( "quality", 2, ImGuiTableFlags_SizingStretchProp ) ) {
		const char *names[] = { "r_ptDraw", "r_ptMode", "r_ptPreset", "r_ptRenderScale",
			"r_ptSamplesPerPixel", "r_ptMaxDepth", "r_ptMaxLightSamples", "r_ptDenoise", "r_ptAccumulation", "r_windowHighDPI" };
		for ( const char *name : names ) {
			idCVar *var = cvarSystem->Find( name );
			if ( var ) PT_DrawUIVariable( *var );
			else common->Warning( "path tracer UI could not find quality CVar '%s'", name );
		}
		ImGui::EndTable();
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
	filter.Draw( "Search name or description" );
	ImGui::TextWrapped( "Hover for descriptions. Ctrl-click sliders for exact values; press Enter to apply text values." );
	ImGui::BeginDisabled( capturing );
	if ( ImGui::BeginChild( "variables" ) ) {
		if ( ImGui::BeginTable( "settings", 2, ImGuiTableFlags_SizingStretchProp ) ) {
			for ( int v = 0; v < ptUIVariables.Num(); v++ ) {
				idCVar *var = ptUIVariables[v];
				const idStr searchable = idStr( var->GetName() ) + " " + var->GetDescription();
				if ( filter.PassFilter( searchable.c_str() ) ) PT_DrawUIVariable( *var );
			}
			ImGui::EndTable();
		}
	}
	ImGui::EndChild();
	ImGui::EndDisabled();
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
	if ( ptRequestedTab ) ImGui::SetNextWindowCollapsed( false );
	if ( ImGui::Begin( "Path Tracer", &open ) ) {
		const bool capturing = RB_PT_IsCapturing();
		if ( capturing ) ImGui::TextWrapped( "Capture in progress: tuning is locked until capture completes or r_ptAbort." );
		if ( ImGui::BeginTabBar( "ptTabs" ) ) {
			if ( ImGui::BeginTabItem( "Quality", NULL, ptRequestedTab && idStr::Icmp( ptRequestedTab, "quality" ) == 0 ? ImGuiTabItemFlags_SetSelected : 0 ) ) {
				PT_DrawQualityTab( capturing );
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
	if ( !open ) CloseWindow( D3_ImGuiWin_PathTracer );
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
		if ( idStr::Icmp( tab, "quality" ) == 0 ) requested = "quality";
		else if ( idStr::Icmp( tab, "settings" ) == 0 ) requested = "settings";
		else if ( idStr::Icmp( tab, "telemetry" ) == 0 ) requested = "telemetry";
#ifdef PT_PHYSICAL
		else if ( idStr::Icmp( tab, "physical" ) == 0 ) requested = "physical";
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
void R_PT_ShutdownUI() {}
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
	cmdSystem->AddCommand( "r_ptUI", PT_UI_f, CMD_FL_RENDERER, "toggle path tracer controls, or open a quality/settings/telemetry"
#ifdef PT_PHYSICAL
		"/physical"
#endif
		" tab" );
#ifndef IMGUI_DISABLE
	cmdSystem->AddCommand( "r_ptTelemetryStatus", PT_TelemetryStatus_f, CMD_FL_RENDERER, "print live graph history and per-sensor availability (open r_ptUI telemetry first)" );
#endif
}
