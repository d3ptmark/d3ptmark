/*
===============================================================================

	OpenCL C port of pt_kernel_denoising.cuh (SVGF temporal accumulation,
	a-trous filtering, resolve and diagnostics).

===============================================================================
*/

typedef __global const ptClDenoiseGuide_t *ptGuideRef_t;

/*
========================
PT_DenoiseLuminance
========================
*/
PT_INLINE float PT_DenoiseLuminance( __global const float *color ) {
	return color[0] * 0.2126f + color[1] * 0.7152f + color[2] * 0.0722f;
}

/*
========================
PT_DenoiseLuminanceP
========================
*/
PT_INLINE float PT_DenoiseLuminanceP( const float *color ) {
	return color[0] * 0.2126f + color[1] * 0.7152f + color[2] * 0.0722f;
}

/*
========================
PT_DenoiseNormalDot
========================
*/
PT_INLINE float PT_DenoiseNormalDot( ptGuideRef_t a, ptGuideRef_t b ) {
	return a->normal[0] * b->normal[0] + a->normal[1] * b->normal[1] + a->normal[2] * b->normal[2];
}

/*
========================
PT_DenoiseSupported
========================
*/
PT_INLINE bool PT_DenoiseSupported( ptGuideRef_t guide, int signal ) {
	return guide->depth > 0.0f || ( signal == 2 && ( guide->volumeDepth > 0.0f || guide->coverage == PT_DENOISE_MISS ) );
}

/*
========================
PT_DenoiseDepth
========================
*/
PT_INLINE float PT_DenoiseDepth( ptGuideRef_t guide, int signal ) {
	return signal == 2 && guide->volumeDepth > 0.0f ? guide->volumeDepth : guide->depth;
}

/*
========================
PT_DenoiseVolumeLayer
========================
*/
PT_INLINE int PT_DenoiseVolumeLayer( ptGuideRef_t guide ) {
	if ( guide->coverage == PT_DENOISE_TRANSPARENT ) {
		return 1;
	}
	if ( guide->coverage == PT_DENOISE_OVERLAY ) {
		return 2;
	}
	if ( guide->coverage == PT_DENOISE_MIXED && guide->depth <= 0.0f ) {
		return 3;
	}
	return 0;
}

/*
========================
PT_DenoiseSameSurface

CUDA default: signal = 0
========================
*/
PT_INLINE bool PT_DenoiseSameSurface( ptGuideRef_t a, ptGuideRef_t b, int signal ) {
	const float depthA = PT_DenoiseDepth( a, signal ), depthB = PT_DenoiseDepth( b, signal );
	if ( signal == 2 && depthA <= 0.0f ) {
		return depthB <= 0.0f && a->coverage == PT_DENOISE_MISS && b->coverage == PT_DENOISE_MISS;
	}
	if ( !( depthA > 0.0f ) || !( depthB > 0.0f ) || !isfinite( depthA ) || !isfinite( depthB ) ) {
		return false;
	}
	if ( signal == 2 ) {
		if ( PT_DenoiseVolumeLayer( a ) != PT_DenoiseVolumeLayer( b ) ) {
			return false;
		}
		for ( int c = 0; c < 3; c++ ) {
			if ( !isfinite( a->position[c] ) || !isfinite( b->position[c] )
				 || !isfinite( a->normal[c] ) || !isfinite( b->normal[c] ) ) {
				return false;
			}
		}
		if ( fabs( depthA - depthB ) < fmax( 0.01f, depthA * 0.02f ) ) {
			return true;
		}
		// A known first layer may be sloped, especially at low resolution and wide FOV.
		if ( !( a->volumeDepth > 0.0f ) || !( b->volumeDepth > 0.0f ) ) {
			return false;
		}
	} else if ( a->materialIndex != b->materialIndex || a->surfaceId != b->surfaceId ) {
		return false;
	}
	if ( !( PT_DenoiseNormalDot( a, b ) > 0.9f ) ) {
		return false;
	}
	// Spatial neighbors on a sloped plane need not have similar camera depth.
	// Test both tangent planes instead; temporal disocclusion keeps its own stricter checks.
	float planeA = 0.0f, planeB = 0.0f;
	for ( int c = 0; c < 3; c++ ) {
		if ( !isfinite( a->position[c] ) || !isfinite( b->position[c] )
			 || !isfinite( a->normal[c] ) || !isfinite( b->normal[c] ) ) {
			return false;
		}
		const float delta = b->position[c] - a->position[c];
		planeA += delta * a->normal[c];
		planeB += delta * b->normal[c];
	}
	const float tolerance = fmax( 0.01f, fmin( depthA, depthB ) * 0.002f );
	return isfinite( planeA ) && isfinite( planeB ) && fabs( planeA ) <= tolerance && fabs( planeB ) <= tolerance;
}

typedef struct {
	float delta[3];
	float position[3], normal[3];
	float depth, x, y, footprint, depthTolerance;
} ptDenoiseReprojection_t;

