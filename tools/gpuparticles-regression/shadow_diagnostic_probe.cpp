// The host of the shadow diagnostic probe.
//
// It runs the probe shader (shadow_diagnostic_probe.hlsl) on a WARP device. The
// shader includes the PRODUCTION shadow diagnostic header and calls the
// PRODUCTION gather and the PRODUCTION colour choice, so the code under test is
// the code the game runs.
//
// The oracle lives HERE, and it is INDEPENDENT: its own matrix arithmetic, its
// own projection, its own linearisation, its own cascade selection, its own
// range test, its own light space volume test and its own colour choice, all
// written out in C++ and never calling the shader's helpers. The shader's answer
// and the oracle's answer have to agree, case by case, at every camera angle.
//
// WHAT THE PROBE HOLDS FIXED
//
// The absolute world test points, the camera's position, the light space
// transforms, the cascade split distances and the shadow map's own reading are
// all the same for every camera angle. ONLY the camera's ViewProj rotates.
//
// The two cascades carry DIFFERENT light space transforms on purpose, so the
// coverage test has something to say: a point can be inside cascade 0's light
// space and outside cascade 1's, or the other way round. The two transforms are
// not nested - cascade 0 is narrow along x and wide along z, cascade 1 is the
// other way round - so all four combinations (both, only 0, only 1, neither)
// are reachable.
//
// WHAT THE EXIT CODE MEANS
//
// It is the ASSERTION result of the probe's own hypotheses: the oracle and the
// shader agree, and the expected observations hold (the light space coverage
// does not move with the camera, and the cascade selection does).
//
// It is NOT a statement that the production code is correct, and it does NOT
// change the production's shadow. The probe's subject is the DIAGNOSTIC.
//
// Nothing here touches game data, MO2 or the game itself.

// d3d11.h pulls in Windows.h, whose max/min macros would break std::min below.
#define NOMINMAX
#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")

// ---------------------------------------------------------------------------
// The small vector and matrix helpers.
// ---------------------------------------------------------------------------

struct Vec2
{
	float x = 0.0f;
	float y = 0.0f;
};

struct Vec3
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

struct Vec4
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 0.0f;
};

// A 4x4 matrix in the XMMATRIX memory layout: m[row * 4 + column]. The C++ side
// of Community Shaders writes its matrices with XMStoreFloat4x4, so this is the
// layout the shader sees.
//
// The two multiplications below are the two ways a shader can consume such a
// matrix, and which one applies depends on how the shader declares it:
//
//   MulColumnVector - the shader declares the matrix row_major (the camera's
//                     view projection does), so mul(matrix, vector) is the
//                     ordinary matrix times vector.
//   MulRowVector    - the shader declares the matrix column_major (the
//                     directional shadow projection does), so mul(matrix,
//                     vector) is the vector times matrix.
static void MulColumnVector(const float* a_matrix, const Vec4& a_vector, Vec4& a_result)
{
	float* out = &a_result.x;
	for (int j = 0; j < 4; ++j) {
		float sum = 0.0f;
		for (int i = 0; i < 4; ++i) {
			sum += a_matrix[j * 4 + i] * (&a_vector.x)[i];
		}
		out[j] = sum;
	}
}

static void MulRowVector(const float* a_matrix, const Vec4& a_vector, Vec4& a_result)
{
	a_result.x = 0.0f;
	a_result.y = 0.0f;
	a_result.z = 0.0f;
	a_result.w = 0.0f;
	float* out = &a_result.x;
	for (int j = 0; j < 4; ++j) {
		float sum = 0.0f;
		for (int i = 0; i < 4; ++i) {
			sum += a_matrix[i * 4 + j] * (&a_vector.x)[i];
		}
		out[j] = sum;
	}
}

// The ordinary matrix product, in the column vector convention: the result
// applies B first and A second.
static void MultiplyMatrices(const float* a_a, const float* a_b, float* a_out)
{
	for (int j = 0; j < 4; ++j) {
		for (int i = 0; i < 4; ++i) {
			double sum = 0.0;
			for (int k = 0; k < 4; ++k) {
				sum += static_cast<double>(a_a[j * 4 + k]) * static_cast<double>(a_b[k * 4 + i]);
			}
			a_out[j * 4 + i] = static_cast<float>(sum);
		}
	}
}

// ---------------------------------------------------------------------------
// The scene. Everything here is fixed for the whole run; only the camera's
// view projection changes from angle to angle.
// ---------------------------------------------------------------------------

// The camera's position. It is not at the origin on purpose: a camera at the
// origin would hide a mistake in the camera relative to world reconstruction.
static const Vec3 kCameraPosition = { 1000.0f, 200.0f, 300.0f };

// The projection. The near plane is large on purpose: the linearisation of the
// NDC depth loses precision when the near plane is small, and the oracle has to
// agree with the shader to a few decimals.
static const float kNearPlane = 100.0f;
static const float kFarPlane = 100000.0f;
static const float kVerticalFieldOfView = 1.0471975511965976f; // 60 degrees
static const float kAspectRatio = 16.0f / 9.0f;

// The cascade split distances. They are synthetic, but they are the shape the
// production code expects: the first cascade ends at 2000, the second one at
// 4000, and the second one starts at 1000. The production helper compares the
// view depth against the second cascade's start and the first cascade's end to
// pick and blend the cascades.
static const Vec2 kEndSplitDistances = { 2000.0f, 4000.0f };
static const Vec2 kStartSplitDistances = { 0.0f, 1000.0f };

// The valid range of the light space. The production's own diagnostic uses the
// same number; the probe's test points are far from the boundary, so a mistake
// in the tolerance cannot hide behind it.
static const float kVolumeEpsilon = 1e-4f;

// The two cascades' light space transforms.
//
// They are NOT nested, so that all four coverage combinations are reachable:
//
//   cascade 0: narrow along x (+-250 units), wide along z (+-10000 units),
//              +-8000 units of depth
//   cascade 1: wide along x (+-4000 units), narrow along z (+-1000 units),
//              +-20000 units of depth
//
// The transform maps the absolute world position into the shadow map's texture
// space: x and y are the map's UV and z is its depth, all three from zero to one.
struct LightTransform
{
	float uScale = 0.0f;
	float vScale = 0.0f;
	float depthScale = 0.0f;
};

static const LightTransform kCascade0Transform = { 1.0f / 500.0f, 1.0f / 20000.0f, 1.0f / 16000.0f };
static const LightTransform kCascade1Transform = { 1.0f / 8000.0f, 1.0f / 2000.0f, 1.0f / 40000.0f };

