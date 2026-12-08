#include <cuda_runtime.h>
#include <stdint.h>
#include <device_launch_parameters.h>

#include "renderer_pt/cuda/pt_cuda_device.h"
#include "renderer_pt/cuda/pt_kernel_triangles.cuh"
#include "renderer_pt/cuda/pt_kernel_triangles_textured.cuh"
#include "renderer_pt/cuda/pt_kernel_triangles_raytraced.cuh"
#include "renderer_pt/cuda/pt_kernel_pathtracing.cuh"
#include "renderer_pt/cuda/pt_kernel_denoising.cuh"
#include "renderer_pt/cuda/pt_cuda_postprocess.cuh"

/*
========================
LaunchPostprocessKernel
========================
*/
extern "C" cudaError_t LaunchPostprocessKernel( const ptCudaPostprocessBuffers_t *buffers, const float *hdr,
												const ptRenderParams_t *params, cudaStream_t stream ) {
	const ptRenderParams_t &p = *params;
	return PT_Postprocess( *buffers, hdr, p.width, p.height, p.exposure, p.bloomThreshold,
						   p.bloomRadius, p.bloomStrength, p.lensFlareStrength, stream );
}

/*
========================
LaunchPathTracingKernel

All render parameters are passed by value. Never pass host pointers to a
kernel: they are only dereferenceable on HMM/ATS capable systems.
========================
*/
extern "C" void LaunchPathTracingKernel( const ptCudaSceneView_t *scene, float *accumBuffer,
										 float *radianceBuffer, ptCudaDenoiseGuide_t *guideBuffer,
										 float *diffuseBuffer, float *specularBuffer, float *volumeBuffer,
										 const ptRenderParams_t *params, cudaStream_t stream ) {
	const ptRenderParams_t p = *params;

	// staged from pageable memory before the call returns, so the stack sources are fine
	cudaMemcpyToSymbolAsync( g_softShadowScale, &p.softShadowScale, sizeof( float ), 0, cudaMemcpyHostToDevice, stream );
	cudaMemcpyToSymbolAsync( g_rayOffset, &p.rayOffset, sizeof( float ), 0, cudaMemcpyHostToDevice, stream );

	const dim3 blockSize( TILE_SIZE, TILE_SIZE );
	const dim3 gridSize( ( p.width + TILE_SIZE - 1 ) / TILE_SIZE, ( p.height + TILE_SIZE - 1 ) / TILE_SIZE );

	const ptCudaSceneView_t &s = *scene;

	switch ( p.renderMode ) {
		case PT_MODE_BVH_DEBUG:
			TriangleDrawKernel<<<gridSize, blockSize, 0, stream>>>(
				s.vertices, s.triangles, s.bvhNodes, s.triIndices, s.materials, s.textures, s.lights, s.numLights,
				accumBuffer, p );
			break;

		case PT_MODE_TEX_COMBINED:
		case PT_MODE_TEX_BASECOLOR:
		case PT_MODE_TEX_ALBEDO:
		case PT_MODE_TEX_NORMAL:
		case PT_MODE_TEX_SPECULAR:
			// 0 = combined, 1 = base color, 2 = albedo texture, 3 = normal map, 4 = specular map
			TriangleDrawTexturedKernel<<<gridSize, blockSize, 0, stream>>>(
				s.vertices, s.triangles, s.bvhNodes, s.triIndices, s.materials, s.textures, s.lights, s.numLights,
				accumBuffer, p.renderMode - PT_MODE_TEX_COMBINED, p );
			break;

		case PT_MODE_WHITTED:
			TriangleDrawRayTracedKernel<<<gridSize, blockSize, 0, stream>>>(
				s.vertices, s.triangles, s.bvhNodes, s.triIndices, s.materials, s.textures, s.lights, s.numLights,
				accumBuffer, p );
			break;

		default:
			PathTracingKernel<<<gridSize, blockSize, 0, stream>>>(
				s.vertices, s.triangles, s.bvhNodes, s.triIndices, s.materials, s.textures, s.lights, s.numLights,
				accumBuffer, p, radianceBuffer, guideBuffer, diffuseBuffer, specularBuffer, volumeBuffer );
			break;
	}
}