PT_INLINE bool PT_DenoiseReproject( ptGuideRef_t guide, const ptRenderParams_t params,
									const ptRenderParams_t previousParams, ptDenoiseReprojection_t *projection, int signal ) {
	float horizontal = 0.0f, vertical = 0.0f;
	projection->depth = 0.0f;
	for ( int c = 0; c < 3; c++ ) {
		// Fog is camera-space history, not attached to the moving receiver.
		projection->position[c] = signal != 2 && guide->motionValid ? guide->previousPosition[c] : guide->position[c];
		projection->normal[c]	= signal != 2 && guide->motionValid ? guide->previousNormal[c] : guide->normal[c];
		if ( !isfinite( guide->position[c] ) || !isfinite( guide->normal[c] ) || !isfinite( previousParams.camPos[c] )
			 || !isfinite( projection->position[c] ) || !isfinite( projection->normal[c] )
			 || !isfinite( previousParams.camForward[c] ) || !isfinite( previousParams.camRight[c] ) || !isfinite( previousParams.camUp[c] ) ) {
			return false;
		}
		projection->delta[c] = projection->position[c] - previousParams.camPos[c];
		projection->depth += projection->delta[c] * previousParams.camForward[c];
		horizontal += projection->delta[c] * previousParams.camRight[c];
		vertical += projection->delta[c] * previousParams.camUp[c];
	}
	const float tanX = PT_TanHalfFov( previousParams.fovX );
	const float tanY = PT_TanHalfFov( previousParams.fovY );
	if ( !isfinite( projection->depth ) || !isfinite( tanX ) || !isfinite( tanY )
		 || projection->depth <= 0.0f || tanX <= 1e-6f || tanY <= 1e-6f ) {
		return false;
	}
	projection->footprint = 2.0f * projection->depth * fmax( tanX / params.width, tanY / params.height );
	float facing		  = 0.0f;
	for ( int c = 0; c < 3; c++ ) {
		facing += projection->normal[c] * previousParams.camForward[c];
	}
	projection->depthTolerance = fmax( 0.01f, 2.0f * projection->footprint / fmax( 0.1f, fabs( facing ) ) );
	projection->x			   = ( horizontal / ( projection->depth * tanX ) + 1.0f ) * 0.5f * params.width - 0.5f;
	projection->y			   = ( vertical / ( projection->depth * tanY ) + 1.0f ) * 0.5f * params.height - 0.5f;
	return isfinite( projection->x ) && isfinite( projection->y ) && isfinite( projection->footprint ) && isfinite( projection->depthTolerance );
}

/*
========================
PT_DenoiseReflectance
========================
*/
PT_INLINE __global const float *PT_DenoiseReflectance( ptGuideRef_t guide, int signal ) {
	return signal == 0 ? guide->albedo : guide->specularAlbedo;
}

/*
========================
PT_DenoiseIllumination
========================
*/
PT_INLINE void PT_DenoiseIllumination( __global const float *radiance, ptGuideRef_t guide, float *color, int signal ) {
	if ( signal == 2 ) {
		for ( int c = 0; c < 3; c++ ) {
			color[c] = radiance[c];
		}
		return;
	}
	__global const float *reflectance = PT_DenoiseReflectance( guide, signal );
	for ( int c = 0; c < 3; c++ ) {
		color[c] = radiance[c] / reflectance[c];
	}
}

/*
========================
SVGFCaptureGuidesKernel
========================
*/
__kernel void SVGFCaptureGuidesKernel(
	__global ptClDenoiseGuide_t *guides, __global const ptClDenoiseGuide_t *previousGuides, const ptRenderParams_t params ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= params.width || y >= params.height || params.frameIndex == 0 ) {
		return;
	}
	const int					 pixel = y * params.width + x;
	__global ptClDenoiseGuide_t *guide = &guides[pixel];
	ptGuideRef_t				 old   = &previousGuides[pixel];
	guide->volumeDepth				   = old->volumeDepth + ( guide->volumeDepth - old->volumeDepth ) / ( params.frameIndex + 1.0f );
	float planeDistance				   = 0.0f;
	for ( int c = 0; c < 3; c++ ) {
		planeDistance += ( guide->position[c] - old->position[c] ) * old->normal[c];
	}
	if ( guide->depth <= 0.0f || old->depth <= 0.0f
		 || PT_DenoiseNormalDot( guide, old ) < 0.9f || fabs( planeDistance ) > fmax( 0.01f, old->depth * 0.002f ) ) {
		if ( guide->depth > 0.0f || old->depth > 0.0f || guide->coverage != old->coverage ) {
			guide->coverage = PT_DENOISE_MIXED;
		}
		guide->depth		= 0.0f;
		guide->historyValid = 0;
		return;
	}
	if ( guide->materialIndex != old->materialIndex || guide->coverage == PT_DENOISE_MIXED || old->coverage == PT_DENOISE_MIXED ) {
		guide->coverage		= PT_DENOISE_MIXED;
		guide->historyValid = 0;
	}
	const float alpha = 1.0f / ( params.frameIndex + 1.0f );
	for ( int c = 0; c < 3; c++ ) {
		guide->position[c]		 = old->position[c] + ( guide->position[c] - old->position[c] ) * alpha;
		guide->albedo[c]		 = old->albedo[c] + ( guide->albedo[c] - old->albedo[c] ) * alpha;
		guide->specularAlbedo[c] = old->specularAlbedo[c] + ( guide->specularAlbedo[c] - old->specularAlbedo[c] ) * alpha;
		guide->shadingNormal[c]	 = old->shadingNormal[c] + ( guide->shadingNormal[c] - old->shadingNormal[c] ) * alpha;
		guide->normal[c]		 = old->normal[c];
	}
	float normalLength = 0.0f;
	for ( int c = 0; c < 3; c++ ) {
		normalLength += guide->shadingNormal[c] * guide->shadingNormal[c];
	}
	if ( normalLength > 1e-12f ) {
		for ( int c = 0; c < 3; c++ ) {
			guide->shadingNormal[c] /= sqrt( normalLength );
		}
	}
	guide->depth	 = old->depth + ( guide->depth - old->depth ) * alpha;
	guide->roughness = old->roughness + ( guide->roughness - old->roughness ) * alpha;
}

