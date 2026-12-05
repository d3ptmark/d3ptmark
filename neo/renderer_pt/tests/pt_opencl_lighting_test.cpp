// OpenCL port of pt_cuda_lighting_test.cu. The helper kernels of the CUDA test
// Buffers are zero filled: the CUDA test relies on cudaMalloc returning zeroed memory.
// are appended to the embedded program as OpenCL C, the render kernels are the
// production ones.
#include "renderer_pt/tests/pt_opencl_test_common.h"

static const char *testKernels = R"CLC(

__kernel void ReservoirChecks( __global const ptLight_t *lights, int numLights, __global int *result ) {
	const int index = get_global_id( 0 );
	const float position[3] = { index % 17 - 8.0f, index % 13 - 6.0f, index % 7 - 3.0f };
	const float normal[3] = { 0.0f, 0.0f, 1.0f };
	for ( int numPicks = 1; numPicks <= 8; numPicks *= 2 ) {
		ptRng_t actual, reference;
		PT_RngInit( &actual, index, 7 );
		reference = actual;
		int picks[8] = {}, expected[8] = {};
		float weights[8] = {}, expectedW[8] = {};
		const int count = PT_SelectLights( lights, numLights, position, normal, numPicks, 1.0f,
			&actual, picks, weights, NULL );
		float total = 0.0f;
		for ( int i = 0; i < numLights; i++ ) {
			const float w = LightImportance( &lights[i], position, normal, 1.0f, NULL );
			if ( w <= 0.0f ) continue;
			total += w;
			const float probability = w / total;
			for ( int j = 0; j < numPicks; j++ ) {
				if ( PT_Rand( &reference ) < probability ) {
					expected[j] = i;
					expectedW[j] = w;
				}
			}
		}
		if ( count != ( total > 0.0f ? numPicks : 0 ) || actual.state != reference.state ) {
			result[index] = 1;
			return;
		}
		if ( total > 0.0f ) {
			for ( int j = 0; j < numPicks; j++ ) {
				if ( picks[j] != expected[j] || weights[j] != total / ( expectedW[j] * numPicks ) ) {
					result[index] = 2;
					return;
				}
			}
		}
	}
	result[index] = 0;
}

/*
========================
AreaSamples
========================
*/
__kernel void AreaSamples(
	__global const ptVertex_t *vertices, __global const ptTriangle_t *triangles, __global const ptMaterial_t *materials,
	__global const ptLight_t *lights, __global const ptBVHNode_t *node, __global const int *indices,
	__global const ptClTexture_t *textureDesc, __global const uchar4 *texels,
	float height, float boost, int selectTwo, __global float *result, int count, float rayOffset
) {
	const int index = get_global_id( 0 );
	if ( index >= count ) return;
	const ptClTextures_t table = { textureDesc, texels };
	const ptClGlobals_t g = { 0.0f, rayOffset };
	ptRng_t rng;
	PT_RngInit( &rng, index, 7 );
	const float position[3] = { 0.0f, 0.0f, height };
	const float normal[3] = { 0.0f, 0.0f, height > 0.0f ? -1.0f : 1.0f };
	float invPdf = 1.0f;
	int pick = 0;
	if ( selectTwo && PT_SelectLights( lights, 2, position, normal, 1, boost, &rng, &pick, &invPdf, NULL ) == 0 ) {
		result[index] = 0.0f;
		return;
	}
	float radiance[3], wi[3];
	SampleDirectLight( &lights[pick], position, normal, 0.0f, boost, vertices, triangles,
		node, indices, materials, &table, &rng, radiance, wi, NULL, false, &g );
	result[index] = radiance[0] * invPdf / PT_PI;
}

/*
========================
HelperChecks
========================
*/
__kernel void HelperChecks(
	__global const ptVertex_t *vertices, __global const ptTriangle_t *triangles, __global const ptMaterial_t *materials,
	__global const ptLight_t *lights, __global const ptBVHNode_t *node, __global const int *indices,
	__global const ptClTexture_t *textureDesc, __global const uchar4 *texels,
	__global float *result, float rayOffset
) {
	if ( get_global_id( 0 ) != 0 ) return;
	const ptClTextures_t table = { textureDesc, texels };
	const ptClGlobals_t g = { 0.0f, rayOffset };
	const float position[3] = { 0.0f, 0.0f, 1.0f };
	const float farPosition[3] = { 0.0f, 0.0f, 1000.0f };
	const float normal[3] = { 0.0f, 0.0f, -1.0f };
	const float away[3] = { 0.0f, 0.0f, 1.0f };
	result[0] = LightImportance( &lights[0], farPosition, normal, 1.0f, NULL );
	result[1] = LightImportance( &lights[0], farPosition, away, 1.0f, NULL );
	result[2] = LightImportance( &lights[0], position, normal, 0.0f, NULL );

	ptRng_t rng;
	PT_RngInit( &rng, 0, 0 );
	float indirect[3];
	SampleIndirectLight( position, normal, normal, 0.0f, 2.0f, false, vertices, triangles,
		node, indices, materials, &table, NULL, 0, &rng, indirect, &g );
	result[3] = indirect[0];
	SampleIndirectLight( position, normal, normal, 0.0f, 2.0f, true, vertices, triangles,
		node, indices, materials, &table, NULL, 0, &rng, indirect, &g );
	result[4] = indirect[0];
	float attenuation[3] = { 1.0f, 1.0f, 1.0f };
	result[5] = PT_ShadowTransmit( normal, vertices, &triangles[0], 0.25f, 0.25f,
		materials, &table, attenuation ) ? 1.0f : 0.0f;
}

/*
========================
ProjectionChecks

CUDA builds the light on the stack; the OpenCL helpers take __global lights,
so the host passes a zeroed light buffer that this work-item fills in
========================
*/
__kernel void ProjectionChecks(
	__global const ptClTexture_t *textureDesc, __global const uchar4 *texels, __global ptLight_t *light, __global float *result
) {
	if ( get_global_id( 0 ) != 0 ) return;
	const ptClTextures_t table = { textureDesc, texels };
	light->type = PT_LIGHT_POINT;
	light->boxFalloff = 1;
	light->lightProject[0][0] = 1.0f;
	light->lightProject[1][1] = 1.0f;
	light->lightProject[2][3] = 1.0f;
	light->lightProject[3][3] = 0.5f;
	light->projectedTextureIndex = 1;
	light->falloffTextureIndex = -1;
	light->projectedTextureTransform[0] = light->projectedTextureTransform[4] = 1.0f;
	light->color[0] = light->color[1] = light->color[2] = 1.0f;
	float position[3] = { 0.25f, 0.5f, 0.0f };
	const float direction[3] = { 0.0f, 0.0f, 1.0f };
	float filter[3];

	PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	result[0] = filter[0];
	light->projectedTextureTransform[2] = 0.5f;
	PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	result[1] = filter[0];
	light->projectedTextureTransform[2] = 1.0f;
	PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	result[2] = filter[0];
	light->projectedTextureAddress = PT_LIGHT_TEXTURE_CLAMP;
	PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	result[3] = filter[0];
	light->projectedTextureAddress = PT_LIGHT_TEXTURE_BORDER;
	PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	result[4] = filter[0];
	light->projectedTextureTransform[2] = 0.75f;
	PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	result[5] = filter[0];
	position[0] = 1.25f;
	light->projectedTextureTransform[2] = -1.0f;
	result[6] = PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	position[0] = 0.25f;
	light->projectedTextureIndex = -1;
	light->falloffTextureIndex = 1;
	light->lightProject[3][3] = 0.25f;
	result[7] = PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
	light->falloffTextureIndex = -1;
	result[8] = PT_LightFilter( light, position, 1.0f, direction, &table, filter, NULL );
}