/*
========================
LaunchDenoisingKernel
========================
*/
extern "C" cudaError_t LaunchDenoisingKernel( const ptCudaDenoiseBuffers_t *buffers, const float *accumBuffer, float *filteredBuffer,
											  const ptRenderParams_t *params, const ptRenderParams_t *previousParams,
											  int frameSlot, int historyValid, cudaStream_t stream ) {
	const ptRenderParams_t		  p	   = *params;
	const ptCudaDenoiseBuffers_t &b	   = *buffers;
	const int					  prev = frameSlot ^ 1;
	const dim3					  blockSize( TILE_SIZE, TILE_SIZE );
	const dim3					  gridSize( ( p.width + TILE_SIZE - 1 ) / TILE_SIZE, ( p.height + TILE_SIZE - 1 ) / TILE_SIZE );
	if ( p.captureTargetFrames > 0 ) {
		SVGFCaptureGuidesKernel<<<gridSize, blockSize, 0, stream>>>( b.guides[frameSlot], b.guides[prev], p );
		const cudaError_t error = cudaGetLastError();
		if ( error != cudaSuccess ) {
			return error;
		}
	}
	bool volumeHistoryValid = historyValid != 0;
	// Fog is view dependent and the physical medium moves with the camera.
	for ( int c = 0; c < 3; c++ ) {
		volumeHistoryValid &= p.camPos[c] == previousParams->camPos[c]
			&& p.camForward[c] == previousParams->camForward[c]
			&& p.camRight[c] == previousParams->camRight[c] && p.camUp[c] == previousParams->camUp[c];
	}
	volumeHistoryValid &= p.fovX == previousParams->fovX && p.fovY == previousParams->fovY;
	for ( int signal = 0; signal < 3; signal++ ) {
		const ptCudaDenoiseSignal_t &s = b.signals[signal];
		if ( p.captureTargetFrames > 0 ) {
			SVGFCaptureKernel<<<gridSize, blockSize, 0, stream>>>(
				s.radiance, b.guides[frameSlot], s.history[prev], s.history[frameSlot],
				filteredBuffer, s.moments[frameSlot], p, signal );
		} else {
			SVGFTemporalKernel<<<gridSize, blockSize, 0, stream>>>(
				s.radiance, b.guides[frameSlot], b.guides[prev], s.history[prev], s.moments[prev],
				filteredBuffer, s.moments[frameSlot], p, *previousParams,
				signal == 2 ? ( volumeHistoryValid ? 1 : 0 ) : historyValid, signal );
		}
		cudaError_t error = cudaGetLastError();
		if ( error != cudaSuccess ) {
			return error;
		}
		if ( p.captureTargetFrames > 0 && p.frameIndex < 3 ) {
			SVGFBootstrapVarianceKernel<<<gridSize, blockSize, 0, stream>>>(
				filteredBuffer, b.guides[frameSlot], s.moments[frameSlot], p.width, p.height, signal );
			error = cudaGetLastError();
			if ( error != cudaSuccess ) {
				return error;
			}
		}
		const float *input = filteredBuffer;
		for ( int iteration = 0; iteration < 4; iteration++ ) {
			float *output = iteration == 0 ? s.history[frameSlot] : ( iteration == 2 ? filteredBuffer : b.scratch );
			if ( p.captureTargetFrames > 0 ) {
				output = iteration % 2 == 0 ? b.scratch : filteredBuffer;
			}
			SVGFAtrousKernel<<<gridSize, blockSize, 0, stream>>>(
				input, b.guides[frameSlot], output, p.width, p.height, 1 << iteration, p.denoiseStrength, signal );
			error = cudaGetLastError();
			if ( error != cudaSuccess ) {
				return error;
			}
			input = output;
		}
		if ( signal < 2 ) {
			SVGFStoreSurfaceKernel<<<gridSize, blockSize, 0, stream>>>(
				input, b.guides[frameSlot], signal == 0 ? b.filteredDiffuse : b.filteredSpecular,
				p.width, p.height, signal );
		} else {
			SVGFResolveKernel<<<gridSize, blockSize, 0, stream>>>(
				input, b.filteredDiffuse, b.filteredSpecular, p.captureTargetFrames > 0 ? accumBuffer : b.radiance,
				p.captureTargetFrames > 0 ? b.signals[0].history[frameSlot] : b.signals[0].radiance,
				p.captureTargetFrames > 0 ? b.signals[1].history[frameSlot] : b.signals[1].radiance,
				p.captureTargetFrames > 0 ? b.signals[2].history[frameSlot] : b.signals[2].radiance,
				accumBuffer, b.guides[frameSlot], filteredBuffer, p.width, p.height, p.denoiseDebug, p.captureTargetFrames > 0 );
		}
		error = cudaGetLastError();
		if ( error != cudaSuccess ) {
			return error;
		}
	}
	return LaunchTemporalAAKernel( buffers, filteredBuffer, filteredBuffer, params, previousParams,
								   frameSlot, historyValid, stream );
}