/*
========================
SVGFCaptureKernel
========================
*/
__kernel void SVGFCaptureKernel(
	__global const float *radiance, __global const ptClDenoiseGuide_t *guides, __global const float *previousMean,
	__global float *mean, __global float *output, __global float *moments, const ptRenderParams_t params, int signal ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= params.width || y >= params.height ) {
		return;
	}
	const int	pixel = y * params.width + x, index = pixel * 4;
	const float count = params.frameIndex + 1.0f, alpha = 1.0f / count;
	const float sampleLum = PT_DenoiseLuminance( radiance + index );
	for ( int c = 0; c < 3; c++ ) {
		mean[index + c] = params.frameIndex == 0 ? radiance[index + c]
												 : previousMean[index + c] + ( radiance[index + c] - previousMean[index + c] ) * alpha;
	}
	mean[index + 3]	   = params.frameIndex == 0 ? sampleLum * sampleLum
												: previousMean[index + 3] + ( sampleLum * sampleLum - previousMean[index + 3] ) * alpha;
	ptGuideRef_t guide = &guides[pixel];
	if ( !PT_DenoiseSupported( guide, signal ) ) {
		for ( int c = 0; c < 3; c++ ) {
			output[index + c] = mean[index + c];
		}
		output[index + 3] = 0.0f;
		moments[index] = moments[index + 1] = moments[index + 2] = 0.0f;
		moments[index + 3]										 = PT_DENOISE_UNSUPPORTED;
		return;
	}
	float illumination[3];
	PT_DenoiseIllumination( mean + index, guide, illumination, signal );
	for ( int c = 0; c < 3; c++ ) {
		output[index + c] = illumination[c];
	}
	const float rawMean		= PT_DenoiseLuminance( mean + index );
	const float reflectance = signal == 2 ? 1.0f : fmax( 0.01f, PT_DenoiseLuminance( PT_DenoiseReflectance( guide, signal ) ) );
	const float variance	= fmax( 0.0f, mean[index + 3] - rawMean * rawMean )
		/ ( fmax( 1.0f, count - 1.0f ) * reflectance * reflectance );
	output[index + 3]	  = variance;
	const float luminance = PT_DenoiseLuminance( output + index );
	moments[index]		  = luminance;
	moments[index + 1]	  = luminance * luminance + variance;
	moments[index + 2]	  = count;
	moments[index + 3]	  = params.frameIndex == 0 ? PT_DENOISE_RESET : PT_DENOISE_REUSED;
}