/*
========================
CheckOverlayIndirect
========================
*/
__kernel void CheckOverlayIndirect(
	__global const ptVertex_t *vertices, __global const ptTriangle_t *triangles, __global const ptMaterial_t *materials,
	__global const ptBVHNode_t *node, __global const int *indices,
	__global const ptClTexture_t *textureDesc, __global const uchar4 *texels, __global float *result, float rayOffset
) {
	if ( get_global_id( 0 ) != 0 ) return;
	const ptClTextures_t table = { textureDesc, texels };
	const ptClGlobals_t g = { 0.0f, rayOffset };
	const float position[3] = { 0.0f, 0.0f, 3.0f };
	const float direction[3] = { 0.0f, 0.0f, -1.0f };
	ptRng_t rng;
	PT_RngInit( &rng, 0, 0 );
	float radiance[3];
	SampleIndirectLight( position, direction, direction, 0, 1, false,
		vertices, triangles, node, indices, materials, &table, NULL, 0, &rng, radiance, &g );
	for ( int c = 0; c < 3; c++ ) result[c] = radiance[c];
}
)CLC";

// CUDA's __device__ g_rayOffset starts at 0.02 until main() overwrites it
static float g_rayOffset = 0.02f;
static const cl_mem nullBuffer = NULL;
static cl_kernel k_areaSamples, k_helperChecks, k_projectionChecks, k_overlayIndirect;

/*
========================
CheckNear
========================
*/
static void CheckNear( const char *label, double actual, double expected, double tolerance ) {
	if ( !std::isfinite( actual ) || std::fabs( actual - expected ) > tolerance ) {
		std::fprintf( stderr, "%s: got %.9f, expected %.9f (+/- %.9f)\n", label, actual, expected, tolerance );
		std::exit( 1 );
	}
}

struct fixture_t {
	ptVertex_t		vertices[6];
	ptTriangle_t	triangles[2];
	ptMaterial_t	materials[2];
	ptLight_t		lights[2];
	ptBVHNode_t		node;
	int				indices[2];
	ptClTexture_t	textures[PT_MAX_TEXTURES];
	unsigned char	texels[2][8];

	cl_mem	d_vertices;
	cl_mem	d_triangles;
	cl_mem	d_materials;
	cl_mem	d_lights;
	cl_mem	d_node;
	cl_mem	d_indices;
	cl_mem	d_textures;
	cl_mem	d_texels;

	fixture_t() {
		std::memset( vertices, 0, sizeof( vertices ) );
		std::memset( triangles, 0, sizeof( triangles ) );
		std::memset( materials, 0, sizeof( materials ) );
		std::memset( lights, 0, sizeof( lights ) );
		std::memset( &node, 0, sizeof( node ) );
		std::memset( textures, 0, sizeof( textures ) );

		const float positions[6][3] = {
			{ -1.0f, -1.0f, 0.0f }, { 1.0f, -1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },
			{ -100.0f, -100.0f, 0.5f }, { 100.0f, -100.0f, 0.5f }, { 0.0f, 100.0f, 0.5f }
		};
		for ( int i = 0; i < 6; i++ ) {
			std::memcpy( vertices[i].position, positions[i], sizeof( positions[i] ) );
			vertices[i].normal[2] = 1.0f;
			for ( int c = 0; c < 4; c++ ) vertices[i].color[c] = 1.0f;
		}
		for ( int i = 0; i < 2; i++ ) {
			for ( int c = 0; c < 3; c++ ) triangles[i].vertexIndices[c] = i * 3 + c;
			triangles[i].materialIndex = i;
			triangles[i].flags = PT_TRI_OPAQUE;
			indices[i] = i;
			for ( int c = 0; c < 4; c++ ) materials[i].albedo[c] = 1.0f;
			materials[i].albedoTexture = materials[i].normalTexture = -1;
			materials[i].specularTexture = materials[i].emissionTexture = -1;
			materials[i].texTransform[0] = materials[i].texTransform[4] = 1.0f;
			materials[i].emissionTransform[0] = materials[i].emissionTransform[4] = 1.0f;
			materials[i].emissionAlpha = 1.0f;
			materials[i].additiveMaskTexture = -1;
			materials[i].additiveMaskAlpha = 1.0f;
			materials[i].additiveMaskTransform[0] = materials[i].additiveMaskTransform[4] = 1.0f;
		}
		triangles[0].flags |= PT_TRI_AREA_LIGHT;
		for ( int c = 0; c < 3; c++ ) materials[0].emission[c] = 1.0f;

		lights[0].type = PT_LIGHT_AREA;
		lights[0].position[1] = -1.0f / 3.0f;
		lights[0].direction[2] = 1.0f;
		lights[0].area[0] = 2.0f;
		lights[0].areaBoundRadius = 4.0f / 3.0f;
		lights[0].areaTriangleIndex = 0;
		for ( int c = 0; c < 3; c++ ) lights[0].color[c] = 1.0f;
		lights[1] = lights[0];
		for ( int c = 0; c < 3; c++ ) lights[1].color[c] = 0.2f;

		node.bounds[0] = node.bounds[1] = -1.0f;
		node.bounds[3] = node.bounds[4] = 1.0f;
		node.leftChild = -1;
		node.escapeIndex = -1;
		node.primitiveCount = 1;

		const unsigned char albedo[8] = { 255, 255, 255, 64, 255, 255, 255, 255 };
		const unsigned char glow[8] = { 128, 128, 128, 255, 255, 255, 255, 255 };
		std::memcpy( texels[0], albedo, sizeof( albedo ) );
		std::memcpy( texels[1], glow, sizeof( glow ) );

		d_vertices = Allocate<ptVertex_t>( 6, 0 );
		d_triangles = Allocate<ptTriangle_t>( 2, 0 );
		d_materials = Allocate<ptMaterial_t>( 2, 0 );
		d_lights = Allocate<ptLight_t>( 2, 0 );
		d_node = Allocate<ptBVHNode_t>( 1, 0 );
		d_indices = Allocate<int>( 2, 0 );
		d_textures = Allocate<ptClTexture_t>( PT_MAX_TEXTURES, 0 );
		d_texels = Allocate<unsigned char>( sizeof( texels ) );
		// both 2x1 textures live in one pool: texture i starts at texel 2 * i
		for ( int i = 0; i < 2; i++ ) {
			textures[i].width = 2;
			textures[i].height = 1;
			textures[i].offset = 2 * i;
		}
	}

	~fixture_t() {
		Free( d_vertices );
		Free( d_triangles );
		Free( d_materials );
		Free( d_lights );
		Free( d_node );
		Free( d_indices );
		Free( d_textures );
		Free( d_texels );
	}

	void Upload() {
		::Upload( d_vertices, vertices, sizeof( vertices ) );
		::Upload( d_triangles, triangles, sizeof( triangles ) );
		::Upload( d_materials, materials, sizeof( materials ) );
		::Upload( d_lights, lights, sizeof( lights ) );
		::Upload( d_node, &node, sizeof( node ) );
		::Upload( d_indices, indices, sizeof( indices ) );
		::Upload( d_textures, textures, sizeof( textures ) );
		::Upload( d_texels, texels, sizeof( texels ) );
	}