// The matrix the shader sees. The shader declares it column_major, so
// mul(matrix, vector) is the vector times matrix, and the coefficients of the
// vector are the matrix's COLUMNS.
static void MakeLightTransform(const LightTransform& a_transform, float* a_matrix)
{
	const float uOrigin = 0.5f - kCameraPosition.x * a_transform.uScale;
	const float vOrigin = 0.5f - kCameraPosition.z * a_transform.vScale;
	const float depthOrigin = 0.5f + kCameraPosition.y * a_transform.depthScale;

	for (int i = 0; i < 16; ++i) {
		a_matrix[i] = 0.0f;
	}

	a_matrix[0 * 4 + 0] = a_transform.uScale;
	a_matrix[1 * 4 + 1] = -a_transform.depthScale;
	a_matrix[2 * 4 + 2] = a_transform.vScale;
	a_matrix[3 * 4 + 0] = uOrigin;
	a_matrix[3 * 4 + 1] = vOrigin;
	a_matrix[3 * 4 + 2] = depthOrigin;
	a_matrix[3 * 4 + 3] = 1.0f;
}

// The test points. They are absolute world positions.
//
//   A  in front of the camera, inside both cascades' light space
//   B  in front of the camera, inside cascade 0's light space only
//   C  to the side, inside cascade 1's light space only
//   D  to the side and in front, inside neither
//   E  below the camera, outside both cascades' depth range
//   F  far in front: past the last cascade, so the map is not read at all
//   G  the same point as A, but with no shadow: the diagnostic has to say so
struct TestCase
{
	const char* name;
	Vec3 worldPoint;
	float shadowValue;
	float shadowStrength;
};

static const TestCase kTestCases[] = {
	{ "A inside both cascades' light space", { 1000.0f, 200.0f, -200.0f }, 0.25f, 1.0f },
	{ "B inside cascade 0's light space only", { 1000.0f, 200.0f, -2700.0f }, 0.50f, 1.0f },
	{ "C inside cascade 1's light space only", { 3000.0f, 200.0f, -200.0f }, 0.75f, 1.0f },
	{ "D inside neither cascade's light space", { 3000.0f, 200.0f, -2700.0f }, 0.00f, 1.0f },
	{ "E outside both cascades' depth range", { 1000.0f, -24500.0f, -200.0f }, 1.00f, 1.0f },
	{ "F past the last cascade", { 1000.0f, 200.0f, -5700.0f }, 0.10f, 1.0f },
	{ "G no shadow at all", { 1000.0f, 200.0f, -200.0f }, 0.25f, 0.0f },
};

static const int kTestCaseCount = static_cast<int>(sizeof(kTestCases) / sizeof(kTestCases[0]));

// The camera angles, in degrees. The camera's position never moves; only the
// direction it looks in rotates about the world's up.
static const float kCameraAngles[] = { 0.0f, 15.0f, 30.0f, 45.0f, 60.0f };
static const int kCameraAngleCount = static_cast<int>(sizeof(kCameraAngles) / sizeof(kCameraAngles[0]));

// The views the diagnostic can draw, and the one that means "off".
static const uint32_t kModeVisibility = 1u;
static const uint32_t kModeCascade = 2u;
static const uint32_t kModeCoverage = 3u;
static const uint32_t kModeRawVSM = 4u;
static const uint32_t kModeFade = 5u;

// The colour cases: synthetic terms, so that the colour function can be
// checked without a shadow map. The colour function is a pure function of the
// terms, so the terms are its input - and the two new views (the raw VSM and
// the distance fade) are nothing BUT terms.
//
// The count is a compile time constant in the probe shader as well (see
// kColourCaseCount in shadow_diagnostic_probe.hlsl): the colour cases come
// first in the render target, so the two counts have to agree.
static const int kColourCaseCount = 8;

struct ColourCase
{
	const char* name;
	uint32_t mode;
	float rawShadow;
	float fadeFactor;
	float shadow;
	bool beyondRange;
	bool available;
};

// What each case has to be drawn in. The three answers the diagnostic can give
// are checked here: the value itself (grey), "past the last cascade" (red)
// and "the shadow is not available" (magenta).
static const ColourCase kColourCases[kColourCaseCount] = {
	{ "the raw VSM view shows the map's reading", kModeRawVSM, 0.25f, 0.50f, 0.40f, false, true },
	{ "the raw VSM view past the last cascade", kModeRawVSM, 0.25f, 0.50f, 0.40f, true, true },
	{ "the raw VSM view without a shadow", kModeRawVSM, 0.25f, 0.50f, 0.40f, false, false },
	{ "the distance fade view shows the fade's contribution", kModeFade, 0.25f, 0.60f, 0.40f, false, true },
	{ "the distance fade view past the last cascade", kModeFade, 0.25f, 0.60f, 0.40f, true, true },
	{ "the distance fade view without a shadow", kModeFade, 0.25f, 0.60f, 0.40f, false, false },
	{ "the visibility view without a shadow", kModeVisibility, 0.25f, 0.60f, 0.40f, false, false },
	{ "the cascade view past the last cascade", kModeCascade, 0.25f, 0.60f, 0.40f, true, true },
};

// ---------------------------------------------------------------------------
// The camera's view projection at a given angle.
// ---------------------------------------------------------------------------

// The camera's view matrix, in the column vector convention: the rows are the
// camera's own axes, so the camera looks down its own -z.
static void MakeViewMatrix(float a_angleRadians, float* a_matrix)
{
	const float c = std::cos(a_angleRadians);
	const float s = std::sin(a_angleRadians);
	for (int i = 0; i < 16; ++i) {
		a_matrix[i] = 0.0f;
	}
	a_matrix[0 * 4 + 0] = c;
	a_matrix[0 * 4 + 2] = s;
	a_matrix[1 * 4 + 1] = 1.0f;
	a_matrix[2 * 4 + 0] = -s;
	a_matrix[2 * 4 + 2] = c;
	a_matrix[3 * 4 + 3] = 1.0f;
}

// The projection, in the column vector convention. The depth row is the
// standard one: the NDC depth runs from 0 at the near plane to 1 at the far
// plane.
static void MakeProjectionMatrix(float* a_matrix)
{
	const float focal = 1.0f / std::tan(kVerticalFieldOfView * 0.5f);
	for (int i = 0; i < 16; ++i) {
		a_matrix[i] = 0.0f;
	}
	a_matrix[0 * 4 + 0] = focal / kAspectRatio;
	a_matrix[1 * 4 + 1] = focal;
	a_matrix[2 * 4 + 2] = -kFarPlane / (kFarPlane - kNearPlane);
	a_matrix[2 * 4 + 3] = -kNearPlane * kFarPlane / (kFarPlane - kNearPlane);
	a_matrix[3 * 4 + 2] = -1.0f;
}