/*
========================
SVGFTemporalKernel
========================
*/
__kernel void SVGFTemporalKernel(
	__global const float *radiance, __global ptClDenoiseGuide_t *guides, __global const ptClDenoiseGuide_t *previousGuides,
	__global const float *previousHistory, __global const float *previousMoments, __global float *output, __global float *moments,
	const ptRenderParams_t params, const ptRenderParams_t previousParams, int historyValid, int signal ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= params.width || y >= params.height ) {
		return;
	}
	const int	 pixel = y * params.width + x;
	const int	 index = pixel * 4;
	ptGuideRef_t guide = &guides[pixel];
	if ( signal == 2 ) {
		__global ptClDenoiseGuide_t *rawGuide = &guides[pixel];
		rawGuide->rawVolumeCount			  = 0;
		const bool tracked					  = params.frameIndex == 0 || ( historyValid && previousGuides[pixel].rawVolumeCount == params.frameIndex );
		if ( tracked ) {
			rawGuide->rawVolumeCount = params.frameIndex + 1;
			for ( int c = 0; c < 3; c++ ) {
				rawGuide->rawVolumeMean[c] = params.frameIndex == 0 ? radiance[index + c]
																	: previousGuides[pixel].rawVolumeMean[c]
						+ ( radiance[index + c] - previousGuides[pixel].rawVolumeMean[c] ) / ( params.frameIndex + 1.0f );
				if ( !isfinite( rawGuide->rawVolumeMean[c] ) ) {
					rawGuide->rawVolumeCount = 0;
				}
			}
		}
	}
	if ( !PT_DenoiseSupported( guide, signal ) ) {
		for ( int c = 0; c < 3; c++ ) {
			output[index + c] = radiance[index + c];
		}
		output[index + 3] = 0.0f;
		for ( int c = 0; c < 4; c++ ) {
			moments[index + c] = 0.0f;
		}
		moments[index + 3] = PT_DENOISE_UNSUPPORTED;
		return;
	}

	float current[3];
	PT_DenoiseIllumination( radiance + index, guide, current, signal );
	const float luminance	= PT_DenoiseLuminanceP( current );
	float		localMin[3] = { current[0], current[1], current[2] };
	float		localMax[3] = { current[0], current[1], current[2] };
	float		localMean = 0.0f, localSquare = 0.0f, localCount = 0.0f;
	for ( int dy = -1; dy <= 1; dy++ ) {
		for ( int dx = -1; dx <= 1; dx++ ) {
			const int sx = x + dx, sy = y + dy;
			if ( sx < 0 || sx >= params.width || sy < 0 || sy >= params.height ) {
				continue;
			}
			const int neighbor = sy * params.width + sx;
			if ( !PT_DenoiseSameSurface( guide, &guides[neighbor], signal ) ) {
				continue;
			}
			float color[3];
			PT_DenoiseIllumination( radiance + neighbor * 4, &guides[neighbor], color, signal );
			const float lum = PT_DenoiseLuminanceP( color );
			localMean += lum;
			localSquare += lum * lum;
			localCount += 1.0f;
			for ( int c = 0; c < 3; c++ ) {
				localMin[c] = fmin( localMin[c], color[c] );
				localMax[c] = fmax( localMax[c], color[c] );
			}
		}
	}
	localMean /= fmax( localCount, 1.0f );
	const float localVariance = fmax( 0.0f, localSquare / fmax( localCount, 1.0f ) - localMean * localMean );

	float history[3]		= { 0.0f, 0.0f, 0.0f };
	float historyMoments[3] = { 0.0f, 0.0f, 0.0f };
	float totalWeight		= 0.0f;
	int	  rejection			= !historyValid ? PT_DENOISE_RESET : ( !guide->historyValid ? PT_DENOISE_NO_MOTION : PT_DENOISE_OFFSCREEN );
	if ( historyValid && guide->historyValid ) {
		ptDenoiseReprojection_t projection;
		if ( PT_DenoiseReproject( guide, params, previousParams, &projection, signal ) ) {
			const float previousDepth = projection.depth, footprint = projection.footprint, depthTolerance = projection.depthTolerance;
			const float px = projection.x, py = projection.y;
			if ( px > -1.0f && px < params.width && py > -1.0f && py < params.height ) {
				const int	ix = (int)floor( px ), iy = (int)floor( py );
				const float fx = px - ix, fy = py - iy;
				for ( int dy = 0; dy < 2; dy++ ) {
					for ( int dx = 0; dx < 2; dx++ ) {
						const int sx = ix + dx, sy = iy + dy;
						if ( sx < 0 || sx >= params.width || sy < 0 || sy >= params.height ) {
							continue;
						}
						const int	 neighbor = sy * params.width + sx;
						ptGuideRef_t oldGuide = &previousGuides[neighbor];
						if ( !oldGuide->historyValid ) {
							rejection = PT_DENOISE_NO_MOTION;
							continue;
						}
						float planeDistance = 0.0f, normalDot = 0.0f;
						for ( int c = 0; c < 3; c++ ) {
							planeDistance += ( projection.position[c] - oldGuide->position[c] ) * oldGuide->normal[c];
							normalDot += projection.normal[c] * oldGuide->normal[c];
						}
						if ( !( oldGuide->depth > 0.0f ) || !( fabs( oldGuide->depth - previousDepth ) <= depthTolerance )
							 || !( fabs( planeDistance ) <= fmax( 0.01f, footprint ) ) ) {
							rejection = PT_DENOISE_DEPTH;
							continue;
						}
						if ( signal != 2 && ( oldGuide->materialIndex != guide->materialIndex || oldGuide->surfaceId != guide->surfaceId ) ) {
							rejection = PT_DENOISE_MATERIAL;
							continue;
						}
						if ( signal != 2 && !( normalDot >= 0.9f ) ) {
							rejection = PT_DENOISE_NORMAL;
							continue;
						}
						if ( signal == 1 ) {
							float shadingDot = 0.0f, viewDot = 0.0f, viewLength = 0.0f, oldViewLength = 0.0f;
							for ( int c = 0; c < 3 && signal != 2; c++ ) {
								shadingDot += guide->shadingNormal[c] * oldGuide->shadingNormal[c];
								const float view = guide->position[c] - params.camPos[c];
								viewDot += view * projection.delta[c];
								viewLength += view * view;
								oldViewLength += projection.delta[c] * projection.delta[c];
							}
							viewDot /= sqrt( fmax( 1e-12f, viewLength * oldViewLength ) );
							if ( shadingDot < 0.98f - 0.18f * guide->roughness * guide->roughness
								 || viewDot < 1.0f - fmax( 0.0001f, 0.05f * guide->roughness * guide->roughness ) ) {
								rejection = PT_DENOISE_NORMAL;
								continue;
							}
							if ( fabs( guide->roughness - oldGuide->roughness ) > 0.1f ) {
								rejection = PT_DENOISE_REFLECTANCE;
								continue;
							}
						}
						bool				  sameAlbedo	 = true;
						__global const float *reflectance	 = PT_DenoiseReflectance( guide, signal );
						__global const float *oldReflectance = PT_DenoiseReflectance( oldGuide, signal );
						for ( int c = 0; c < 3 && signal != 2; c++ ) {
							sameAlbedo &= fabs( reflectance[c] - oldReflectance[c] )
								<= 0.02f + 0.2f * fmax( reflectance[c], oldReflectance[c] );
						}
						if ( !sameAlbedo ) {
							rejection = PT_DENOISE_REFLECTANCE;
							continue;
						}
						if ( previousMoments[neighbor * 4 + 2] < 1.0f ) {
							rejection = PT_DENOISE_NO_SAMPLES;
							continue;
						}
						const float weight = ( dx ? fx : 1.0f - fx ) * ( dy ? fy : 1.0f - fy );
						for ( int c = 0; c < 3; c++ ) {
							history[c] += previousHistory[neighbor * 4 + c] * weight;
							historyMoments[c] += previousMoments[neighbor * 4 + c] * weight;
						}
						totalWeight += weight;
					}
				}
			}
		}
	}

	float historyLength = 1.0f;
	float mean = luminance, square = luminance * luminance;
	if ( totalWeight > 0.001f ) {
		for ( int c = 0; c < 3; c++ ) {
			history[c] /= totalWeight;
			historyMoments[c] /= totalWeight;
		}
		// Neighborhood-based change detection is conservative, not A-SVGF's correlated gradient estimator.
		const float oldVariance = fmax( 0.0f, historyMoments[1] - historyMoments[0] * historyMoments[0] );
		const float changeLimit = 3.0f * sqrt( localVariance + oldVariance )
			+ 0.1f * fmax( 0.1f, localMean );
		if ( fabs( localMean - historyMoments[0] ) <= changeLimit ) {
			rejection				= PT_DENOISE_REUSED;
			const float cap			= signal == 2 ? 16.0f : ( signal == 0 ? 32.0f : 4.0f + 20.0f * guide->roughness * guide->roughness );
			historyLength			= fmin( cap, historyMoments[2] + 1.0f );
			const float alpha		= fmax( signal == 2 ? 0.125f : ( signal == 0 ? 0.08f : 0.35f - 0.25f * guide->roughness ), 1.0f / historyLength );
			const float momentAlpha = fmax( 0.1f, 1.0f / historyLength );
			mean += ( historyMoments[0] - mean ) * ( 1.0f - momentAlpha );
			square += ( historyMoments[1] - square ) * ( 1.0f - momentAlpha );
			for ( int c = 0; c < 3; c++ ) {
				const float margin	= 0.25f * ( localMax[c] - localMin[c] );
				const float clipped = fmin( localMax[c] + margin, fmax( localMin[c] - margin, history[c] ) );
				current[c] += ( clipped - current[c] ) * ( 1.0f - alpha );
			}
		} else {
			rejection = PT_DENOISE_LIGHTING;
		}
	}
	float variance = fmax( 0.0f, square - mean * mean );
	if ( historyLength < 4.0f ) {
		variance = fmax( variance, localVariance ) * ( 4.0f / historyLength );
	}
	for ( int c = 0; c < 3; c++ ) {
		output[index + c] = current[c];
	}
	output[index + 3]  = variance;
	moments[index]	   = mean;
	moments[index + 1] = square;
	moments[index + 2] = historyLength;
	moments[index + 3] = (float)rejection;
}