	// PathTracingKernel<<<grid, block>>>( ... ) with the CUDA default NULL trailing buffers
	void PathTrace( int numLights, cl_mem framebuffer, const ptRenderParams_t &params, cl_mem radiance = NULL,
		cl_mem guide = NULL, cl_mem diffuse = NULL, cl_mem specular = NULL, cl_mem volume = NULL ) {
		SetArgs( clTest.program.kernels[PT_CL_PATHTRACING] )( d_vertices )( d_triangles )( d_node )( d_indices )( d_materials )
			( d_textures )( d_texels )( numLights ? d_lights : nullBuffer )( (cl_int)numLights )( framebuffer )( params )
			( radiance )( guide )( diffuse )( specular )( volume );
		CL_CHECK( PT_CL_Launch2D( clTest.program, clTest.queue, PT_CL_PATHTRACING, params.width, params.height ) );
		CL_CHECK( clFinish( clTest.queue ) );
	}

	// TriangleDrawRayTracedKernel<<<1, 1>>>( ..., NULL, 0, device, params )
	void Whitted( cl_mem framebuffer, const ptRenderParams_t &params ) {
		SetArgs( clTest.program.kernels[PT_CL_TRIANGLE_RAYTRACED] )( d_vertices )( d_triangles )( d_node )( d_indices )( d_materials )
			( d_textures )( d_texels )( nullBuffer )( (cl_int)0 )( framebuffer )( params );
		CL_CHECK( PT_CL_Launch2D( clTest.program, clTest.queue, PT_CL_TRIANGLE_RAYTRACED, params.width, params.height ) );
		CL_CHECK( clFinish( clTest.queue ) );
	}
};

/*
========================
Sample
========================
*/
static std::vector<float> Sample( fixture_t &fixture, float height, float boost, bool selectTwo = false ) {
	const int count = 131072;
	fixture.Upload();
	cl_mem d_result = Allocate<float>( count, 0 );
	SetArgs( k_areaSamples )( fixture.d_vertices )( fixture.d_triangles )( fixture.d_materials )( fixture.d_lights )( fixture.d_node )
		( fixture.d_indices )( fixture.d_textures )( fixture.d_texels )( height )( boost )( (cl_int)( selectTwo ? 1 : 0 ) )( d_result )
		( (cl_int)count )( g_rayOffset );
	Run1D( k_areaSamples, count, 256 );
	std::vector<float> result( count );
	Download( result.data(), d_result, count * sizeof( float ) );
	Free( d_result );
	return result;
}

/*
========================
Mean
========================
*/
static double Mean( const std::vector<float> &values ) {
	double total = 0.0;
	for ( size_t i = 0; i < values.size(); i++ ) total += values[i];
	return total / values.size();
}

/*
========================
ReferenceIntegral
========================
*/
static double ReferenceIntegral( double height, bool vertexMask = false, bool textured = false ) {
	const int n = 700;
	double total = 0.0;
	for ( int i = 0; i < n; i++ ) {
		const double root = std::sqrt( ( i + 0.5 ) / n );
		for ( int j = 0; j < n; j++ ) {
			const double r = ( j + 0.5 ) / n;
			const double b0 = 1.0 - root, b1 = root * ( 1.0 - r ), b2 = root * r;
			if ( vertexMask && b1 + b2 < 0.5 ) continue;
			const double x = -b0 + b1, y = -b0 - b1 + b2;
			const double dist2 = x * x + y * y + height * height;
			const double emission = textured ? std::pow( ( 128.0 / 255.0 ) * ( 1.0 - b1 ) + b1, 2.2 ) : 1.0;
			total += emission * 2.0 * height * height / ( 3.141592653589793 * dist2 * dist2 );
		}
	}
	return total / ( n * n );
}

/*
========================
Helpers
========================
*/
static std::vector<float> Helpers( fixture_t &fixture ) {
	fixture.Upload();
	cl_mem d_result = Allocate<float>( 6, 0 );
	SetArgs( k_helperChecks )( fixture.d_vertices )( fixture.d_triangles )( fixture.d_materials )( fixture.d_lights )( fixture.d_node )
		( fixture.d_indices )( fixture.d_textures )( fixture.d_texels )( d_result )( g_rayOffset );
	Run1D( k_helperChecks, 1, 1 );
	std::vector<float> result( 6 );
	Download( result.data(), d_result, 6 * sizeof( float ) );
	Free( d_result );
	return result;
}