// The camera's view projection: the projection after the view.
static void MakeCameraViewProj(float a_angleRadians, float* a_matrix)
{
	float view[16];
	float projection[16];
	MakeViewMatrix(a_angleRadians, view);
	MakeProjectionMatrix(projection);
	MultiplyMatrices(projection, view, a_matrix);
}

// ---------------------------------------------------------------------------
// The oracle. Its own arithmetic, no call into the shader.
// ---------------------------------------------------------------------------

static float Saturate(float a_value)
{
	return std::min(std::max(a_value, 0.0f), 1.0f);
}

static bool InsideVolume(const Vec3& a_lightSpace)
{
	return a_lightSpace.x >= -kVolumeEpsilon && a_lightSpace.x <= 1.0f + kVolumeEpsilon &&
	       a_lightSpace.y >= -kVolumeEpsilon && a_lightSpace.y <= 1.0f + kVolumeEpsilon &&
	       a_lightSpace.z >= -kVolumeEpsilon && a_lightSpace.z <= 1.0f + kVolumeEpsilon;
}

// What the oracle predicts for one case at one camera angle.
struct OracleResult
{
	float viewDepth = 0.0f;
	float cascadeSelect = 0.0f;
	unsigned primaryCascade = 0;
	bool blends = false;
	bool beyondRange = false;
	bool coveredCascade0 = false;
	bool coveredCascade1 = false;
	// The cascades the production's reading came from, as a bit mask: bit 0 is
	// cascade 0 and bit 1 is cascade 1.
	unsigned usedCascades = 0;
	bool available = false;
	// The distance fade's contribution; see the computation below.
	float fadeFactor = 0.0f;
	Vec3 colour;
};

// The oracle for the production diagnostic.
//
// The view depth is the linear distance along the camera's view axis: the
// camera relative point is projected with the camera's view projection, and the
// NDC depth is linearised with the shared data block's camera data.
//
// The light space position is the absolute world point through the light
// transform, the cascade is picked from the view depth, and the coverage is the
// test of the light space position against the valid range - on the position
// BEFORE any clamp, because a clamped sample is the map's edge and not this
// point.
static OracleResult RunOracle(
	const float* a_cameraViewProj,
	const float* a_lightTransform0,
	const float* a_lightTransform1,
	const Vec3& a_worldPoint,
	float a_shadowValue,
	float a_shadowStrength,
	uint32_t a_mode,
	bool a_hasDirectionalShadows)
{
	OracleResult result;

	// The camera relative point and its projection.
	const Vec3 relative = {
		a_worldPoint.x - kCameraPosition.x,
		a_worldPoint.y - kCameraPosition.y,
		a_worldPoint.z - kCameraPosition.z
	};
	Vec4 clip;
	MulColumnVector(a_cameraViewProj, { relative.x, relative.y, relative.z, 1.0f }, clip);
	const float ndcDepth = clip.z / clip.w;
	// SharedData::GetScreenDepth: the camera data block holds (far, near,
	// far - near, near * far).
	result.viewDepth = (kNearPlane * kFarPlane) / (kFarPlane - ndcDepth * (kFarPlane - kNearPlane));

	// The cascade selection, from the production's own rule.
	result.beyondRange = result.viewDepth >= kEndSplitDistances.y;
	result.cascadeSelect = Saturate((result.viewDepth - kStartSplitDistances.y)
		/ (kEndSplitDistances.x - kStartSplitDistances.y));
	result.primaryCascade = static_cast<unsigned>(result.cascadeSelect);
	result.blends = (result.cascadeSelect > 0.0f) && (result.cascadeSelect < 1.0f);

	// The distance fade's contribution, the way the production computes it: the
	// raw fade ratio is the view depth against the end of the last cascade, and
	// the factor is one minus the eighth power of its square. It needs no map,
	// which is why the distance fade view can be checked here.
	const float fade = Saturate(result.viewDepth / kEndSplitDistances.y);
	result.fadeFactor = 1.0f - std::pow(fade * fade, 8.0f);

	// The light space positions of both cascades, from the ABSOLUTE world point.
	Vec4 light0;
	Vec4 light1;
	MulRowVector(a_lightTransform0, { a_worldPoint.x, a_worldPoint.y, a_worldPoint.z, 1.0f }, light0);
	MulRowVector(a_lightTransform1, { a_worldPoint.x, a_worldPoint.y, a_worldPoint.z, 1.0f }, light1);
	result.coveredCascade0 = InsideVolume({ light0.x, light0.y, light0.z });
	result.coveredCascade1 = InsideVolume({ light1.x, light1.y, light1.z });

	// The cascades the production's reading came from: a cascade is read only
	// when it covers the point, and the two are blended only when BOTH do.
	//
	// The cascade selection says which cascade is PREFERRED, not that the
	// other one is forbidden: when the preferred cascade does not cover the
	// point, the other one is read if it does - with or without a blend.
	// Past the last cascade the map is not read at all.
	result.usedCascades = 0u;
	if (!result.beyondRange) {
		const bool primaryCovered = (result.primaryCascade == 0u) ? result.coveredCascade0 : result.coveredCascade1;
		const bool secondaryCovered = (result.primaryCascade == 0u) ? result.coveredCascade1 : result.coveredCascade0;
		if (primaryCovered) {
			result.usedCascades |= (1u << result.primaryCascade);
			if (result.blends && secondaryCovered)
				result.usedCascades |= (1u << (1u - result.primaryCascade));
		} else if (secondaryCovered) {
			result.usedCascades |= (1u << (1u - result.primaryCascade));
		}
	}

	// The shadow is only there when the scene has directional shadows and the
	// emitter's shadow strength says the map is read at all.
	result.available = a_hasDirectionalShadows && (a_shadowStrength > 0.0f);

	// The colour, chosen by the oracle's own rules.
	if (!result.available) {
		result.colour = { 1.0f, 0.0f, 1.0f };
	} else if (a_mode == kModeVisibility) {
		result.colour = { a_shadowValue, a_shadowValue, a_shadowValue };
	} else if (a_mode == kModeCascade) {
		// The cascades the production ACTUALLY read, not the ones it intended
		// to read: a cascade that does not cover the point is not read at all.
		if (result.beyondRange) {
			result.colour = { 1.0f, 0.0f, 0.0f };
		} else if (result.usedCascades == 3u) {
			result.colour = { 1.0f, 1.0f, 0.0f };
		} else if (result.usedCascades == 1u) {
			result.colour = { 0.0f, 1.0f, 0.0f };
		} else if (result.usedCascades == 2u) {
			result.colour = { 0.0f, 1.0f, 1.0f };
		} else {
			result.colour = { 1.0f, 0.0f, 0.0f };
		}
	} else if (a_mode == kModeFade) {
		// The distance fade's contribution: white means the map's reading is used
		// as it is, black means it is discarded. Past the last cascade the map is
		// not read at all, so there is no value to show.
		if (result.beyondRange) {
			result.colour = { 1.0f, 0.0f, 0.0f };
		} else {
			result.colour = { result.fadeFactor, result.fadeFactor, result.fadeFactor };
		}
	} else {
		if (result.beyondRange) {
			result.colour = { 1.0f, 0.0f, 0.0f };
		} else if (result.coveredCascade0 && result.coveredCascade1) {
			result.colour = { 0.0f, 1.0f, 0.0f };
		} else if (result.coveredCascade0) {
			result.colour = { 0.0f, 1.0f, 1.0f };
		} else if (result.coveredCascade1) {
			result.colour = { 1.0f, 1.0f, 0.0f };
		} else {
			result.colour = { 1.0f, 0.0f, 0.0f };
		}
	}
	return result;
}