/*
========================
SVGFBootstrapVarianceKernel
========================
*/
__kernel void SVGFBootstrapVarianceKernel(
	__global float *input, __global const ptClDenoiseGuide_t *guides, __global float *moments, int width, int height, int signal ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= width || y >= height ) {
		return;
	}
	const int	 pixel = y * width + x, index = pixel * 4;
	ptGuideRef_t guide = &guides[pixel];
	if ( !PT_DenoiseSupported( guide, signal ) ) {
		return;
	}
	// A single capture dispatch has no inter-frame variance, even with many samples.
	// Bootstrap from demodulated illumination without changing the progressive mean.
	const int radius = signal == 2 ? 1 : 2;
	float	  mean = 0.0f, square = 0.0f, count = 0.0f;
	for ( int dy = -radius; dy <= radius; dy++ ) {
		for ( int dx = -radius; dx <= radius; dx++ ) {
			const int sx = x + dx, sy = y + dy;
			if ( sx < 0 || sx >= width || sy < 0 || sy >= height ) {
				continue;
			}
			const int	 neighbor	 = sy * width + sx;
			ptGuideRef_t sampleGuide = &guides[neighbor];
			if ( !PT_DenoiseSameSurface( guide, sampleGuide, signal ) ) {
				continue;
			}
			if ( signal == 1 ) {
				float shadingDot = 0.0f;
				for ( int c = 0; c < 3; c++ ) {
					shadingDot += guide->shadingNormal[c] * sampleGuide->shadingNormal[c];
				}
				if ( fabs( guide->roughness - sampleGuide->roughness ) > 0.1f
					 || shadingDot < 0.98f - 0.18f * guide->roughness * guide->roughness ) {
					continue;
				}
			}
			const float luminance = PT_DenoiseLuminance( input + neighbor * 4 );
			mean += luminance;
			square += luminance * luminance;
			count += 1.0f;
		}
	}
	mean /= fmax( 1.0f, count );
	input[index + 3]   = fmax( input[index + 3], fmax( 0.0f, square / fmax( 1.0f, count ) - mean * mean ) );
	moments[index + 1] = moments[index] * moments[index] + input[index + 3];
}

/*
========================
SVGFAtrousKernel
========================
*/
__kernel void SVGFAtrousKernel(
	__global const float *input, __global const ptClDenoiseGuide_t *guides, __global float *output,
	int width, int height, int step, float strength, int signal ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= width || y >= height ) {
		return;
	}
	const int	 pixel = y * width + x;
	const int	 index = pixel * 4;
	ptGuideRef_t guide = &guides[pixel];
	// Invalid geometry must not remove the center tap or admit neighboring samples.
	if ( !PT_DenoiseSupported( guide, signal ) || !PT_DenoiseSameSurface( guide, guide, signal ) ) {
		for ( int c = 0; c < 4; c++ ) {
			output[index + c] = input[index + c];
		}
		return;
	}
	if ( signal == 1 ) {
		step = min( step, max( 1, (int)( 1.0f + 7.0f * guide->roughness * guide->roughness ) ) );
	}

	float variance = 0.0f, varianceWeight = 0.0f, depthSlope = 0.0f;
	for ( int dy = -1; dy <= 1; dy++ ) {
		for ( int dx = -1; dx <= 1; dx++ ) {
			const int sx = x + dx, sy = y + dy;
			if ( sx < 0 || sx >= width || sy < 0 || sy >= height ) {
				continue;
			}
			const int neighbor = sy * width + sx;
			if ( !PT_DenoiseSameSurface( guide, &guides[neighbor], signal ) ) {
				continue;
			}
			const float weight = ( dx == 0 ? 2.0f : 1.0f ) * ( dy == 0 ? 2.0f : 1.0f );
			variance += input[neighbor * 4 + 3] * weight;
			varianceWeight += weight;
			depthSlope = fmax( depthSlope, fabs( PT_DenoiseDepth( guide, signal ) - PT_DenoiseDepth( &guides[neighbor], signal ) ) );
		}
	}
	variance /= fmax( 1.0f, varianceWeight );
	const float luminance	= PT_DenoiseLuminance( input + index );
	const float colorSigma	= fmax( 0.0001f, 8.0f * strength * sqrt( fmax( 0.0f, variance ) ) );
	float		sum[3]		= { 0.0f, 0.0f, 0.0f };
	float		sumVariance = 0.0f, totalWeight = 0.0f;
	for ( int dy = -1; dy <= 1; dy++ ) {
		for ( int dx = -1; dx <= 1; dx++ ) {
			const int sx = x + dx * step, sy = y + dy * step;
			if ( sx < 0 || sx >= width || sy < 0 || sy >= height ) {
				continue;
			}
			const int	 neighbor	 = sy * width + sx;
			ptGuideRef_t sampleGuide = &guides[neighbor];
			if ( !PT_DenoiseSupported( sampleGuide, signal ) ) {
				continue;
			}
			if ( !PT_DenoiseSameSurface( guide, sampleGuide, signal ) ) {
				continue;
			}
			const float depthSigma = fmax( 0.01f, PT_DenoiseDepth( guide, signal ) * 0.002f )
				+ depthSlope * step * sqrt( (float)( dx * dx + dy * dy ) );
			const float colorDelta = fabs( luminance - PT_DenoiseLuminance( input + neighbor * 4 ) );
			const float normalDot  = fmin( 1.0f, fmax( 0.0f, PT_DenoiseNormalDot( guide, sampleGuide ) ) );
			float		shadingDot = 0.0f;
			for ( int c = 0; c < 3; c++ ) {
				shadingDot += guide->shadingNormal[c] * sampleGuide->shadingNormal[c];
			}
			shadingDot					= fmin( 1.0f, fmax( 0.0f, shadingDot ) );
			const float normalWeight	= signal == 2 || ( dx == 0 && dy == 0 ) ? 1.0f : pow( normalDot, 32.0f ) * pow( shadingDot, signal == 0 ? 4.0f : 128.0f - 96.0f * guide->roughness * guide->roughness );
			const float roughnessWeight = signal != 1 ? 1.0f : exp( -20.0f * fabs( guide->roughness - sampleGuide->roughness ) );
			const float weight			= ( dx == 0 ? 2.0f : 1.0f ) * ( dy == 0 ? 2.0f : 1.0f )
				* normalWeight * roughnessWeight
				* exp( -fabs( PT_DenoiseDepth( guide, signal ) - PT_DenoiseDepth( sampleGuide, signal ) ) / depthSigma - colorDelta / colorSigma );
			for ( int c = 0; c < 3; c++ ) {
				sum[c] += input[neighbor * 4 + c] * weight;
			}
			sumVariance += input[neighbor * 4 + 3] * weight * weight;
			totalWeight += weight;
		}
	}
	// The center tap always has weight four, including at image boundaries.
	for ( int c = 0; c < 3; c++ ) {
		output[index + c] = sum[c] / totalWeight;
	}
	output[index + 3] = sumVariance / ( totalWeight * totalWeight );
}