/*
========================
TracePath
========================
*/
static double TracePath( fixture_t &fixture, int maxDepth, int maxLightSamples, float indirectProb, float emissionBoost,
	float expectedGuideDepth = 1.0f, int expectedHistoryValid = 1, int samplesPerPixel = 1,
	float fireflyClamp = 0.0f, float volDensity = 0.0f, double *meanResidual = NULL, double *meanVolume = NULL ) {
	fixture.Upload();
	ptRenderParams_t params = {};
	params.camPos[2] = 1.0f;
	params.camForward[2] = -1.0f;
	params.camRight[0] = 1.0f;
	params.camUp[1] = 1.0f;
	params.width = params.height = 256;
	params.captureTargetFrames = 1;
	params.samplesPerPixel = samplesPerPixel;
	params.maxDepth = maxDepth;
	params.maxLightSamples = maxLightSamples;
	params.indirectProb = indirectProb;
	params.rayOffset = 0.0001f;
	params.emissionBoost = emissionBoost;
	params.specularBoost = 1.0f;
	params.fireflyClamp = fireflyClamp;
	params.volDensity = volDensity;
	params.volSteps = 8;

	const int pixels = params.width * params.height;
	cl_mem d_framebuffer = Allocate<float>( pixels * 4, 0 );
	Memset( d_framebuffer, 0, pixels * 4 * sizeof( float ) );
	fixture.PathTrace( 1, d_framebuffer, params );
	std::vector<float> framebuffer( pixels * 4 );
	Download( framebuffer.data(), d_framebuffer, framebuffer.size() * sizeof( float ) );
	cl_mem d_guide = Allocate<ptClDenoiseGuide_t>( pixels, 0 );
	cl_mem d_radiance = Allocate<float>( pixels * 4, 0 );
	cl_mem d_diffuse = Allocate<float>( pixels * 4, 0 );
	cl_mem d_specular = Allocate<float>( pixels * 4, 0 );
	cl_mem d_volume = Allocate<float>( pixels * 4, 0 );
	Memset( d_guide, 0xff, pixels * sizeof( ptClDenoiseGuide_t ) );
	Memset( d_framebuffer, 0, pixels * 4 * sizeof( float ) );
	fixture.PathTrace( 1, d_framebuffer, params, d_radiance, d_guide, d_diffuse, d_specular, d_volume );
	std::vector<float> guided( pixels * 4 ), radiance( pixels * 4 );
	std::vector<float> diffuse( pixels * 4 ), specular( pixels * 4 ), volume( pixels * 4 );
	std::vector<ptClDenoiseGuide_t> guide( pixels );
	Download( guided.data(), d_framebuffer, guided.size() * sizeof( float ) );
	Download( guide.data(), d_guide, guide.size() * sizeof( ptClDenoiseGuide_t ) );
	Download( radiance.data(), d_radiance, radiance.size() * sizeof( float ) );
	Download( diffuse.data(), d_diffuse, diffuse.size() * sizeof( float ) );
	Download( specular.data(), d_specular, specular.size() * sizeof( float ) );
	Download( volume.data(), d_volume, volume.size() * sizeof( float ) );
	double residualTotal = 0.0, volumeTotal = 0.0;
	for ( int i = 0; i < pixels * 4; i++ ) {
		CheckNear( "guide generation preserves radiance", guided[i], framebuffer[i], 0.0 );
		CheckNear( "fresh radiance", radiance[i], framebuffer[i], 0.0 );
		if ( i % 4 != 3 ) {
			if ( fireflyClamp > 0.0f && radiance[i] > fireflyClamp ) {
				std::fprintf( stderr, "Firefly clamp exceeded at %d\n", i );
				std::exit( 1 );
			}
			if ( i % 4 == 0 ) residualTotal += radiance[i] - diffuse[i] - specular[i];
			if ( i % 4 == 0 ) volumeTotal += volume[i];
			if ( !std::isfinite( diffuse[i] ) || !std::isfinite( specular[i] ) || !std::isfinite( volume[i] )
				|| diffuse[i] < 0.0f || specular[i] < 0.0f || volume[i] < 0.0f
				|| diffuse[i] + specular[i] + volume[i] > radiance[i] + 1e-5f ) {
				std::fprintf( stderr, "Invalid diffuse/specular/volume decomposition at %d\n", i );
				std::exit( 1 );
			}
			if ( volDensity == 0.0f ) CheckNear( "disabled volume has zero signal", volume[i], 0.0, 0.0 );
			if ( expectedGuideDepth > 0.0f && volDensity == 0.0f ) {
				const float emission = fixture.materials[1].emission[i % 4] * emissionBoost;
				CheckNear( "surface signals plus primary emission conserve radiance", diffuse[i] + specular[i] + emission,
					radiance[i], 2e-5 );
				if ( fixture.materials[1].metallic == 1.0f ) CheckNear( "metal has no diffuse signal", diffuse[i], 0.0, 0.0 );
			}
		} else {
			CheckNear( "diffuse alpha initialized", diffuse[i], 1.0, 0.0 );
			CheckNear( "specular alpha initialized", specular[i], 1.0, 0.0 );
			CheckNear( "volume alpha initialized", volume[i], 1.0, 0.0 );
		}
	}
	if ( meanResidual ) *meanResidual = residualTotal / pixels;
	if ( meanVolume ) *meanVolume = volumeTotal / pixels;
	const bool visibleLayer = fixture.node.primitiveCount > 0
		&& ( fixture.materials[1].alphaTest <= 0.0f || fixture.materials[1].albedo[3] >= fixture.materials[1].alphaTest );
	for ( int i = 0; i < pixels; i++ ) {
		CheckNear( "first surface guide depth", guide[i].depth, expectedGuideDepth, 1e-6 );
		CheckNear( "first visible layer volume depth", guide[i].volumeDepth, visibleLayer ? 1.0 : 0.0, 1e-6 );
		const double normalLength = guide[i].normal[0] * guide[i].normal[0]
			+ guide[i].normal[1] * guide[i].normal[1] + guide[i].normal[2] * guide[i].normal[2];
		CheckNear( "first visible layer normal length", normalLength, visibleLayer ? 1.0 : 0.0, 1e-6 );
		CheckNear( "guide history eligibility", guide[i].historyValid, expectedGuideDepth > 0.0f ? expectedHistoryValid : 0, 0.0 );
		if ( expectedGuideDepth > 0.0f ) {
			CheckNear( "guide world position", guide[i].position[2], 0.0, 1e-6 );
			CheckNear( "guide material", guide[i].materialIndex, 1, 0.0 );
			CheckNear( "guide modulation color", guide[i].albedo[0],
				fmaxf( 0.04f, fixture.materials[1].albedo[0] * ( 1.0f - fixture.materials[1].metallic ) ), 1e-6 );
			CheckNear( "coverage classification", guide[i].coverage, expectedHistoryValid ? PT_DENOISE_STATIC : PT_DENOISE_DYNAMIC, 0.0 );
		}
	}
	std::vector<float> accumulated( pixels * 4, 0.25f );
	::Upload( d_framebuffer, accumulated.data(), accumulated.size() * sizeof( float ) );
	params.frameIndex = 4;
	fixture.PathTrace( 1, d_framebuffer, params, d_radiance, d_guide );
	Download( accumulated.data(), d_framebuffer, accumulated.size() * sizeof( float ) );
	Download( radiance.data(), d_radiance, radiance.size() * sizeof( float ) );
	for ( int i = 0; i < pixels * 4; i++ ) {
		CheckNear( "fresh samples are independent of progressive mean", radiance[i], framebuffer[i], 0.0 );
		if ( i % 4 != 3 ) CheckNear( "raw progressive mean preserved", accumulated[i], ( 1.0f + framebuffer[i] ) / 5.0f, 1e-6 );
	}
	Free( d_guide );
	Free( d_radiance );
	Free( d_diffuse );
	Free( d_specular );
	Free( d_volume );
	Free( d_framebuffer );
	double total = 0.0;
	for ( int i = 0; i < pixels; i++ ) total += framebuffer[i * 4];
	return total / pixels;
}

/*
========================
OverlayIndirect
========================
*/
static void OverlayIndirect( fixture_t &fixture, cl_mem device ) {
	SetArgs( k_overlayIndirect )( fixture.d_vertices )( fixture.d_triangles )( fixture.d_materials )( fixture.d_node )( fixture.d_indices )
		( fixture.d_textures )( fixture.d_texels )( device )( g_rayOffset );
	Run1D( k_overlayIndirect, 1, 1 );
}