// ---------------------------------------------------------------------------
// The D3D side.
// ---------------------------------------------------------------------------

struct alignas(16) ProbeCaseData
{
	Vec4 worldPoint;
	Vec4 params;
};

// The three pixels of a case, as the shader writes them.
struct alignas(16) CasePixels
{
	Vec4 terms;       // x = the shadow, y = the view depth, z = the cascade selection, w = the available flag
	Vec4 selection;   // x = the primary cascade, y = the blending flag, z = the beyond range flag, w = cascade 0's coverage
	Vec4 colour;      // x = cascade 1's coverage, yzw = the colour the diagnostic draws
};
static_assert(sizeof(CasePixels) == 48, "a case is three float4 pixels");

// The offsets inside the blocks. They are the ones the shared headers put the
// members at.
//
//   b5  the camera data (far, near, far - near, near * far) and the scene's
//       "has directional shadows" flag
//   b12 the camera's view projection and the camera's position
static const UINT kCameraDataOffset = 528;              // b5: WaterData[25] + eight float4s + CameraData
static const UINT kHasDirectionalShadowsOffset = 576;   // b5: four uints and three bools after CameraData
static const UINT kCameraViewProjOffset = 128;          // b12: the third float4x4
static const UINT kCameraPosAdjustOffset = 640;         // b12: the forty first float4
static const UINT kBlockByteCount = 1024;