/*
========================
SVGFStoreSurfaceKernel
========================
*/
__kernel void SVGFStoreSurfaceKernel(
	__global const float *illumination, __global const ptClDenoiseGuide_t *guides, __global float *output, int width, int height, int signal ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= width || y >= height ) {
		return;
	}
	const int			  pixel		  = y * width + x;
	__global const float *reflectance = PT_DenoiseReflectance( &guides[pixel], signal );
	for ( int c = 0; c < 3; c++ ) {
		output[pixel * 4 + c] = illumination[pixel * 4 + c] * reflectance[c];
	}
	output[pixel * 4 + 3] = 0.0f;
}

/*
========================
SVGFResolveKernel
========================
*/
__kernel void SVGFResolveKernel(
	__global const float *volume, __global const float *filteredDiffuse, __global const float *filteredSpecular, __global const float *radiance,
	__global const float *diffuseRadiance, __global const float *specularRadiance, __global const float *volumeRadiance,
	__global const float *accumulation, __global const ptClDenoiseGuide_t *guides,
	__global float *output, int width, int height, int debug, int capture ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= width || y >= height ) {
		return;
	}
	const int pixel = y * width + x;
	const int index = pixel * 4;
	for ( int c = 0; c < 3; c++ ) {
		if ( guides[pixel].depth > 0.0f ) {
			const float residual = fmax( 0.0f, radiance[index + c] - diffuseRadiance[index + c] - specularRadiance[index + c] - volumeRadiance[index + c] );
			output[index + c]	 = debug == 5 ? filteredDiffuse[index + c] : ( debug == 6 ? filteredSpecular[index + c] : ( debug == 7 ? volume[index + c] : filteredDiffuse[index + c] + filteredSpecular[index + c] + volume[index + c] + residual ) );
		} else {
			const bool replaceVolume = PT_DenoiseSupported( &guides[pixel], 2 )
				&& PT_DenoiseSameSurface( &guides[pixel], &guides[pixel], 2 )
				&& ( capture || guides[pixel].rawVolumeCount > 0 );
			const float rawVolume = capture ? volumeRadiance[index + c] : guides[pixel].rawVolumeMean[c];
			const float raw		  = replaceVolume
					  ? fmax( 0.0f, accumulation[index + c] - rawVolume ) + volume[index + c]
					  : accumulation[index + c];
			output[index + c]	  = debug == 7 ? volume[index + c] : ( debug >= 5 ? 0.0f : raw );
		}
	}
	output[index + 3] = accumulation[index + 3];
}

PT_INLINE void PT_DenoiseTAACoordinates( const float *rgb, float *color ) {
	color[0] = 0.25f * rgb[0] + 0.5f * rgb[1] + 0.25f * rgb[2];
	color[1] = 0.5f * rgb[0] - 0.5f * rgb[2];
	color[2] = -0.25f * rgb[0] + 0.5f * rgb[1] - 0.25f * rgb[2];
}

PT_INLINE float PT_DenoiseTAACubicWeight( int tap, float t ) {
	const float t2 = t * t, t3 = t2 * t;
	if ( tap == -1 ) {
		return -0.5f * t + t2 - 0.5f * t3;
	}
	if ( tap == 0 ) {
		return 1.0f - 2.5f * t2 + 1.5f * t3;
	}
	if ( tap == 1 ) {
		return 0.5f * t + 2.0f * t2 - 1.5f * t3;
	}
	return -0.5f * t2 + 0.5f * t3;
}

PT_INLINE bool PT_DenoiseTAAReady( __global const float *moments, int index, int presence, int signalBit ) {
	return moments[index + 3] == PT_DENOISE_REUSED
		|| ( !( presence & signalBit ) && moments[index + 3] != PT_DENOISE_LIGHTING );
}

PT_INLINE bool PT_DenoiseTAAAbsentOrReused( __global const float *moments, int index, int previousPresence, int signalBit ) {
	return moments[index + 3] == PT_DENOISE_REUSED || !( previousPresence & signalBit );
}

PT_INLINE bool PT_DenoiseTAACompatible( ptGuideRef_t guide, ptGuideRef_t old, const ptDenoiseReprojection_t *projection ) {
	if ( !old->historyValid || !( old->depth > 0.0f ) || old->materialIndex != guide->materialIndex
		 || old->surfaceId != guide->surfaceId || !( fabs( old->depth - projection->depth ) <= projection->depthTolerance ) ) {
		return false;
	}
	float planeDistance = 0.0f, normalDot = 0.0f, shadingDot = 0.0f;
	for ( int c = 0; c < 3; c++ ) {
		planeDistance += ( projection->position[c] - old->position[c] ) * old->normal[c];
		normalDot += projection->normal[c] * old->normal[c];
		shadingDot += guide->shadingNormal[c] * old->shadingNormal[c];
		if ( fabs( guide->albedo[c] - old->albedo[c] ) > 0.02f + 0.2f * fmax( guide->albedo[c], old->albedo[c] )
			 || fabs( guide->specularAlbedo[c] - old->specularAlbedo[c] )
				 > 0.02f + 0.2f * fmax( guide->specularAlbedo[c], old->specularAlbedo[c] ) ) {
			return false;
		}
	}
	return fabs( planeDistance ) <= fmax( 0.01f, projection->footprint )
		&& normalDot >= 0.9f
		&& fabs( guide->roughness - old->roughness ) <= 0.1f
		&& shadingDot >= 0.98f - 0.18f * guide->roughness * guide->roughness;
}

