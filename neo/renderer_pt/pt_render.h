#ifndef __PT_RENDER_H__
#define __PT_RENDER_H__

#include "renderer_pt/pt_backend.h"
#include "renderer_pt/pt_ui_summary.h"

/*
===============================================================================

	Path tracer front end, private to renderer_pt/. The engine facing entry
	points (RB_PT_Init, RB_PT_DrawView, ...) are declared in tr_local.h.

===============================================================================
*/

// the active backend, NULL until the first path traced frame
idPathTracerBackend *RB_PT_GetBackend( void );

// true when the backend selected by r_ptBackend is compiled in and usable
bool RB_PT_IsSupported( void );

// Frontend/ImGui engine-thread API. Returns a copy of the last completed view,
// not the upcoming frame. NO_FRAME/RASTER/FAILED/EMPTY means values unavailable.
// controlsMatch covers mode, scale, spp, backend and reconstruction/DOF controls;
// it does not assert that every other render setting or the camera is unchanged.
ptUISummary_t R_PT_GetUISummary( void );

int	 RB_PT_GetCaptureTargetFrames( void );
bool RB_PT_IsCapturing( void );
bool RB_PT_SaveImage( const char *fileName, int format );
int	 RB_PT_GetCaptureBatch();
void RB_PT_CancelCaptures();

// image pointers remain stable across reloadImages, so drop the PT readback cache
void RB_PT_InvalidateImages( void );

#endif /* !__PT_RENDER_H__ */