/*
========================
CheckWeaponAndFx
========================
*/
static void CheckWeaponAndFx() {
	fixture_t fixture;
	for ( int i = 0; i < 6; i++ ) {
		fixture.vertices[i].position[0] *= 1000;
		fixture.vertices[i].position[1] *= 1000;
		fixture.vertices[i].position[2] = i < 3 ? 1 : 0;
	}
	fixture.node.bounds[0] = fixture.node.bounds[1] = -100000;
	fixture.node.bounds[3] = fixture.node.bounds[4] = 100000;
	fixture.node.bounds[2] = 0;
	fixture.node.bounds[5] = 1;
	fixture.node.primitiveCount = 2;
	fixture.triangles[0].flags = PT_TRI_NO_OCCLUDE | PT_TRI_WEAPON;
	fixture.triangles[1].flags = PT_TRI_OPAQUE;
	ptMaterial_t &front = fixture.materials[0];
	front.noShadows = 1;
	front.albedo[3] = 0;
	for ( int c = 0; c < 3; c++ ) {
		front.albedo[c] = 0.001f;
		front.emission[c] = 0.2f;
		fixture.materials[1].emission[c] = 0.7f;
	}
	ptRenderParams_t params = {};
	params.width = params.height = params.samplesPerPixel = params.maxDepth = 1;
	params.camPos[2] = 3;
	params.camForward[2] = -1;
	params.camUp[1] = params.camRight[0] = 1;
	params.rayOffset = 0.0001f;
	params.emissionBoost = 1;
	cl_mem device = Allocate<float>( 4, 0 );
	cl_mem guide = Allocate<ptClDenoiseGuide_t>( 1, 0 );
	float result[4];
	const auto render = [&]() {
		fixture.Upload();
		fixture.PathTrace( 0, device, params, NULL, guide );
		Download( result, device, sizeof( result ) );
	};
	render();
	CheckNear( "dark noshadows weapon remains opaque", result[0], 0.2, 1e-6 );
#ifdef PT_PHYSICAL
	params.physicalIor = 1.5f;
	params.physicalMetersPerUnit = 0.0254f;
	render();
	CheckNear( "physical dark weapon remains opaque", result[0], 0.2, 1e-6 );
	params.physicalIor = 0;
#endif
	front.decalOverlay = 1;
	render();
	CheckNear( "explicit dark decal retains pass-through", result[0], 0.7, 1e-6 );
	front.decalOverlay = 0;
	front.isAmbientOnly = 1;
	front.blendMode = PT_BLEND_ADD;
	for ( int c = 0; c < 3; c++ ) {
		front.albedo[c] = 0.4f;
		front.emission[c] = fixture.materials[1].emission[c] = 0;
	}
	render();
	CheckNear( "ONE ONE additive ignores zero texture alpha", result[0], 0.4, 1e-6 );
	front.additiveUsesAlpha = 1;
	render();
	CheckNear( "SRC_ALPHA ONE respects zero alpha", result[0], 0, 1e-6 );
	front.albedo[3] = 0.25f;
	render();
	CheckNear( "SRC_ALPHA ONE respects partial alpha", result[0], 0.1, 1e-6 );
	front.additiveUsesAlpha = PT_ADDITIVE_LOCAL_MASK;
	front.albedo[3] = 1;
	front.additiveMaskTexture = 0;
	for ( int i = 0; i < 3; i++ ) fixture.vertices[i].texcoord[0] = 0.25f;
	fixture.texels[0][3] = fixture.texels[0][7] = 0;
	for ( int c = 0; c < 3; c++ ) fixture.materials[1].emission[c] = 0.7f;
	render();
	CheckNear( "DST_ALPHA ONE zero mask preserves receiver", result[0], 0.7, 1e-6 );
	for ( int capture : {0, 1} ) {
		params.captureTargetFrames = capture;
		render();
		ptClDenoiseGuide_t hostGuide;
		Download( &hostGuide, guide, sizeof( hostGuide ) );
		CheckNear( "invisible beam preserves receiver surface guide", hostGuide.depth, 3, 1e-6 );
		CheckNear( "invisible beam preserves first visible volume layer", hostGuide.volumeDepth, capture ? 3 : 0, 1e-6 );
	}
	const auto checkMasked = [&]( const char *label, double expected ) {
		for ( int capture : {0, 1} ) {
			params.captureTargetFrames = capture;
			render();
			CheckNear( label, result[0], expected, 2e-6 );
			fixture.Whitted( device, params );
			Download( result, device, sizeof( result ) );
			CheckNear( label, result[0], expected, 2e-6 );
		}
		params.captureTargetFrames = 0;
	};
	checkMasked( "masked additive zero alpha in PT and Whitted", 0.7 );
	fixture.texels[0][3] = 128;
	fixture.texels[0][7] = 255;
	fixture.texels[1][3] = fixture.texels[1][7] = 0;
	front.albedoTexture = 1;
	front.albedo[3] = 0;
	front.texTransform[2] = 0.5f;
	front.useVertexColor = 1;
	for ( int i = 0; i < 3; i++ ) fixture.vertices[i].color[3] = 0.25f;
	const double halfMask = 128.0 / 255.0;
	checkMasked( "mask UV independent of dust UV and source alpha", 0.7 + 0.4 * halfMask );
	front.additiveMaskVertexColor = 1;
	checkMasked( "mask vertex alpha", 0.7 + 0.4 * halfMask * 0.25 );
	front.additiveMaskVertexColor = 2;
	checkMasked( "mask inverse vertex alpha", 0.7 + 0.4 * halfMask * 0.75 );
	front.additiveMaskVertexColor = 0;
	front.additiveMaskAlpha = 2;
	checkMasked( "mask alpha saturates after texture modulation", 1.1 );
	front.additiveMaskVertexColor = 2;
	front.additiveMaskAlpha = 0.5f;
	checkMasked( "mask stage alpha", 0.7 + 0.4 * halfMask * 0.75 * 0.5 );
	front.additiveMaskTransform[2] = 0.5f;
	checkMasked( "mask independent animated transform", 0.85 );
#ifdef PT_PHYSICAL
	params.physicalIor = 1.5f;
	front.emissiveOverlay = 1;
	checkMasked( "physical masked additive capture and realtime", 0.85 );
	params.physicalIor = 0;
	front.emissiveOverlay = 0;
#endif
	front.additiveMaskTexture = -1;
	checkMasked( "unavailable local mask omits only overlay", 0.7 );
	front.albedoTexture = -1;
	front.texTransform[2] = 0;
	front.useVertexColor = 0;
	for ( int i = 0; i < 3; i++ ) fixture.vertices[i].color[3] = 1;
	front.additiveUsesAlpha = PT_ADDITIVE_SOURCE_ALPHA;
	front.blendMode = PT_BLEND_ALPHA;
	front.albedo[3] = 0;
	for ( int c = 0; c < 3; c++ ) {
		front.albedo[c] = 0;
		fixture.materials[1].emission[c] = 0.7f;
	}
	render();
	CheckNear( "unsupported FX overlay preserves receiver", result[0], 0.7, 1e-6 );
#ifdef PT_PHYSICAL
	params.physicalIor = 1.5f;
	render();
	CheckNear( "physical unsupported FX overlay preserves receiver", result[0], 0.7, 1e-6 );
	params.physicalIor = 0;
#endif
	for ( int c = 0; c < 3; c++ ) {
		front.albedo[c] = 0.4f;
		fixture.materials[1].emission[c] = 0;
	}
	front.blendMode = PT_BLEND_ADD;
	front.albedo[3] = 0.25f;
#ifdef PT_PHYSICAL
	params.physicalIor = 1.5f;
	params.emissionBoost = 5;
	front.emissiveOverlay = 1;
	render();
	CheckNear( "physical additive FX calibrated radiance", result[0], 0.5, 1e-6 );
	front.blendMode = PT_BLEND_ALPHA;
	render();
	CheckNear( "physical alpha-over flame calibrated radiance", result[0], 0.5, 1e-6 );
#endif
	Free( device );
	Free( guide );
}