PT_INLINE void PT_DenoiseTAAContribution( __global const float *input, __global const float *radiance,
										  __global const float *diffuse, __global const float *specular, __global const float *volume, int index, float *color ) {
	for ( int c = 0; c < 3; c++ ) {
		const float residual = fmax( 0.0f, radiance[index + c] - diffuse[index + c] - specular[index + c] - volume[index + c] );
		color[c]			 = fmax( 0.0f, input[index + c] - residual );
	}
}

/*
========================
SVGFTemporalAAKernel

Reconstruct final surface/volume color, never raw accumulation or primary emission.
========================
*/
__kernel void SVGFTemporalAAKernel(
	__global const float *input, __global const ptClDenoiseGuide_t *guides, __global const ptClDenoiseGuide_t *previousGuides,
	__global const float *previousHistory, __global const float *diffuseMoments, __global const float *specularMoments,
	__global const float *volumeMoments, __global const float *filteredDiffuse,
	__global const float *filteredSpecular, __global const float *filteredVolume,
	__global const float *radiance, __global const float *diffuseRadiance,
	__global const float *specularRadiance, __global const float *volumeRadiance,
	__global float *historyOutput, __global float *output, const ptRenderParams_t params, const ptRenderParams_t previousParams, int historyValid ) {
	const int x = get_global_id( 0 ), y = get_global_id( 1 );
	if ( x >= params.width || y >= params.height ) {
		return;
	}
	const int	 pixel = y * params.width + x, index = pixel * 4;
	ptGuideRef_t guide = &guides[pixel];
	float		 current[3];
	PT_DenoiseTAAContribution( input, radiance, diffuseRadiance, specularRadiance, volumeRadiance, index, current );
	int presence = 0;
	// Volume aliases output scratch, but only this pixel is read, before any output write.
	for ( int c = 0; c < 3; c++ ) {
		if ( filteredDiffuse[index + c] > 0.0f ) {
			presence |= 1;
		}
		if ( filteredSpecular[index + c] > 0.0f ) {
			presence |= 2;
		}
		if ( filteredVolume[index + c] > 0.0f ) {
			presence |= 4;
		}
	}
	for ( int c = 0; c < 3; c++ ) {
		historyOutput[index + c] = current[c];
		output[index + c]		 = input[index + c];
	}
	historyOutput[index + 3]	= (float)presence;
	output[index + 3]			= input[index + 3];
	float motionDistanceSquared = 0.0f;
	if ( guide->motionValid ) {
		for ( int c = 0; c < 3; c++ ) {
			const float delta = guide->position[c] - guide->previousPosition[c];
			motionDistanceSquared += delta * delta;
		}
	}
	const bool surfaceMoved = motionDistanceSquared > 1e-8f;
	if ( !historyValid || !guide->historyValid || !( guide->depth > 0.0f )
		 || ( surfaceMoved && ( presence & 4 ) )
		 || !PT_DenoiseTAAReady( diffuseMoments, index, presence, 1 ) || !PT_DenoiseTAAReady( specularMoments, index, presence, 2 )
		 || !PT_DenoiseTAAReady( volumeMoments, index, presence, 4 ) ) {
		return;
	}
	ptDenoiseReprojection_t projection;
	if ( !PT_DenoiseReproject( guide, params, previousParams, &projection, 0 )
		 || projection.x <= -1.0f || projection.x >= params.width || projection.y <= -1.0f || projection.y >= params.height ) {
		return;
	}
	const int	ix = (int)floor( projection.x ), iy = (int)floor( projection.y );
	const float fx = projection.x - ix, fy = projection.y - iy;
	float		cubic[3] = { 0.0f, 0.0f, 0.0f }, bilinear[3] = { 0.0f, 0.0f, 0.0f };
	float		cubicWeight = 0.0f, bilinearWeight = 0.0f;
	int			cubicPresence = 0, bilinearPresence = 0;
	bool		cubicValid = true;
	for ( int dy = -1; dy <= 2; dy++ ) {
		for ( int dx = -1; dx <= 2; dx++ ) {
			const float cw = PT_DenoiseTAACubicWeight( dx, fx ) * PT_DenoiseTAACubicWeight( dy, fy );
			const float bw = dx >= 0 && dx <= 1 && dy >= 0 && dy <= 1
				? ( dx ? fx : 1.0f - fx ) * ( dy ? fy : 1.0f - fy )
				: 0.0f;
			if ( fabs( cw ) < 1e-6f && bw < 1e-6f ) {
				continue;
			}
			const int	sx = ix + dx, sy = iy + dy;
			const int	neighborIndex = ( sy * params.width + sx ) * 4;
			const bool	inBounds	  = sx >= 0 && sx < params.width && sy >= 0 && sy < params.height;
			const float oldMask		  = inBounds ? previousHistory[neighborIndex + 3] : -1.0f;
			const bool	validMask	  = isfinite( oldMask ) && oldMask >= 0.0f && oldMask <= 7.0f;
			const int	oldPresence	  = validMask ? (int)oldMask : 0;
			if ( !inBounds || !validMask
				 || ( surfaceMoved && ( oldPresence & 4 ) )
				 || !PT_DenoiseTAACompatible( guide, &previousGuides[sy * params.width + sx], &projection )
				 || !PT_DenoiseTAAAbsentOrReused( diffuseMoments, index, oldPresence, 1 )
				 || !PT_DenoiseTAAAbsentOrReused( specularMoments, index, oldPresence, 2 )
				 || !PT_DenoiseTAAAbsentOrReused( volumeMoments, index, oldPresence, 4 ) ) {
				if ( fabs( cw ) >= 1e-6f ) {
					cubicValid = false;
				}
				continue;
			}
			for ( int c = 0; c < 3; c++ ) {
				cubic[c] += previousHistory[neighborIndex + c] * cw;
				bilinear[c] += previousHistory[neighborIndex + c] * bw;
			}
			cubicWeight += cw;
			bilinearWeight += bw;
			if ( fabs( cw ) >= 1e-6f ) {
				cubicPresence |= oldPresence;
			}
			if ( bw >= 1e-6f ) {
				bilinearPresence |= oldPresence;
			}
		}
	}
	const bool useCubic = cubicValid && cubicWeight > 0.001f;
	if ( !useCubic && bilinearWeight <= 0.001f ) {
		return;
	}
	historyOutput[index + 3] = (float)( presence | ( useCubic ? cubicPresence : bilinearPresence ) );
	float historyRGB[3], history[3], center[3];
	for ( int c = 0; c < 3; c++ ) {
		historyRGB[c] = fmax( 0.0f, useCubic ? cubic[c] / cubicWeight : bilinear[c] / bilinearWeight );
	}
	PT_DenoiseTAACoordinates( historyRGB, history );
	PT_DenoiseTAACoordinates( current, center );
	float mean[3] = { 0.0f, 0.0f, 0.0f }, square[3] = { 0.0f, 0.0f, 0.0f };
	float lower[3] = { center[0], center[1], center[2] }, upper[3] = { center[0], center[1], center[2] };
	float count = 0.0f;
	for ( int dy = -1; dy <= 1; dy++ ) {
		for ( int dx = -1; dx <= 1; dx++ ) {
			const int sx = x + dx, sy = y + dy;
			if ( sx < 0 || sx >= params.width || sy < 0 || sy >= params.height ) {
				continue;
			}
			const int	 neighbor	 = sy * params.width + sx;
			ptGuideRef_t sampleGuide = &guides[neighbor];
			if ( !sampleGuide->historyValid || sampleGuide->materialIndex != guide->materialIndex
				 || sampleGuide->surfaceId != guide->surfaceId
				 || !PT_DenoiseSameSurface( guide, sampleGuide, 0 ) ) {
				continue;
			}
			float rgb[3], color[3];
			PT_DenoiseTAAContribution( input, radiance, diffuseRadiance, specularRadiance, volumeRadiance, neighbor * 4, rgb );
			PT_DenoiseTAACoordinates( rgb, color );
			for ( int c = 0; c < 3; c++ ) {
				mean[c] += color[c];
				square[c] += color[c] * color[c];
				lower[c] = fmin( lower[c], color[c] );
				upper[c] = fmax( upper[c], color[c] );
			}
			count += 1.0f;
		}
	}
	for ( int c = 0; c < 3; c++ ) {
		mean[c] /= fmax( 1.0f, count );
		const float sigma = sqrt( fmax( 0.0f, square[c] / fmax( 1.0f, count ) - mean[c] * mean[c] ) );
		// Include the current sample so stable high-contrast texture texels are not clipped.
		const float lo = fmin( center[c], fmax( lower[c], mean[c] - sigma ) );
		const float hi = fmax( center[c], fmin( upper[c], mean[c] + sigma ) );
		history[c]	   = center[c] + 0.9f * ( fmin( hi, fmax( lo, history[c] ) ) - center[c] );
	}
	const float reconstructed[3] = { history[0] + history[1] - history[2], history[0] + history[2], history[0] - history[1] - history[2] };
	for ( int c = 0; c < 3; c++ ) {
		historyOutput[index + c] = fmax( 0.0f, reconstructed[c] );
		output[index + c]		 = historyOutput[index + c] + fmax( 0.0f, input[index + c] - current[c] );
	}
}