static bool Close(float a_actual, float a_expected, float a_tolerance)
{
	return std::fabs(a_actual - a_expected) <= a_tolerance;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);

	const std::string binPath = argc > 1 ? argv[1] : "shadow_diagnostic_probe.bin";

	int failures = 0;
	auto fail = [&failures](const char* a_what) {
		std::printf("  FAIL: %s\n", a_what);
		++failures;
	};

	// The device.
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
	if (FAILED(hr)) {
		std::printf("D3D11CreateDevice failed: 0x%08lx\n", hr);
		return 1;
	}

	// The shaders.
	auto loadBlob = [](const std::string& a_path, std::vector<char>& a_code) -> bool {
		std::ifstream file(a_path, std::ios::binary);
		if (!file) {
			std::printf("cannot open %s\n", a_path.c_str());
			return false;
		}
		a_code.assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if (a_code.size() < 4 || a_code[0] != 'D' || a_code[1] != 'X' || a_code[2] != 'B' || a_code[3] != 'C') {
			std::printf("the blob is not a DXBC container: %s\n", a_path.c_str());
			return false;
		}
		return true;
	};

	std::vector<char> vertexCode;
	std::vector<char> pixelCode;
	if (!loadBlob(binPath + ".vs", vertexCode) || !loadBlob(binPath + ".ps", pixelCode))
		return 1;

	ID3D11VertexShader* vertexShader = nullptr;
	ID3D11PixelShader* pixelShader = nullptr;
	hr = device->CreateVertexShader(vertexCode.data(), vertexCode.size(), nullptr, &vertexShader);
	if (FAILED(hr) || !vertexShader) {
		std::printf("CreateVertexShader failed: 0x%08lx\n", hr);
		return 1;
	}
	hr = device->CreatePixelShader(pixelCode.data(), pixelCode.size(), nullptr, &pixelShader);
	if (FAILED(hr) || !pixelShader) {
		std::printf("CreatePixelShader failed: 0x%08lx\n", hr);
		return 1;
	}

	// The case table. It is written again for every view, because the view is
	// part of the case.
	std::vector<ProbeCaseData> caseData(static_cast<size_t>(kTestCaseCount));
	D3D11_BUFFER_DESC caseDesc{};
	caseDesc.ByteWidth = sizeof(ProbeCaseData) * caseData.size();
	caseDesc.Usage = D3D11_USAGE_DYNAMIC;
	caseDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	caseDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	caseDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	caseDesc.StructureByteStride = sizeof(ProbeCaseData);
	ID3D11Buffer* caseBuffer = nullptr;
	hr = device->CreateBuffer(&caseDesc, nullptr, &caseBuffer);
	if (FAILED(hr) || !caseBuffer) {
		std::printf("CreateBuffer(case) failed: 0x%08lx\n", hr);
		return 1;
	}
	ID3D11ShaderResourceView* caseSRV = nullptr;
	hr = device->CreateShaderResourceView(caseBuffer, nullptr, &caseSRV);
	if (FAILED(hr) || !caseSRV) {
		std::printf("CreateSRV(case) failed: 0x%08lx\n", hr);
		return 1;
	}

	// The colour cases, at t1. The layout is the shader's: two float4s per
	// case, the terms and the flags.
	struct alignas(16) ColourCaseData
	{
		float values[4];
		float flags[4];
	};
	ColourCaseData colourData[kColourCaseCount]{};
	for (int colourIndex = 0; colourIndex < kColourCaseCount; ++colourIndex) {
		const ColourCase& colourCase = kColourCases[colourIndex];
		colourData[colourIndex].values[0] = colourCase.rawShadow;
		colourData[colourIndex].values[1] = colourCase.fadeFactor;
		colourData[colourIndex].values[2] = colourCase.shadow;
		colourData[colourIndex].values[3] = colourCase.beyondRange ? 1.0f : 0.0f;
		colourData[colourIndex].flags[0] = colourCase.available ? 1.0f : 0.0f;
		colourData[colourIndex].flags[1] = static_cast<float>(colourCase.mode);
	}
	ID3D11Buffer* colourBuffer = nullptr;
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = sizeof(colourData);
		desc.Usage = D3D11_USAGE_IMMUTABLE;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(ColourCaseData);
		D3D11_SUBRESOURCE_DATA init{};
		init.pSysMem = colourData;
		hr = device->CreateBuffer(&desc, &init, &colourBuffer);
		if (FAILED(hr) || !colourBuffer) {
			std::printf("CreateBuffer(colour) failed: 0x%08lx\n", hr);
			return 1;
		}
	}
	ID3D11ShaderResourceView* colourSRV = nullptr;
	hr = device->CreateShaderResourceView(colourBuffer, nullptr, &colourSRV);
	if (FAILED(hr) || !colourSRV) {
		std::printf("CreateSRV(colour) failed: 0x%08lx\n", hr);
		return 1;
	}

	// The directional shadow light data, at t98. The layout is the production
	// one: two projections, two inverse projections and the two pairs of split
	// distances.
	float lightTransform0[16];
	float lightTransform1[16];
	MakeLightTransform(kCascade0Transform, lightTransform0);
	MakeLightTransform(kCascade1Transform, lightTransform1);

	struct LightData
	{
		float shadowProj[2][16];
		float inverseShadowProj[2][16];
		float endSplitDistances[2];
		float startSplitDistances[2];
	};
	static_assert(sizeof(LightData) == 272, "the light data block must be 272 bytes on both sides");
	LightData lightData{};
	for (int cascade = 0; cascade < 2; ++cascade) {
		const float* transform = cascade == 0 ? lightTransform0 : lightTransform1;
		for (int i = 0; i < 16; ++i) {
			lightData.shadowProj[cascade][i] = transform[i];
			lightData.inverseShadowProj[cascade][i] = 0.0f;
		}
		lightData.inverseShadowProj[cascade][0] = 1.0f;
		lightData.inverseShadowProj[cascade][5] = 1.0f;
		lightData.inverseShadowProj[cascade][10] = 1.0f;
		lightData.inverseShadowProj[cascade][15] = 1.0f;
	}
	lightData.endSplitDistances[0] = kEndSplitDistances.x;
	lightData.endSplitDistances[1] = kEndSplitDistances.y;
	lightData.startSplitDistances[0] = kStartSplitDistances.x;
	lightData.startSplitDistances[1] = kStartSplitDistances.y;

	ID3D11Buffer* lightBuffer = nullptr;
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = sizeof(LightData);
		desc.Usage = D3D11_USAGE_IMMUTABLE;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(LightData);
		D3D11_SUBRESOURCE_DATA init{};
		init.pSysMem = &lightData;
		hr = device->CreateBuffer(&desc, &init, &lightBuffer);
		if (FAILED(hr) || !lightBuffer) {
			std::printf("CreateBuffer(light) failed: 0x%08lx\n", hr);
			return 1;
		}
	}
	ID3D11ShaderResourceView* lightSRV = nullptr;
	hr = device->CreateShaderResourceView(lightBuffer, nullptr, &lightSRV);
	if (FAILED(hr) || !lightSRV) {
		std::printf("CreateSRV(light) failed: 0x%08lx\n", hr);
		return 1;
	}

	// The three constant blocks.
	D3D11_BUFFER_DESC blockDesc{};
	blockDesc.ByteWidth = kBlockByteCount;
	blockDesc.Usage = D3D11_USAGE_DYNAMIC;
	blockDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	blockDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

	ID3D11Buffer* sharedDataBuffer = nullptr;
	ID3D11Buffer* featureDataBuffer = nullptr;
	ID3D11Buffer* perFrameBuffer = nullptr;
	for (ID3D11Buffer** buffer : { &sharedDataBuffer, &featureDataBuffer, &perFrameBuffer }) {
		hr = device->CreateBuffer(&blockDesc, nullptr, buffer);
		if (FAILED(hr) || !*buffer) {
			std::printf("CreateBuffer(block) failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	auto writeBlock = [&](ID3D11Buffer* a_buffer, const std::vector<uint8_t>& a_bytes) -> bool {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		HRESULT writeHr = context->Map(a_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(writeHr)) {
			std::printf("Map(block) failed: 0x%08lx\n", writeHr);
			return false;
		}
		std::memcpy(mapped.pData, a_bytes.data(), a_bytes.size());
		context->Unmap(a_buffer, 0);
		return true;
	};

	// The shared data block: the camera data and the scene's "has directional
	// shadows" flag. The flag is written per run, so a run without directional
	// shadows can be tested too.
	std::vector<uint8_t> sharedBytes(kBlockByteCount, 0);
	{
		const float cameraData[4] = { kFarPlane, kNearPlane, kFarPlane - kNearPlane, kNearPlane * kFarPlane };
		std::memcpy(&sharedBytes[kCameraDataOffset], cameraData, sizeof(cameraData));
	}
	if (!writeBlock(featureDataBuffer, std::vector<uint8_t>(kBlockByteCount, 0)))
		return 1;

	// The render target: one pixel per part per case, and the colour cases
	// before them.
	const UINT pixelCount = static_cast<UINT>(kColourCaseCount) + static_cast<UINT>(kTestCaseCount) * 3u;
	ID3D11Texture2D* target = nullptr;
	ID3D11RenderTargetView* targetRTV = nullptr;
	{
		D3D11_TEXTURE2D_DESC texDesc{};
		texDesc.Width = pixelCount;
		texDesc.Height = 1;
		texDesc.MipLevels = 1;
		texDesc.ArraySize = 1;
		texDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		texDesc.SampleDesc.Count = 1;
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
		hr = device->CreateTexture2D(&texDesc, nullptr, &target);
		if (FAILED(hr) || !target) {
			std::printf("CreateTexture2D(target) failed: 0x%08lx\n", hr);
			return 1;
		}
		hr = device->CreateRenderTargetView(target, nullptr, &targetRTV);
		if (FAILED(hr) || !targetRTV) {
			std::printf("CreateRTV(target) failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// The read back surface. The WARP device this probe runs on is picky about
	// staging resources, so the description is built from scratch here rather
	// than reused from the render target.
	ID3D11Texture2D* targetStaging = nullptr;
	{
		D3D11_TEXTURE2D_DESC stagingDesc{};
		stagingDesc.Width = pixelCount;
		stagingDesc.Height = 1;
		stagingDesc.MipLevels = 1;
		stagingDesc.ArraySize = 1;
		stagingDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		stagingDesc.SampleDesc.Count = 1;
		stagingDesc.Usage = D3D11_USAGE_STAGING;
		stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		hr = device->CreateTexture2D(&stagingDesc, nullptr, &targetStaging);
		if (FAILED(hr) || !targetStaging) {
			std::printf("CreateTexture2D(staging) failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// The pipeline state: no depth test, no culling.
	ID3D11RasterizerState* rasterizer = nullptr;
	ID3D11DepthStencilState* depthStencil = nullptr;
	{
		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_NONE;
		rasterizerDesc.DepthClipEnable = TRUE;
		hr = device->CreateRasterizerState(&rasterizerDesc, &rasterizer);
		if (FAILED(hr) || !rasterizer) {
			std::printf("CreateRasterizerState failed: 0x%08lx\n", hr);
			return 1;
		}
		D3D11_DEPTH_STENCIL_DESC depthDesc{};
		depthDesc.DepthEnable = FALSE;
		depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		hr = device->CreateDepthStencilState(&depthDesc, &depthStencil);
		if (FAILED(hr) || !depthStencil) {
			std::printf("CreateDepthStencilState failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// One draw: the view, the camera angle and whether the scene has directional
	// shadows. The result is the three pixels of every case.
	auto drawAndRead = [&](uint32_t a_mode, int a_angleIndex, bool a_hasDirectionalShadows,
						   std::vector<Vec4>& a_pixels) -> bool {
		// The case table, with the view in it.
		for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
			const TestCase& testCase = kTestCases[caseIndex];
			caseData[static_cast<size_t>(caseIndex)].worldPoint = {
				testCase.worldPoint.x, testCase.worldPoint.y, testCase.worldPoint.z, testCase.shadowValue
			};
			caseData[static_cast<size_t>(caseIndex)].params = {
				testCase.shadowStrength, static_cast<float>(a_mode), 0.0f, 0.0f
			};
		}
		// The case table is written through a map, the same way the constant
		// blocks below are: the buffer is DYNAMIC, and UpdateSubresource is not
		// the path a DYNAMIC buffer takes.
		{
			D3D11_MAPPED_SUBRESOURCE mapped{};
			HRESULT mapHr = context->Map(caseBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
			if (FAILED(mapHr)) {
				std::printf("Map(case) failed: 0x%08lx\n", mapHr);
				return false;
			}
			std::memcpy(mapped.pData, caseData.data(), sizeof(ProbeCaseData) * caseData.size());
			context->Unmap(caseBuffer, 0);
		}

		// The shared data block: the camera data and the flag.
		const uint32_t directionalShadowFlag = a_hasDirectionalShadows ? 1u : 0u;
		std::memcpy(&sharedBytes[kHasDirectionalShadowsOffset],
			&directionalShadowFlag, sizeof(uint32_t));
		if (!writeBlock(sharedDataBuffer, sharedBytes))
			return false;

		// The per frame block: the camera's view projection and the camera's
		// position.
		std::vector<uint8_t> bytes(kBlockByteCount, 0);
		const float radians = kCameraAngles[a_angleIndex] * 3.14159265358979323846f / 180.0f;
		float cameraViewProj[16];
		MakeCameraViewProj(radians, cameraViewProj);
		std::memcpy(&bytes[kCameraViewProjOffset], cameraViewProj, sizeof(cameraViewProj));
		const float cameraPosAdjust[4] = { kCameraPosition.x, kCameraPosition.y, kCameraPosition.z, 0.0f };
		std::memcpy(&bytes[kCameraPosAdjustOffset], cameraPosAdjust, sizeof(cameraPosAdjust));
		if (!writeBlock(perFrameBuffer, bytes))
			return false;

		ID3D11RenderTargetView* renderTargets[] = { targetRTV };
		context->OMSetRenderTargets(1, renderTargets, nullptr);
		context->OMSetDepthStencilState(depthStencil, 0);
		context->RSSetState(rasterizer);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		D3D11_VIEWPORT viewport{};
		viewport.Width = static_cast<float>(pixelCount);
		viewport.Height = 1.0f;
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;
		context->RSSetViewports(1, &viewport);
		// The render target is cleared to a colour the shader never writes, so a
		// target the draw did not reach is distinguishable from a target the
		// shader wrote zeros into.
		const float clearColour[4] = { -1.0f, -2.0f, -3.0f, -4.0f };
		context->ClearRenderTargetView(targetRTV, clearColour);
		context->VSSetShader(vertexShader, nullptr, 0);
		context->PSSetShader(pixelShader, nullptr, 0);
		context->PSSetShaderResources(0, 1, &caseSRV);
		context->PSSetShaderResources(1, 1, &colourSRV);
		context->PSSetShaderResources(98, 1, &lightSRV);
		context->PSSetConstantBuffers(5, 1, &sharedDataBuffer);
		context->PSSetConstantBuffers(6, 1, &featureDataBuffer);
		context->PSSetConstantBuffers(12, 1, &perFrameBuffer);
		context->Draw(4, 1);

		HRESULT removedAfterDraw = device->GetDeviceRemovedReason();
		if (FAILED(removedAfterDraw)) {
			std::printf("the device was removed by the draw: 0x%08lx\n", removedAfterDraw);
			return false;
		}

		ID3D11ShaderResourceView* nullSRV = nullptr;
		context->PSSetShaderResources(0, 1, &nullSRV);
		context->PSSetShaderResources(1, 1, &nullSRV);
		context->PSSetShaderResources(98, 1, &nullSRV);
		context->PSSetShader(nullptr, nullptr, 0);
		context->VSSetShader(nullptr, nullptr, 0);
		context->OMSetRenderTargets(0, nullptr, nullptr);

		context->CopyResource(targetStaging, target);
		D3D11_MAPPED_SUBRESOURCE readback{};
		HRESULT mapHr = context->Map(targetStaging, 0, D3D11_MAP_READ, 0, &readback);
		if (FAILED(mapHr)) {
			std::printf("Map(staging) failed: 0x%08lx\n", mapHr);
			return false;
		}
		a_pixels.resize(pixelCount);
		std::memcpy(a_pixels.data(), readback.pData, sizeof(Vec4) * pixelCount);
		context->Unmap(targetStaging, 0);
		return true;
	};

	// -------------------------------------------------------------------------
	// The run: one draw per view and camera angle.
	// -------------------------------------------------------------------------
	std::printf("================================================================\n");
	std::printf("the shadow diagnostic probe: the production diagnostic against an oracle\n");
	std::printf("================================================================\n");

	std::vector<Vec4> pixels;

	for (uint32_t mode : { kModeVisibility, kModeCascade, kModeCoverage, kModeFade }) {
		const char* modeName = mode == kModeVisibility ? "visibility"
			: mode == kModeCascade ? "cascade"
			: mode == kModeCoverage ? "coverage" : "distance fade";
		std::printf("\n--- the %s view ---\n", modeName);

		for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
			const TestCase& testCase = kTestCases[caseIndex];
			std::printf("case %d  %s\n", caseIndex, testCase.name);
			std::printf("  %6s %14s %14s %9s %9s %9s %9s %9s\n",
				"angle", "viewDepth", "viewDepth(or)", "cascade", "select", "beyond", "cov0", "cov1");

			for (int angleIndex = 0; angleIndex < kCameraAngleCount; ++angleIndex) {
				if (!drawAndRead(mode, angleIndex, true, pixels))
					return 1;

				const Vec4* parts = &pixels[static_cast<size_t>(kColourCaseCount) + static_cast<size_t>(caseIndex) * 3u];
				const float radians = kCameraAngles[angleIndex] * 3.14159265358979323846f / 180.0f;
				float cameraViewProj[16];
				MakeCameraViewProj(radians, cameraViewProj);
				const OracleResult oracle = RunOracle(
					cameraViewProj, lightTransform0, lightTransform1,
					testCase.worldPoint, testCase.shadowValue, testCase.shadowStrength,
					mode, true);

				std::printf("  %5.1f %14.4f %14.4f %9u %9.5f %9s %9s %9s\n",
					kCameraAngles[angleIndex],
					parts[0].y, oracle.viewDepth,
					oracle.primaryCascade, oracle.cascadeSelect,
					parts[1].z > 0.5f ? "yes" : "no",
					parts[1].w > 0.5f ? "yes" : "no",
					parts[2].x > 0.5f ? "yes" : "no");

				// The oracle and the shader have to agree, field by field.
				if (!Close(parts[0].y, oracle.viewDepth, 0.05f)) {
					fail("the view depth and the oracle disagree");
				}
				if (!Close(parts[0].z, oracle.cascadeSelect, 1e-5f)) {
					fail("the cascade selection and the oracle disagree");
				}
				if (parts[0].w > 0.5f != oracle.available) {
					fail("the availability and the oracle disagree");
				}
				if (static_cast<unsigned>(parts[1].x + 0.5f) != oracle.primaryCascade) {
					fail("the primary cascade and the oracle disagree");
				}
				if ((parts[1].y > 0.5f) != oracle.blends) {
					fail("the blending flag and the oracle disagree");
				}
				if ((parts[1].z > 0.5f) != oracle.beyondRange) {
					fail("the beyond range flag and the oracle disagree");
				}
				if ((parts[1].w > 0.5f) != oracle.coveredCascade0) {
					fail("cascade 0's coverage and the oracle disagree");
				}
				if ((parts[2].x > 0.5f) != oracle.coveredCascade1) {
					fail("cascade 1's coverage and the oracle disagree");
				}
				if (!Close(parts[2].y, oracle.colour.x, 1e-5f) ||
					!Close(parts[2].z, oracle.colour.y, 1e-5f) ||
					!Close(parts[2].w, oracle.colour.z, 1e-5f)) {
					fail("the colour and the oracle disagree");
				}
			}
		}
	}

	// -------------------------------------------------------------------------
	// The scene without directional shadows: every case is unavailable, and the
	// diagnostic has to say so instead of showing white.
	// -------------------------------------------------------------------------
	std::printf("\n--- a scene without directional shadows ---\n");
	for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
		if (!drawAndRead(kModeVisibility, 0, false, pixels))
			return 1;
		const Vec4* parts = &pixels[static_cast<size_t>(kColourCaseCount) + static_cast<size_t>(caseIndex) * 3u];
		if (parts[0].w > 0.5f) {
			fail("the shadow is available although the scene has no directional shadows");
		}
		if (!Close(parts[2].y, 1.0f, 1e-5f) || !Close(parts[2].z, 0.0f, 1e-5f) || !Close(parts[2].w, 1.0f, 1e-5f)) {
			fail("the unavailable colour is not magenta");
		}
	}
	std::printf("every case reports 'unavailable' in magenta\n");

	// -------------------------------------------------------------------------
	// The colour cases: the two new views, and the two ways a view says "there
	// is nothing here".
	//
	// The colour function is a pure function of the terms, so the terms are its
	// input: these cases carry synthetic ones. That is the only way to check the
	// raw VSM view here, because the map's reading needs a shadow map, and this
	// probe has none - the shadow camera probe is where the map is read.
	// -------------------------------------------------------------------------
	std::printf("\n--- the colour cases ---\n");
	if (!drawAndRead(kModeVisibility, 0, true, pixels))
		return 1;
	for (int colourIndex = 0; colourIndex < kColourCaseCount; ++colourIndex) {
		const ColourCase& colourCase = kColourCases[colourIndex];
		const Vec4& colour = pixels[static_cast<size_t>(colourIndex)];

		// The oracle: the colour the diagnostic draws for these terms.
		Vec3 expected;
		if (!colourCase.available) {
			expected = { 1.0f, 0.0f, 1.0f };  // magenta: there is nothing to show
		} else if (colourCase.mode == kModeRawVSM) {
			expected = colourCase.beyondRange
				? Vec3{ 1.0f, 0.0f, 0.0f }  // red: past the last cascade
				: Vec3{ colourCase.rawShadow, colourCase.rawShadow, colourCase.rawShadow };
		} else if (colourCase.mode == kModeFade) {
			expected = colourCase.beyondRange
				? Vec3{ 1.0f, 0.0f, 0.0f }
				: Vec3{ colourCase.fadeFactor, colourCase.fadeFactor, colourCase.fadeFactor };
		} else if (colourCase.mode == kModeCascade) {
			expected = colourCase.beyondRange ? Vec3{ 1.0f, 0.0f, 0.0f } : Vec3{ 0.0f, 1.0f, 0.0f };
		} else {
			expected = { colourCase.shadow, colourCase.shadow, colourCase.shadow };
		}

		std::printf("  %-52s -> (%.2f, %.2f, %.2f)\n", colourCase.name, colour.x, colour.y, colour.z);
		if (!Close(colour.x, expected.x, 1e-5f) || !Close(colour.y, expected.y, 1e-5f) ||
			!Close(colour.z, expected.z, 1e-5f)) {
			fail("the colour and the oracle disagree");
		}
	}

	// -------------------------------------------------------------------------
	// The observation the diagnostic exists for: the light space coverage does
	// not move with the camera, and the cascade selection does.
	// -------------------------------------------------------------------------
	std::printf("\n--- the observation ---\n");
	{
		float cameraViewProj[16];
		MakeCameraViewProj(0.0f, cameraViewProj);
		int selectionChanges = 0;
		for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
			const TestCase& testCase = kTestCases[caseIndex];
			const OracleResult first = RunOracle(cameraViewProj, lightTransform0, lightTransform1,
				testCase.worldPoint, testCase.shadowValue, testCase.shadowStrength, kModeCascade, true);
			bool coverageStable = true;
			unsigned firstSelection = first.primaryCascade;
			bool firstBeyond = first.beyondRange;
			for (int angleIndex = 1; angleIndex < kCameraAngleCount; ++angleIndex) {
				float otherViewProj[16];
				MakeCameraViewProj(kCameraAngles[angleIndex] * 3.14159265358979323846f / 180.0f, otherViewProj);
				const OracleResult other = RunOracle(otherViewProj, lightTransform0, lightTransform1,
					testCase.worldPoint, testCase.shadowValue, testCase.shadowStrength, kModeCascade, true);
				if (other.coveredCascade0 != first.coveredCascade0 || other.coveredCascade1 != first.coveredCascade1)
					coverageStable = false;
				if (other.primaryCascade != firstSelection || other.beyondRange != firstBeyond)
					++selectionChanges;
			}
			if (!coverageStable) {
				fail("the light space coverage moved with the camera");
			}
		}
		if (selectionChanges == 0) {
			fail("the camera's rotation changed no cascade selection, so the probe is not exercising the case it exists for");
		}
		std::printf("the light space coverage does not move with the camera\n");
		std::printf("the camera's rotation changed the cascade selection in %d case/angle combinations\n", selectionChanges);
	}

	// Execute the actual shipping anchor shader, including its pixel UAV publication.
	std::vector<char> anchorVSCode, anchorPSCode;
	if (!loadBlob(binPath + ".anchor.vs", anchorVSCode) || !loadBlob(binPath + ".anchor.ps", anchorPSCode)) return 1;
	ID3D11VertexShader* anchorVS = nullptr;
	ID3D11PixelShader* anchorPS = nullptr;
	if (FAILED(device->CreateVertexShader(anchorVSCode.data(), anchorVSCode.size(), nullptr, &anchorVS)) ||
		FAILED(device->CreatePixelShader(anchorPSCode.data(), anchorPSCode.size(), nullptr, &anchorPS))) return 1;
	D3D11_BUFFER_DESC anchorDesc{};
	anchorDesc.ByteWidth = 7 * sizeof(Vec4);
	anchorDesc.Usage = D3D11_USAGE_DEFAULT;
	anchorDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	anchorDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	anchorDesc.StructureByteStride = sizeof(Vec4);
	ID3D11Buffer* anchorOutput = nullptr;
	ID3D11Buffer* anchorStaging = nullptr;
	ID3D11UnorderedAccessView* anchorUAV = nullptr;
	if (FAILED(device->CreateBuffer(&anchorDesc, nullptr, &anchorOutput))) return 1;
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
	uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	uavDesc.Buffer.NumElements = 7;
	if (FAILED(device->CreateUnorderedAccessView(anchorOutput, &uavDesc, &anchorUAV))) return 1;
	anchorDesc.Usage = D3D11_USAGE_STAGING;
	anchorDesc.BindFlags = 0;
	anchorDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	anchorDesc.MiscFlags = 0;
	if (FAILED(device->CreateBuffer(&anchorDesc, nullptr, &anchorStaging))) return 1;
	D3D11_BUFFER_DESC cbDesc{};
	cbDesc.ByteWidth = 16;
	cbDesc.Usage = D3D11_USAGE_DEFAULT;
	cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	const Vec4 anchorPoint{ 0.25f, 0.5f, 0.75f, 1.0f };
	D3D11_SUBRESOURCE_DATA anchorInit{};
	anchorInit.pSysMem = &anchorPoint;
	ID3D11Buffer* anchorCB = nullptr;
	if (FAILED(device->CreateBuffer(&cbDesc, &anchorInit, &anchorCB))) return 1;
	context->PSSetConstantBuffers(0, 1, &anchorCB);
	context->PSSetConstantBuffers(5, 1, &sharedDataBuffer);
	context->PSSetConstantBuffers(6, 1, &featureDataBuffer);
	context->PSSetConstantBuffers(12, 1, &perFrameBuffer);
	context->PSSetShaderResources(98, 1, &lightSRV);
	context->VSSetShader(anchorVS, nullptr, 0);
	context->PSSetShader(anchorPS, nullptr, 0);
	context->RSSetState(nullptr);
	context->OMSetDepthStencilState(depthStencil, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	D3D11_VIEWPORT anchorViewport{ 0, 0, 1, 1, 0, 1 };
	context->RSSetViewports(1, &anchorViewport);
	const UINT sentinel[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
	context->ClearUnorderedAccessViewUint(anchorUAV, sentinel);
	context->OMSetRenderTargetsAndUnorderedAccessViews(1, &targetRTV, nullptr, 1, 1, &anchorUAV, nullptr);
	context->Draw(3, 0);
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 1, 1, &nullUAV, nullptr);
	context->CopyResource(anchorStaging, anchorOutput);
	context->Flush(); // Test harness only: production never flushes or waits.
	D3D11_MAPPED_SUBRESOURCE anchorMapped{};
	HRESULT anchorHR = DXGI_ERROR_WAS_STILL_DRAWING;
	for (int attempt = 0; attempt < 10000 && anchorHR == DXGI_ERROR_WAS_STILL_DRAWING; ++attempt) {
		anchorHR = context->Map(anchorStaging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &anchorMapped);
		// Test-only wait: SwitchToThread can burn the retry budget before WARP
		// finishes its first anchor draw. Keep nonblocking Map and allow 10 s.
		if (anchorHR == DXGI_ERROR_WAS_STILL_DRAWING) Sleep(1);
	}
	if (anchorHR != S_OK) { std::printf("anchor Map failed: %08lx\n", anchorHR); return 1; }
	Vec4 anchorValues[7];
	std::memcpy(anchorValues, anchorMapped.pData, sizeof(anchorValues));
	context->Unmap(anchorStaging, 0);
	for (const auto& value : anchorValues) {
		if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || !std::isfinite(value.w))
			fail("actual anchor shader did not overwrite the UAV sentinel with finite data");
	}
	if (anchorValues[6].y != 1.0f) fail("actual anchor shader did not publish AnchorWorld.w");
	std::printf("ACTUAL ANCHOR UAV / DO_NOT_WAIT readback: valid=%g, final=%g, light0=(%g,%g,%g)\n",
		anchorValues[6].y, anchorValues[1].y, anchorValues[2].x, anchorValues[2].y, anchorValues[2].z);
	anchorCB->Release(); anchorUAV->Release(); anchorOutput->Release(); anchorStaging->Release(); anchorVS->Release(); anchorPS->Release();
	std::printf("\n================================================================\n");
	if (failures > 0) {
		std::printf("PROBE FAILED: %d disagreement(s)\n", failures);
		return 1;
	}
	std::printf("PROBE OK\n");
	return 0;
}
