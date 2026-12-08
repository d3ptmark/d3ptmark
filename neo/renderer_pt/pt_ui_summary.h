#ifndef __PT_UI_SUMMARY_H__
#define __PT_UI_SUMMARY_H__

#include "renderer_pt/pt_types.h"

enum ptUISummaryStatus_t {
	PT_UI_SUMMARY_NO_FRAME = 0,
	PT_UI_SUMMARY_READY,
	PT_UI_SUMMARY_RASTER,
	PT_UI_SUMMARY_FAILED,
	PT_UI_SUMMARY_EMPTY
};

enum ptUISVGF_t {
	PT_UI_SVGF_OFF = 0,
	PT_UI_SVGF_ON,
	PT_UI_SVGF_DEBUG_FORCED
};

// Value-only snapshot of the last completed main view, never predicted dimensions.
struct ptUISummary_t {
	ptUISummaryStatus_t status;
	int					frameNumber;
	int					traceWidth, traceHeight;
	int					viewportWidth, viewportHeight;
	int					renderMode;
	int					samplesPerDispatch; // last actual dispatch, including capture batch overrides
	int					samplesThisFrame;	// zero when a converged capture reused its output
	ptUISVGF_t			svgf;
	bool				finalTAA;					 // pass applicable; not a promise of valid history at every pixel
	bool				surfaceHistoryDisabledByDOF; // realtime surface history only, not volume/capture
	bool				capture;
	int					denoiseDebug;
	char				backendName[16];
	unsigned int		configMarker;  // only the controls used by this summary, not all render settings
	bool				controlsMatch; // current frontend controls match configMarker
};

inline ptUISummary_t PT_UISummaryForDispatch( const ptRenderParams_t &p ) {
	ptUISummary_t result	  = {};
	result.status			  = PT_UI_SUMMARY_READY;
	result.traceWidth		  = p.width;
	result.traceHeight		  = p.height;
	result.renderMode		  = p.renderMode;
	result.samplesPerDispatch = p.renderMode == PT_MODE_PATHTRACE ? p.samplesPerPixel : 1;
	result.samplesThisFrame	  = result.samplesPerDispatch;
	result.capture			  = p.captureTargetFrames > 0;
	result.denoiseDebug		  = p.denoiseDebug;
	const bool denoise		  = p.renderMode == PT_MODE_PATHTRACE && ( p.denoiseEnabled || p.denoiseDebug );
	result.svgf				  = !denoise ? PT_UI_SVGF_OFF
										 : ( !p.denoiseEnabled && p.denoiseDebug ? PT_UI_SVGF_DEBUG_FORCED : PT_UI_SVGF_ON );
	result.finalTAA			  = denoise && p.denoiseTAA && !result.capture && !p.denoiseDebug;
#ifdef PT_PHYSICAL
	result.surfaceHistoryDisabledByDOF = denoise && !result.capture && p.physicalApertureRadius > 0.0f;
#endif
	return result;
}

inline bool PT_UISummaryCanReuseCapture( const ptUISummary_t &summary, const ptRenderParams_t &p ) {
	return summary.status == PT_UI_SUMMARY_READY && summary.capture
		&& p.captureTargetFrames > 0 && p.renderMode == PT_MODE_PATHTRACE
		&& summary.renderMode == p.renderMode
		&& summary.traceWidth == p.width && summary.traceHeight == p.height;
}

#endif /* !__PT_UI_SUMMARY_H__ */
