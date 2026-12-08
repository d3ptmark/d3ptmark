/*
===============================================================================

	OpenCL C port of pt_cuda_physical.cuh (and the device half of
	pt_physical.h).

===============================================================================
*/

#ifdef PT_PHYSICAL

/*
========================
PT_PhysicalActive
========================
*/
PT_INLINE bool PT_PhysicalActive( const ptRenderParams_t *params ) {
	return params && params->physicalIor > 0.0f;
}

/*
========================
PT_DielectricFresnel
========================
*/
PT_INLINE float PT_DielectricFresnel( float cosine, float etaI, float etaT, float *cosineT ) {
	cosine			  = PT_Clamp( cosine, 0.0f, 1.0f );
	const float eta	  = etaI / etaT;
	const float sin2T = eta * eta * fmax( 0.0f, 1.0f - cosine * cosine );
	*cosineT		  = sqrt( fmax( 0.0f, 1.0f - sin2T ) );
	if ( sin2T >= 1.0f ) {
		return 1.0f;
	}
	if ( etaI == etaT ) {
		return 0.0f;
	}
	const float rs = ( etaI * cosine - etaT * *cosineT ) / fmax( etaI * cosine + etaT * *cosineT, 1e-12f );
	const float rp = ( etaT * cosine - etaI * *cosineT ) / fmax( etaT * cosine + etaI * *cosineT, 1e-12f );
	return 0.5f * ( rs * rs + rp * rp );
}

/*
========================
PT_Beer
========================
*/
PT_INLINE float PT_Beer( float coefficient, float meters ) {
	return exp( -fmax( 0.0f, coefficient ) * fmax( 0.0f, meters ) );
}

/*
========================
PT_ThinDielectric
========================
*/
PT_INLINE void PT_ThinDielectric( float fresnel, float absorption, float *reflection, float *transmission ) {
	const float denominator = fmax( 1.0f - fresnel * fresnel * absorption * absorption, 1e-8f );
	*transmission			= ( 1.0f - fresnel ) * ( 1.0f - fresnel ) * absorption / denominator;
	*reflection				= fresnel + *transmission * fresnel * absorption;
}

/*
========================
PT_PhysicalFogInterval
========================
*/
PT_INLINE float PT_PhysicalFogInterval(
	const ptRenderParams_t *p, const float *origin, const float *direction, float distance, float *start ) {
	*start = 0.0f;
	if ( p->physicalFogDensity <= 0.0f || p->physicalFogRadius <= 0.0f ) {
		return 0.0f;
	}
	float offset[3];
	for ( int c = 0; c < 3; c++ ) {
		offset[c] = origin[c] - p->camPos[c];
	}
	const float b			 = dot3( offset, direction );
	const float discriminant = b * b - dot3( offset, offset ) + p->physicalFogRadius * p->physicalFogRadius;
	if ( discriminant <= 0.0f ) {
		return 0.0f;
	}
	const float root = sqrt( discriminant );
	*start			 = fmax( 0.0f, -b - root );
	return fmax( 0.0f, fmin( distance, -b + root ) - *start );
}

/*
========================
PT_PhysicalFogTransmit
========================
*/
PT_INLINE float PT_PhysicalFogTransmit(
	const ptRenderParams_t *p, const float *origin, const float *direction, float distance ) {
	float start;
	return PT_Beer( p->physicalFogDensity,
					PT_PhysicalFogInterval( p, origin, direction, distance, &start ) * p->physicalMetersPerUnit );
}

/*
========================
PT_PhysicalF0
========================
*/
PT_INLINE float PT_PhysicalF0( float albedo, float metallic, float ior ) {
	const float f = ( ior - 1.0f ) / ( ior + 1.0f );
	return f * f * ( 1.0f - metallic ) + albedo * metallic;
}

/*
========================
PT_PhysicalGGX
========================
*/
PT_INLINE float PT_PhysicalGGX( const float *n, const float *h, float roughness ) {
	const float alpha = roughness * roughness;
	const float a2	  = alpha * alpha;
	const float nh	  = dot3( n, h );
	float		tangent[3];
	cross3( n, h, tangent );
	// Cross-product sin^2 preserves tiny angles that 1 - (n.h)^2 rounds away.
	const float d = dot3( tangent, tangent ) + nh * nh * a2;
	return a2 / fmax( PT_PI * d * d, 1e-20f );
}