/*
========================
CheckEmissionStages
========================
*/
static void CheckEmissionStages() {
	fixture_t fixture;
	ptMaterial_t &material = fixture.materials[0];
	for ( int c = 0; c < 3; c++ ) {
		material.albedo[c] = 0;
		material.emission[c] = 0.2f + 0.1f * c;
	}
	const double directBaseline = Mean( Sample( fixture, 1, 1 ) );
	ptRenderParams_t params = {};
	params.width = params.height = params.samplesPerPixel = params.maxDepth = 1;
	params.camPos[2] = 1;
	params.camForward[2] = -1;
	params.camUp[1] = params.camRight[0] = 1;
	params.rayOffset = 0.0001f;
	params.emissionBoost = 2;
	cl_mem device = Allocate<float>( 4, 0 );
	const auto check = [&]( const char *label, double factor ) {
		CheckNear( label, Mean( Sample( fixture, 1, 1 ) ), directBaseline * factor, 2e-6 );
		CheckNear( label, Helpers( fixture )[3], 0.4 * factor, 2e-6 );
		for ( int physical = 0; physical < 2; physical++ ) {
#ifdef PT_PHYSICAL
			params.physicalIor = physical ? 1.5f : 0;
			params.physicalMetersPerUnit = 0.0254f;
#else
			if ( physical ) continue;
#endif
			for ( int capture : {0, 1} ) {
				params.captureTargetFrames = capture;
				fixture.PathTrace( 0, device, params );
				float result[4];
				Download( result, device, sizeof( result ) );
				for ( int c = 0; c < 3; c++ ) {
					CheckNear( label, result[c], material.emission[c] * 2 * factor, 2e-6 );
				}
				fixture.Whitted( device, params );
				Download( result, device, sizeof( result ) );
				for ( int c = 0; c < 3; c++ ) {
					CheckNear( label, result[c], material.emission[c] * 2 * factor, 2e-6 );
				}
			}
		}
	};
	material.emissionTexture = 1;
	material.texTransform[0] = material.texTransform[4] = 0;
	material.texTransform[2] = 0.25f;
	material.texTransform[5] = 0.5f;
	material.emissionTransform[2] = 0.75f;
	material.emissionTransform[5] = 0.5f;
	check( "glow transform independent of diffuse in every emission path", 1 );
	material.emissionTransform[2] = 0.25f;
	check( "animated glow transform and sRGB decoding", std::pow( 128.0 / 255.0, 2.2 ) );
	material.emissionTexture = 0;
	material.emissionUsesAlpha = 1;
	material.emissionAlpha = 0;
	check( "faded glow is invisible and emits no light", 0 );
	material.emissionAlpha = 0.5f;
	const double mask = 64.0 / 255.0;
	check( "SRC_ALPHA glow texture and stage alpha", mask * 0.5 );
	material.emissionUsesAlpha = 0;
	material.emissionAlpha = 0;
	check( "ONE ONE glow ignores texture and stage alpha", 1 );
	material.emissionVertexColor = 1;
	for ( int i = 0; i < 3; i++ ) {
		for ( int c = 0; c < 4; c++ ) fixture.vertices[i].color[c] = 0.25f;
	}
	check( "glow vertex RGB without source alpha weighting", std::pow( 0.25, 2.2 ) );
	material.emissionVertexColor = 2;
	check( "glow inverse vertex RGB", std::pow( 0.75, 2.2 ) );
	material.emissionUsesAlpha = 1;
	material.emissionAlpha = 0.5f;
	check( "glow inverse vertex RGBA with source alpha weighting", std::pow( 0.75, 2.2 ) * mask * 0.5 * 0.75 );
	material.emissionTexture = -1;
	material.emissionVertexColor = 0;
	material.emissionAlpha = 0.25f;
	check( "untextured glow alpha weighting", 0.25 );
	Free( device );
}

/*
========================
CheckInverseDecals
========================
*/
static void CheckInverseDecals() {
	fixture_t fixture;
	for ( int i = 0; i < 6; i++ ) {
		fixture.vertices[i].position[0] *= 1000;
		fixture.vertices[i].position[1] *= 1000;
		fixture.vertices[i].position[2] = i < 3 ? 1.0f : 0.0f;
	}
	fixture.node.bounds[0] = fixture.node.bounds[1] = -100000;
	fixture.node.bounds[3] = fixture.node.bounds[4] = 100000;
	fixture.node.bounds[2] = 0;
	fixture.node.bounds[5] = 1;
	fixture.node.primitiveCount = 2;
	fixture.triangles[0].flags = PT_TRI_NO_OCCLUDE;
	fixture.triangles[1].flags = PT_TRI_OPAQUE;
	ptMaterial_t &decal = fixture.materials[0];
	decal.isAmbientOnly = decal.noShadows = 1;
	decal.blendMode = PT_BLEND_MODULATE_INVERSE;
	decal.albedoTexture = 0;
	for ( int c = 0; c < 3; c++ ) {
		decal.emission[c] = 0;
		fixture.materials[1].albedo[c] = 0;
		fixture.materials[1].emission[c] = 0.3f + c * 0.2f;
	}
	ptRenderParams_t params = {};
	params.width = params.height = params.samplesPerPixel = params.maxDepth = 1;
	params.camPos[2] = 3;
	params.camForward[2] = -1;
	params.camUp[1] = params.camRight[0] = 1;
	params.rayOffset = 0.0001f;
	params.emissionBoost = 1;
	cl_mem device = Allocate<float>( 4, 0 );
	cl_mem guide = Allocate<ptClDenoiseGuide_t>( 1, 0 );
	float result[4];
	const unsigned char sources[][3] = { {0, 0, 0}, {0, 192, 255}, {128, 128, 128}, {255, 255, 255} };
	for ( const auto &source : sources ) {
		for ( int vertexColor = 0; vertexColor < 2; vertexColor++ ) {
			decal.useVertexColor = vertexColor;
			const float stageTint = vertexColor ? 0.8f : 1.0f;
			for ( int i = 0; i < 3; i++ ) {
				fixture.vertices[i].color[0] = fixture.vertices[i].color[1] = fixture.vertices[i].color[2] = 0.5f;
			}
			for ( int c = 0; c < 3; c++ ) decal.albedo[c] = std::pow( stageTint, 2.2f );
			for ( int alpha : { 0, 255 } ) {
				for ( int i = 0; i < 2; i++ ) {
					for ( int c = 0; c < 3; c++ ) fixture.texels[0][i * 4 + c] = source[c];
					fixture.texels[0][i * 4 + 3] = alpha;
				}
				fixture.Upload();
				Memset( device, 0, 4 * sizeof( float ) );
				fixture.PathTrace( 0, device, params, NULL, guide );
				Download( result, device, sizeof( result ) );
				for ( int c = 0; c < 3; c++ ) {
					const double sourceGamma = source[c] / 255.0 * stageTint * ( vertexColor ? 0.5 : 1 );
					const double expected = fixture.materials[1].emission[c] * std::pow( 1 - sourceGamma, 2.2 );
					CheckNear( "inverse decal primary composition ignores source alpha", result[c], expected, 2e-6 );
				}
				ptClDenoiseGuide_t hostGuide;
				Download( &hostGuide, guide, sizeof( hostGuide ) );
				CheckNear( "inverse decal uses raw progressive fallback", hostGuide.depth, 0, 0 );
				OverlayIndirect( fixture, device );
				Download( result, device, sizeof( result ) );
				for ( int c = 0; c < 3; c++ ) {
					const double sourceGamma = source[c] / 255.0 * stageTint * ( vertexColor ? 0.5 : 1 );
					CheckNear( "inverse decal indirect composition", result[c],
						fixture.materials[1].emission[c] * std::pow( 1 - sourceGamma, 2.2 ), 2e-6 );
				}
				fixture.Whitted( device, params );
				Download( result, device, sizeof( result ) );
				for ( int c = 0; c < 3; c++ ) {
					const double sourceGamma = source[c] / 255.0 * stageTint * ( vertexColor ? 0.5 : 1 );
					CheckNear( "inverse decal Whitted composition", result[c],
						fixture.materials[1].emission[c] * std::pow( 1 - sourceGamma, 2.2 ), 2e-6 );
				}
			}
		}
	}
	Free( device );
	Free( guide );
}