/*
========================
LaunchTemporalAAKernel
========================
*/
extern "C" cudaError_t LaunchTemporalAAKernel( const ptCudaDenoiseBuffers_t *buffers, const float *inputBuffer,
											   float *outputBuffer, const ptRenderParams_t *params,
											   const ptRenderParams_t *previousParams, int frameSlot, int historyValid,
											   cudaStream_t stream ) {
	if ( !params || !previousParams || !buffers || !inputBuffer || !outputBuffer
		 || params->width <= 0 || params->height <= 0 || frameSlot < 0 || frameSlot > 1 ) {
		return cudaErrorInvalidValue;
	}
	const ptRenderParams_t p		  = *params;
	const size_t		   colorBytes = (size_t)p.width * p.height * 4 * sizeof( float );
	if ( p.denoiseTAA == 0 || p.captureTargetFrames > 0 || p.denoiseDebug != 0 ) {
		return inputBuffer == outputBuffer ? cudaSuccess
										   : cudaMemcpyAsync( outputBuffer, inputBuffer, colorBytes, cudaMemcpyDeviceToDevice, stream );
	}
	const ptCudaDenoiseBuffers_t &b	   = *buffers;
	const int					  prev = frameSlot ^ 1;
	if ( !b.scratch || !b.guides[frameSlot] || !b.guides[prev] || !b.taaHistory[frameSlot]
		 || !b.taaHistory[prev] || !b.radiance || !b.filteredDiffuse || !b.filteredSpecular || inputBuffer == b.scratch
		 || inputBuffer == b.taaHistory[frameSlot] || inputBuffer == b.taaHistory[prev]
		 || b.taaHistory[frameSlot] == b.taaHistory[prev] || b.taaHistory[frameSlot] == b.scratch
		 || b.taaHistory[prev] == b.scratch ) {
		return cudaErrorInvalidValue;
	}
	for ( int signal = 0; signal < 3; signal++ ) {
		if ( !b.signals[signal].moments[frameSlot] || !b.signals[signal].radiance ) {
			return cudaErrorInvalidValue;
		}
	}
	const dim3 blockSize( TILE_SIZE, TILE_SIZE );
	const dim3 gridSize( ( p.width + TILE_SIZE - 1 ) / TILE_SIZE, ( p.height + TILE_SIZE - 1 ) / TILE_SIZE );
	const int  valid = historyValid != 0 && previousParams->denoiseTAA != 0
			 && previousParams->captureTargetFrames == 0 && previousParams->denoiseDebug == 0
			 && previousParams->width == p.width && previousParams->height == p.height
		 ? 1
		 : 0;
	SVGFTemporalAAKernel<<<gridSize, blockSize, 0, stream>>>(
		inputBuffer, b.guides[frameSlot], b.guides[prev], b.taaHistory[prev],
		b.signals[0].moments[frameSlot], b.signals[1].moments[frameSlot], b.signals[2].moments[frameSlot],
		b.filteredDiffuse, b.filteredSpecular, b.scratch,
		b.radiance, b.signals[0].radiance, b.signals[1].radiance, b.signals[2].radiance,
		b.taaHistory[frameSlot], b.scratch, p, *previousParams, valid );
	const cudaError_t error = cudaGetLastError();
	if ( error != cudaSuccess ) {
		return error;
	}
	return b.scratch == outputBuffer ? cudaSuccess
									 : cudaMemcpyAsync( outputBuffer, b.scratch, colorBytes, cudaMemcpyDeviceToDevice, stream );
}

/*
========================
LaunchDenoisingDebugKernel
========================
*/
extern "C" cudaError_t LaunchDenoisingDebugKernel( const ptCudaDenoiseBuffers_t *buffers, unsigned char *output,
												   const ptRenderParams_t *params, int frameSlot, cudaStream_t stream ) {
	const ptRenderParams_t		&p = *params;
	const dim3					 blockSize( TILE_SIZE, TILE_SIZE );
	const dim3					 gridSize( ( p.width + TILE_SIZE - 1 ) / TILE_SIZE, ( p.height + TILE_SIZE - 1 ) / TILE_SIZE );
	const ptCudaDenoiseSignal_t &s = buffers->signals[p.denoiseDebugSignal == 2 ? 2 : ( p.denoiseDebugSignal == 1 ? 1 : 0 )];
	SVGFDenoiseDebugKernel<<<gridSize, blockSize, 0, stream>>>(
		buffers->guides[frameSlot], s.moments[frameSlot], s.history[frameSlot],
		output, p.width, p.height, p.denoiseDebug, p.captureTargetFrames > 0 );
	return cudaGetLastError();
}

/*
========================
LaunchToneMappingKernel
========================
*/
extern "C" void LaunchToneMappingKernel( const float *hdrBuffer, unsigned char *ldrBuffer, int width, int height,
										 float exposure, float gamma, int toneMapMode, cudaStream_t stream ) {
	const dim3 blockSize( TILE_SIZE, TILE_SIZE );
	const dim3 gridSize( ( width + TILE_SIZE - 1 ) / TILE_SIZE, ( height + TILE_SIZE - 1 ) / TILE_SIZE );

	ToneMappingKernel<<<gridSize, blockSize, 0, stream>>>( hdrBuffer, ldrBuffer, width, height, exposure, gamma, toneMapMode );
}