/*
========================
PT_EvaluatePhysicalMaterial
========================
*/
PT_INLINE void PT_EvaluatePhysicalMaterial(
	const float *albedo, const float *n, const float *wo, const float *wi,
	float metallic, float roughness, float ior, float *brdf, float *diffuse ) {
	const float nl = fmax( dot3( n, wi ), 0.0f ), nv = fmax( dot3( n, wo ), 0.0f );
	float		h[3] = { wi[0] + wo[0], wi[1] + wo[1], wi[2] + wo[2] };
	normalize3( h );
	const float vh	  = fmax( dot3( wo, h ), 0.0f );
	const float alpha = roughness * roughness, a2 = alpha * alpha;
	const float visibility	  = 0.5f / fmax( nl * sqrt( nv * nv * ( 1.0f - a2 ) + a2 ) + nv * sqrt( nl * nl * ( 1.0f - a2 ) + a2 ), 1e-12f );
	const float fresnelWeight = pow( 1.0f - vh, 5.0f );
	for ( int c = 0; c < 3; c++ ) {
		const float f0			  = PT_PhysicalF0( albedo[c], metallic, ior );
		const float f			  = f0 + ( 1.0f - f0 ) * fresnelWeight;
		const float transmitView  = ( 1.0f - f0 ) * ( 1.0f - pow( 1.0f - nv, 5.0f ) );
		const float transmitLight = ( 1.0f - f0 ) * ( 1.0f - pow( 1.0f - nl, 5.0f ) );
		const float d			  = transmitView * transmitLight * ( 1.0f - metallic ) * albedo[c] / PT_PI;
		brdf[c]					  = nl > 0.0f && nv > 0.0f ? d + PT_PhysicalGGX( n, h, roughness ) * visibility * f : 0.0f;
		if ( diffuse ) {
			diffuse[c] = nl > 0.0f && nv > 0.0f ? d : 0.0f;
		}
	}
}

/*
========================
PT_PhysicalSpecularProbability
========================
*/
PT_INLINE float PT_PhysicalSpecularProbability( const float *albedo, float metallic, float ior ) {
	float f0 = 0.0f;
	for ( int c = 0; c < 3; c++ ) {
		f0 = fmax( f0, PT_PhysicalF0( albedo[c], metallic, ior ) );
	}
	return PT_Clamp( f0, 0.05f, 0.95f );
}

/*
========================
PT_PhysicalBsdfPdf
========================
*/
PT_INLINE float PT_PhysicalBsdfPdf(
	const float *n, const float *wo, const float *wi, float roughness, float specularProbability ) {
	const float nl = dot3( n, wi ), nv = dot3( n, wo );
	if ( nl <= 0.0f || nv <= 0.0f ) {
		return 0.0f;
	}
	float h[3] = { wo[0] + wi[0], wo[1] + wi[1], wo[2] + wi[2] };
	normalize3( h );
	const float alpha = roughness * roughness, a2 = alpha * alpha;
	// Visible-normal reflection PDF: D(h) * G1(wo) / (4 * n.wo).
	const float specularPdf = PT_PhysicalGGX( n, h, roughness )
		/ ( 2.0f * ( nv + sqrt( nv * nv * ( 1.0f - a2 ) + a2 ) ) );
	return ( 1.0f - specularProbability ) * nl / PT_PI + specularProbability * specularPdf;
}

/*
========================
PT_PhysicalLens
========================
*/
PT_INLINE void PT_PhysicalLens(
	const ptRenderParams_t *p, ptRng_t *rng, float *origin, float *direction ) {
	if ( p->physicalApertureRadius <= 0.0f ) {
		return;
	}
	const float radius = sqrt( PT_Rand( rng ) ) * p->physicalApertureRadius;
	const float angle  = 2.0f * PT_PI * PT_Rand( rng );
	const float x = radius * cos( angle ), y = radius * sin( angle );
	const float distance = p->physicalFocusDistance / fmax( dot3( direction, p->camForward ), 1e-6f );
	for ( int c = 0; c < 3; c++ ) {
		const float offset = x * p->camRight[c] + y * p->camUp[c];
		origin[c] += offset;
		direction[c] = direction[c] * distance - offset;
	}
	normalize3( direction );
}

#endif