/*
========================
SVGFDenoiseDebugKernel
========================
*/
__kernel void SVGFDenoiseDebugKernel(
	__global const ptClDenoiseGuide_t *guides, __global const float *moments, __global const float *history,
	__global uchar *output, int width, int height, int debug, int progressive ) {
	const int x = get_global_id( 0 );
	const int y = get_global_id( 1 );
	if ( x >= width || y >= height ) {
		return;
	}
	const int pixel = y * width + x, index = pixel * 4;
	float	  color[3] = { 0.0f, 0.0f, 0.0f };
	if ( debug == 1 ) {
		const int coverage = guides[pixel].coverage;
		color[0]		   = coverage >= PT_DENOISE_DYNAMIC ? 1.0f : 0.0f;
		color[1]		   = coverage == PT_DENOISE_STATIC || coverage == PT_DENOISE_DYNAMIC || coverage == PT_DENOISE_MIXED ? 1.0f : 0.0f;
		color[2]		   = coverage == PT_DENOISE_OVERLAY ? 1.0f : 0.0f;
		if ( coverage == PT_DENOISE_MIXED ) {
			color[1] = 0.4f;
		}
	} else if ( guides[pixel].depth > 0.0f ) {
		if ( debug == 2 ) {
			const float t = fmin( 1.0f, fmax( 0.0f, ( moments[index + 2] - 1.0f ) / 31.0f ) );
			color[0]	  = 1.0f - t;
			color[1]	  = t;
		} else if ( debug == 3 ) {
			const float variance = sqrt( fmax( 0.0f, progressive ? moments[index + 1] - moments[index] * moments[index] : history[index + 3] ) );
			const float relative = variance / fmax( 0.05f, progressive ? moments[index] : PT_DenoiseLuminance( history + index ) );
			color[0] = color[1] = color[2] = relative / ( 1.0f + relative );
		} else {
			const int reason = (int)moments[index + 3];
			switch ( reason ) {
				case PT_DENOISE_REUSED:
					color[1] = 1.0f;
					break;
				case PT_DENOISE_RESET:
					color[0] = color[2] = 1.0f;
					break;
				case PT_DENOISE_NO_MOTION:
					color[0] = color[1] = 1.0f;
					break;
				case PT_DENOISE_OFFSCREEN:
					color[2] = 1.0f;
					break;
				case PT_DENOISE_DEPTH:
					color[0] = 1.0f;
					break;
				case PT_DENOISE_NORMAL:
					color[1] = color[2] = 1.0f;
					break;
				case PT_DENOISE_MATERIAL:
					color[0] = 1.0f;
					color[1] = 0.5f;
					break;
				case PT_DENOISE_REFLECTANCE:
					color[0] = 0.5f;
					color[2] = 1.0f;
					break;
				case PT_DENOISE_LIGHTING:
					color[0] = color[1] = color[2] = 1.0f;
					break;
				case PT_DENOISE_NO_SAMPLES:
					color[0] = color[1] = color[2] = 0.5f;
					break;
			}
		}
	}
	for ( int c = 0; c < 3; c++ ) {
		output[index + c] = (uchar)( color[c] * 255.0f + 0.5f );
	}
	output[index + 3] = 255;
}