/*
========================
main
========================
*/
int main() {
	const int init = PT_CL_TestInit( "OpenCL lighting test", testKernels );
	if ( init ) return init;
	{
		const int count = 4096;
		ptLight_t lights[64] = {};
		for ( int i = 0; i < 64; i++ ) {
			lights[i].type = PT_LIGHT_POINT;
			lights[i].position[0] = i % 11 - 5.0f;
			lights[i].position[1] = i % 7 - 3.0f;
			lights[i].position[2] = i % 5 + 1.0f;
			lights[i].color[0] = lights[i].color[1] = lights[i].color[2] = ( i % 4 ) * 0.25f;
			lights[i].intensity = 1.0f;
			lights[i].radius = 10.0f;
			lights[i].projectedTextureIndex = -1;
		}
		cl_mem d_lights = Allocate<ptLight_t>( 64 );
		cl_mem d_results = Allocate<int>( count );
		Upload( d_lights, lights, sizeof( lights ) );
		cl_kernel kernel = TestKernel( "ReservoirChecks" );
		for ( int numLights : { 0, 1, 2, 64 } ) {
			SetArgs( kernel )( d_lights )( numLights )( d_results );
			Run1D( kernel, count, 64 );
			std::vector<int> results( count );
			Download( results.data(), d_results, results.size() * sizeof( int ) );
			for ( int value : results ) CheckNear( "reservoir picks/PDF/RNG match reference", value, 0, 0 );
		}
		clReleaseKernel( kernel );
		Free( d_results );
		Free( d_lights );
	}
	k_areaSamples = TestKernel( "AreaSamples" );
	k_helperChecks = TestKernel( "HelperChecks" );
	k_projectionChecks = TestKernel( "ProjectionChecks" );
	k_overlayIndirect = TestKernel( "CheckOverlayIndirect" );
	CheckEmissionStages();
	CheckInverseDecals();
	CheckWeaponAndFx();
	g_rayOffset = 0.0001f;

	fixture_t fixture;
	const std::vector<float> baseline = Sample( fixture, 1.0f, 1.0f );
	const double reference = ReferenceIntegral( 1.0 );
	std::printf( "Triangle lighting: GPU %.6f, numerical reference %.6f\n", Mean( baseline ), reference );
	CheckNear( "area integral", Mean( baseline ), reference, 0.002 );
	CheckNear( "emission boost", Mean( Sample( fixture, 1.0f, 2.0f ) ), 2.0 * Mean( baseline ), 1e-5 );
	CheckNear( "two-sided emitter", Mean( Sample( fixture, -1.0f, 1.0f ) ), reference, 0.002 );
	CheckNear( "distant emitter", Mean( Sample( fixture, 10.0f, 1.0f ) ), ReferenceIntegral( 10.0 ), 0.00002 );
	CheckNear( "weighted light selection", Mean( Sample( fixture, 1.0f, 1.0f, true ) ), 2.0 * reference, 0.006 );

	ptMaterial_t &material = fixture.materials[0];
	material.emissionUsesAlpha = 1;
	material.emissionAlpha = 0;
	CheckNear( "faded glow emits no sampled light", Mean( Sample( fixture, 1.0f, 1.0f ) ), 0.0, 1e-8 );
	material.emissionUsesAlpha = 0;
	material.emissionAlpha = 1;
	material.emissionTexture = 1;
	material.emissionTransform[0] = material.emissionTransform[4] = 0.0f;
	material.emissionTransform[2] = 0.25f;
	material.emissionTransform[5] = 0.5f;
	const double halfGray = std::pow( 128.0 / 255.0, 2.2 );
	CheckNear( "emission texture", Mean( Sample( fixture, 1.0f, 1.0f ) ), Mean( baseline ) * halfGray, 1e-5 );
	material.emissionTransform[2] = 0.75f;
	CheckNear( "emission texture transform", Mean( Sample( fixture, 1.0f, 1.0f ) ), Mean( baseline ), 1e-5 );
	material.emissionTransform[0] = material.emissionTransform[4] = 1.0f;
	material.emissionTransform[2] = material.emissionTransform[5] = 0.0f;
	fixture.vertices[0].texcoord[0] = fixture.vertices[2].texcoord[0] = 0.25f;
	fixture.vertices[1].texcoord[0] = 0.75f;
	for ( int i = 0; i < 3; i++ ) fixture.vertices[i].texcoord[1] = 0.5f;
	CheckNear( "interpolated emission texture", Mean( Sample( fixture, 1.0f, 1.0f ) ),
		ReferenceIntegral( 1.0, false, true ), 0.002 );
	material.albedoTexture = 0;
	material.alphaTest = 0.5f;
	material.texTransform[0] = material.texTransform[4] = 0.0f;
	material.texTransform[5] = 0.5f;
	material.texTransform[2] = 0.25f;
	CheckNear( "texture alpha mask", Mean( Sample( fixture, 1.0f, 1.0f ) ), 0.0, 1e-8 );
	material.texTransform[2] = 0.75f;
	material.emissionTransform[0] = material.emissionTransform[4] = 0.0f;
	material.emissionTransform[2] = 0.75f;
	material.emissionTransform[5] = 0.5f;
	CheckNear( "passing texture alpha", Mean( Sample( fixture, 1.0f, 1.0f ) ), Mean( baseline ), 1e-5 );
	material.albedo[3] = 0.4f;
	CheckNear( "material alpha mask", Mean( Sample( fixture, 1.0f, 1.0f ) ), 0.0, 1e-8 );
	material.albedo[3] = 1.0f;
	material.albedoTexture = material.emissionTexture = -1;
	material.texTransform[0] = material.texTransform[4] = 1.0f;
	material.texTransform[2] = material.texTransform[5] = 0.0f;
	material.useVertexColor = 1;
	fixture.vertices[0].color[3] = 0.0f;
	CheckNear( "interpolated vertex alpha mask", Mean( Sample( fixture, 1.0f, 1.0f ) ), ReferenceIntegral( 1.0, true ), 0.002 );
	material.useVertexColor = 2;
	CheckNear( "inverse vertex alpha emitter mask", Mean( Sample( fixture, 1.0f, 1.0f ) ),
		ReferenceIntegral( 1.0 ) - ReferenceIntegral( 1.0, true ), 0.002 );

	material.useVertexColor = 0;
	material.alphaTest = 0.0f;
	fixture.node.bounds[0] = fixture.node.bounds[1] = -100.0f;
	fixture.node.bounds[3] = fixture.node.bounds[4] = 100.0f;
	fixture.node.bounds[5] = 0.5f;
	fixture.node.primitiveCount = 2;
	CheckNear( "opaque blocker", Mean( Sample( fixture, 1.0f, 1.0f ) ), 0.0, 1e-8 );
	fixture.triangles[1].flags = 0;
	fixture.materials[1].alphaTest = 0.5f;
	fixture.materials[1].useVertexColor = 1;
	for ( int i = 3; i < 6; i++ ) fixture.vertices[i].color[3] = 0.2f;
	CheckNear( "transparent vertex-alpha shadow", Mean( Sample( fixture, 1.0f, 1.0f ) ), Mean( baseline ), 1e-5 );
	for ( int i = 3; i < 6; i++ ) fixture.vertices[i].color[3] = 1.0f;
	CheckNear( "opaque vertex-alpha shadow", Mean( Sample( fixture, 1.0f, 1.0f ) ), 0.0, 1e-8 );
	fixture.materials[1].alphaTest = 0.0f;
	fixture.materials[1].useVertexColor = 0;
	fixture.materials[1].transmission = 1.0f;
	fixture.materials[1].ior = 1.0f;
	for ( int c = 0; c < 3; c++ ) fixture.materials[1].albedo[c] = 0.5f;
	CheckNear( "colored transmission shadow", Mean( Sample( fixture, 1.0f, 1.0f ) ), 0.5 * Mean( baseline ), 0.001 );
	fixture.node.primitiveCount = 1;
	for ( int c = 0; c < 3; c++ ) material.emission[c] = 0.4f;
	std::vector<float> helper = Helpers( fixture );
	if ( !( helper[0] > 0.0f ) ) {
		std::fprintf( stderr, "distant emitter has zero selection probability\n" );
		return 1;
	}
	CheckNear( "hemisphere rejection", helper[1], 0.0, 1e-8 );
	CheckNear( "zero-boost selection", helper[2], 0.0, 1e-8 );
	CheckNear( "indirect emission boost", helper[3], 0.8, 1e-6 );
	CheckNear( "sampled emitter suppression", helper[4], 0.0, 1e-8 );
	fixture.triangles[0].flags &= ~PT_TRI_AREA_LIGHT;
	helper = Helpers( fixture );
	CheckNear( "unrepresented emitter remains visible", helper[4], 0.8, 1e-6 );

	material.useVertexColor = 1;
	material.alphaTest = 0.5f;
	for ( int i = 0; i < 3; i++ ) fixture.vertices[i].color[3] = 0.2f;
	helper = Helpers( fixture );
	CheckNear( "indirect vertex alpha mask", helper[3], 0.0, 1e-8 );
	CheckNear( "shadow vertex alpha mask", helper[5], 1.0, 1e-8 );
	for ( int i = 0; i < 3; i++ ) fixture.vertices[i].color[3] = 1.0f;
	helper = Helpers( fixture );
	CheckNear( "opaque alpha-tested shadow", helper[5], 0.0, 1e-8 );

	cl_mem d_projection = Allocate<float>( 9, 0 );
	cl_mem d_light = Allocate<ptLight_t>( 1, 0 );
	SetArgs( k_projectionChecks )( fixture.d_textures )( fixture.d_texels )( d_light )( d_projection );
	Run1D( k_projectionChecks, 1, 1 );
	float projection[9];
	Download( projection, d_projection, sizeof( projection ) );
	Free( d_projection );
	Free( d_light );
	CheckNear( "projected texture", projection[0], halfGray, 1e-5 );
	CheckNear( "projected texture matrix", projection[1], 1.0, 1e-6 );
	CheckNear( "projected texture repeat", projection[2], halfGray, 1e-5 );
	CheckNear( "projected texture clamp", projection[3], 1.0, 1e-6 );
	CheckNear( "projected texture border", projection[4], 0.0, 1e-8 );
	CheckNear( "projected texture border filtering", projection[5], std::pow( 0.5, 2.2 ), 1e-5 );
	CheckNear( "untransformed light volume", projection[6], 0.0, 1e-8 );
	CheckNear( "falloff texture", projection[7], halfGray, 1e-5 );
	CheckNear( "no falloff texture", projection[8], 1.0, 1e-6 );

	material.alphaTest = 0.0f;
	material.useVertexColor = 0;
	for ( int c = 0; c < 3; c++ ) material.emission[c] = 1.0f;
	for ( int i = 0; i < 3; i++ ) fixture.vertices[i].position[2] = 2.0f;
	for ( int i = 3; i < 6; i++ ) fixture.vertices[i].position[2] = 0.0f;
	fixture.lights[0].position[2] = 2.0f;
	fixture.triangles[0].flags |= PT_TRI_AREA_LIGHT;
	fixture.triangles[1].flags = PT_TRI_OPAQUE;
	fixture.node.bounds[2] = 0.0f;
	fixture.node.bounds[5] = 2.0f;
	fixture.node.primitiveCount = 2;
	fixture.materials[1].transmission = 0.0f;
	for ( int c = 0; c < 3; c++ ) fixture.materials[1].albedo[c] = 1.0f;
	fixture.materials[1].roughness = 1.0f;
	const double direct = TracePath( fixture, 2, 1, 0.0f, 1.0f );
	const double bounce = TracePath( fixture, 2, 0, 0.0f, 1.0f );
	std::printf( "Path estimates: direct %.6f, bounce %.6f\n", direct, bounce );
	CheckNear( "path direct versus bounce", direct, bounce, 0.006 );
	CheckNear( "path emission boost", TracePath( fixture, 2, 1, 0.0f, 2.0f ), direct * 2.0, 1e-5 );
	CheckNear( "single-depth indirect emitter", TracePath( fixture, 1, 0, 1.0f, 1.0f ), bounce, 0.006 );
	CheckNear( "single-depth sampled emitter suppression", TracePath( fixture, 1, 1, 1.0f, 1.0f ), direct, 1e-5 );
	fixture.triangles[0].flags &= ~PT_TRI_AREA_LIGHT;
	CheckNear( "unrepresented path emitter", TracePath( fixture, 2, 1, 0.0f, 1.0f ), direct + bounce, 0.006 );

	TracePath( fixture, 2, 1, 0.0f, 1.0f, 1.0f, 1, 4 );
	TracePath( fixture, 2, 1, 0.0f, 1.0f, 1.0f, 1, 4, 0.01f );
	fixture.triangles[1].flags |= PT_TRI_NO_HISTORY;
	TracePath( fixture, 1, 1, 0.0f, 1.0f, 1.0f, 0 );
	fixture.triangles[1].flags &= ~PT_TRI_NO_HISTORY;
	fixture.materials[1].roughness = 0.1f;
	TracePath( fixture, 1, 1, 0.0f, 1.0f );
	fixture.materials[1].roughness = 1.0f;
	fixture.materials[1].metallic = 1.0f;
	TracePath( fixture, 1, 1, 0.0f, 1.0f );
	fixture.materials[1].metallic = 0.0f;
	fixture.materials[1].emission[0] = 0.1f;
	TracePath( fixture, 1, 1, 0.0f, 1.0f );
	fixture.materials[1].emission[0] = 0.0f;
	const ptLight_t areaLight = fixture.lights[0];
	fixture.lights[0] = ptLight_t();
	fixture.lights[0].type = PT_LIGHT_POINT;
	fixture.lights[0].position[2] = 1.5f;
	fixture.lights[0].intensity = 1.0f;
	fixture.lights[0].radius = 10.0f;
	fixture.lights[0].volumetric = 1.0f;
	fixture.lights[0].textureIndex = -1;
	fixture.lights[0].projectedTextureIndex = -1;
	fixture.lights[0].falloffTextureIndex = -1;
	for ( int c = 0; c < 3; c++ ) fixture.lights[0].color[c] = 1.0f;
	const double withoutVolume = TracePath( fixture, 1, 1, 0.0f, 1.0f );
	double volumeResidual = 0.0;
	double volumeSignal = 0.0;
	const double withVolume = TracePath( fixture, 1, 1, 0.0f, 1.0f, 1.0f, 1, 1, 0.0f, 0.1f, &volumeResidual, &volumeSignal );
	CheckNear( "volume is entirely separated from surface signals", withVolume - withoutVolume, volumeResidual, 1e-5 );
	CheckNear( "volume signal conserves scattering", volumeSignal, volumeResidual, 1e-5 );
	if ( volumeResidual <= 0.0001 ) {
		std::fprintf( stderr, "Volume regression must exercise nonzero scattering\n" );
		return 1;
	}
	fixture.lights[0] = areaLight;
	fixture.materials[1].transmission = 1.0f;
	TracePath( fixture, 1, 1, 0.0f, 1.0f, 0.0f );
	fixture.materials[1].transmission = 0.0f;
	fixture.materials[1].isAmbientOnly = 1;
	TracePath( fixture, 1, 1, 0.0f, 1.0f, 0.0f );
	fixture.materials[1].isAmbientOnly = 0;
	fixture.materials[1].alphaTest = 0.5f;
	fixture.materials[1].albedo[3] = 0.0f;
	TracePath( fixture, 1, 1, 0.0f, 1.0f, 0.0f );
	fixture.node.primitiveCount = 0;
	TracePath( fixture, 1, 1, 0.0f, 1.0f, 0.0f );

	std::puts( "OpenCL lighting regression checks passed" );
	return 0;
}
