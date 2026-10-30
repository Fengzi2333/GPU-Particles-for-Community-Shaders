// The host of the shadow camera probe.
//
// It runs the probe shader (shadow_camera_probe.hlsl) on a WARP device. The
// shader includes the PRODUCTION Volumetric Shadows helper and calls the
// PRODUCTION GetVSMShadow2D, so the code under test is the code the game runs.
//
// The oracle lives HERE, and it is INDEPENDENT: its own matrix arithmetic, its
// own projection, its own linearisation, its own cascade selection, its own
// fade, its own Chebyshev bound and its own texture filtering, all written out
// in C++ and never calling the shader's helpers. The shader's answer and the
// oracle's answer have to agree, case by case, at every camera angle.
//
// WHAT THE PROBE HOLDS FIXED
//
// The absolute world test point, the camera's position, the light space
// matrices, the shared shadow map's content and the cascade split distances
// are all the same for every camera angle. ONLY the camera's ViewProj rotates.
//
// The three runs differ in the shadow map's CONTENT, because the three
// questions need three different contents:
//
//   consistent - both cascades hold the SAME occlusion. Whatever the camera
//                does, the result may only change through the distance fade.
//   divergent  - the two cascades hold DIFFERENT data on purpose. This makes
//                the cascade SELECTION visible. It is an artificial setup: it
//                shows what a selection change would do, it is NOT evidence
//                about the real world, where the two cascades render the same
//                occluders at different resolutions.
//   spatial    - the map's content varies along the u axis, so the helper's
//                own saturate() on the light space position becomes visible.
//
// WHAT THE EXIT CODE MEANS
//
// It is the ASSERTION result of the probe's own hypotheses: the oracle and
// the shader agree, the bindings are where the probe thinks they are, the
// world to light mapping does not move with the camera, and the camera
// dependence the probe was built to expose is really there.
//
// It is NOT a statement that the production code is correct. The probe's
// finding is that the production code's shadow term for a FIXED world point
// DOES change with the camera's rotation, and the exit code says that this
// observation was reproduced and explained, not that it is desirable.
//
// Nothing here touches game data, MO2 or the game itself. The shadow map is
// a synthetic 64x64 texture the probe fills itself.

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
//
// The probe checks which one the shader really used, by comparing the values
// the shader reports against both.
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
// NDC depth loses precision when the near plane is small, and the oracle has
// to agree with the shader to a few decimals.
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

// The light space transform. It is given in the row vector convention, which
// is the convention the game uses for the light transform:
//
//   u = 0.5 + (worldX - 1000) / 500      the u axis, along the world's x
//   v = 0.5 + (worldZ - 300) / 20000     the v axis, along the world's z
//   z = (8000 - worldY) / 8000           the depth, along the world's y
//
// The u axis is DELIBERATELY narrow: the world point of case 2 lands outside
// it, so the helper's own saturate() on the light space position is visible.
//
// The u SHIFT moves the map's u range along the u axis, in u units. The two
// cascades of a real cascade split do not cover the same ground - the near one
// is small and the far one is large - and the shift is how the probe gives the
// two cascades DIFFERENT footprints, which is what the coverage run needs.
//
// The matrix below is the one the shader sees. The shader declares it
// column_major, so mul(matrix, vector) is the vector times matrix, and the
// coefficients of the vector are the matrix's COLUMNS.
static void MakeLightTransform(float* a_matrix, float a_uShift = 0.0f)
{
	const float uScale = 1.0f / 500.0f;
	const float vScale = 1.0f / 20000.0f;
	const float depthScale = 1.0f / 8000.0f;
	const float uOrigin = 0.5f - kCameraPosition.x * uScale + a_uShift;
	const float vOrigin = 0.5f - kCameraPosition.z * vScale;
	const float depthOrigin = 1.0f + kCameraPosition.y * depthScale;

	// row 0 is the coefficient of worldX for (u, v, z, w), and so on: the
	// shader reads the matrix's column c as the coefficients of the vector's
	// component c.
	a_matrix[0 * 4 + 0] = uScale;
	a_matrix[0 * 4 + 1] = 0.0f;
	a_matrix[0 * 4 + 2] = 0.0f;
	a_matrix[0 * 4 + 3] = 0.0f;

	a_matrix[1 * 4 + 0] = 0.0f;
	a_matrix[1 * 4 + 1] = 0.0f;
	a_matrix[1 * 4 + 2] = -depthScale;
	a_matrix[1 * 4 + 3] = 0.0f;

	a_matrix[2 * 4 + 0] = 0.0f;
	a_matrix[2 * 4 + 1] = vScale;
	a_matrix[2 * 4 + 2] = 0.0f;
	a_matrix[2 * 4 + 3] = 0.0f;

	a_matrix[3 * 4 + 0] = uOrigin;
	a_matrix[3 * 4 + 1] = vOrigin;
	a_matrix[3 * 4 + 2] = depthOrigin;
	a_matrix[3 * 4 + 3] = 1.0f;
}

// The test points. They are absolute world positions.
//
//   P1  3500 units in front of the camera, on the camera's axis. Its view
//       depth runs from 3500 (the camera looks at it) down to about 608 (the
//       camera looks away from it), so it crosses the cascade boundaries and
//       the far end of the fade.
//   P2  5000 units in front of the camera. Its view depth crosses the second
//       cascade's end (4000), where the helper returns 1 without looking at
//       the shadow map at all.
//   P3  off to the side, 781 units away. It stays inside the first cascade at
//       every angle, and its light space u is 1.5 - outside the shadow map.
//   P4  1500 units in front of the camera, with a light space u of 0.1. In the
//       coverage run both cascades cover it, because the far cascade's u range
//       is shifted by 0.75 and still reaches 0.85.
//   P5  1500 units in front of the camera, with a light space u of -0.25. The
//       near cascade does not reach it and the far one does (its u range is
//       shifted by 0.75), so only the far cascade covers it.
//   P6  800 units in front of the camera, with a light space u of -0.25, so
//       only the far cascade covers it AND the near one is the preferred
//       cascade: the production does not blend here, the cascade selection is
//       exactly zero. This is the case the fallback rule is about - the
//       preferred cascade does not reach the point, and the other one does.
//   P7  3600 units in front of the camera, with a light space u of 0.5, so
//       only the near cascade covers it AND the far one is the preferred
//       cascade: the cascade selection is exactly one. The other direction of
//       the same rule.
//
// The light space u of a point is 0.5 + (worldX - 1000) / 500, so the u values
// above are the world x values 800, 625 and 1500.
struct TestCase
{
	const char* name;
	Vec3 worldPoint;
};

static const TestCase kTestCases[] = {
	{ "P1 the fade and the cascade selection", { 1000.0f, 200.0f, -3200.0f } },
	{ "P2 beyond the cascade range", { 1000.0f, 1200.0f, -4700.0f } },
	{ "P3 outside the light space", { 1500.0f, 200.0f, -300.0f } },
	{ "P4 inside both cascades' footprints", { 800.0f, 200.0f, -1200.0f } },
	{ "P5 inside the far cascade's footprint only", { 625.0f, 200.0f, -1200.0f } },
	{ "P6 only the far cascade covers it, and the near one is preferred", { 625.0f, 200.0f, -500.0f } },
	{ "P7 only the near cascade covers it, and the far one is preferred", { 1000.0f, 200.0f, -3300.0f } },
};

static const int kTestCaseCount = static_cast<int>(sizeof(kTestCases) / sizeof(kTestCases[0]));

// The camera angles, in degrees. The camera's position never moves; only the
// direction it looks in rotates about the world's up.
static const float kCameraAngles[] = { 0.0f, 10.0f, 20.0f, 30.0f, 36.0f, 40.0f, 50.0f, 60.0f, 70.0f, 75.0f, 80.0f };
static const int kCameraAngleCount = static_cast<int>(sizeof(kCameraAngles) / sizeof(kCameraAngles[0]));

// The shared shadow map: 64x64 with two mips. The production helper picks the
// mip by the cascade: mip 1 for the first cascade and mip 0 for the second.
static const UINT kShadowMapSize = 64;
static const UINT kShadowMapMipCount = 2;

// ---------------------------------------------------------------------------
// The shadow map's content.
// ---------------------------------------------------------------------------

enum class ShadowMapMode
{
	Consistent,
	Divergent,
	Spatial,
	// The two cascades cover DIFFERENT ground: the far cascade's map is
	// shifted along the u axis, so a point can be inside one cascade's
	// footprint and outside the other's. This is the run that covers the four
	// coverage combinations.
	Coverage
};

static const char* ModeName(ShadowMapMode a_mode)
{
	switch (a_mode) {
	case ShadowMapMode::Consistent: return "consistent";
	case ShadowMapMode::Divergent: return "divergent";
	case ShadowMapMode::Spatial: return "spatial";
	case ShadowMapMode::Coverage: return "coverage";
	}
	return "?";
}

// The moments of one texel: x is the mean depth and y is the mean of the
// square. The moments (0, 0) mean "nothing is closer than the light's near
// plane", which the Chebyshev bound reads as fully occluded. The moments
// (1, 1) mean "nothing is closer than the light's far plane", which it reads
// as fully lit.
static Vec2 TexelMoments(ShadowMapMode a_mode, UINT a_mip, UINT a_x)
{
	const float u = (static_cast<float>(a_x) + 0.5f) / static_cast<float>(kShadowMapSize >> a_mip);
	switch (a_mode) {
	case ShadowMapMode::Consistent:
		// Both cascades hold the SAME occlusion.
		return { 0.0f, 0.0f };
	case ShadowMapMode::Divergent:
	case ShadowMapMode::Coverage:
		// The second cascade (mip 0) is lit, the first one (mip 1) is occluded.
		return (a_mip == 0) ? Vec2{ 1.0f, 1.0f } : Vec2{ 0.0f, 0.0f };
	case ShadowMapMode::Spatial:
		// Occluded at the two ends of the u axis, lit in the middle. The two
		// edge texels carry the same value, so the wrap at the seam is clean.
		{
			const bool occluded = (u < 0.25f) || (u > 0.75f);
			return occluded ? Vec2{ 0.0f, 0.0f } : Vec2{ 1.0f, 1.0f };
		}
	}
	return { 0.0f, 0.0f };
}

// The bilinear sample, with the WRAP addressing the probe's sampler uses.
//
// The wrap is applied to the CONTINUOUS coordinate, the way the hardware
// applies it, and the texel indices are then taken modulo the size. The probe
// uses wrap addressing on purpose: with the game's clamp addressing the
// helper's own saturate() would be invisible, because the address mode would
// clamp the coordinate anyway.
static Vec2 SampleMoments(ShadowMapMode a_mode, UINT a_mip, float a_u, float a_v)
{
	const int size = static_cast<int>(kShadowMapSize >> a_mip);
	const float wrappedU = a_u - std::floor(a_u);
	const float wrappedV = a_v - std::floor(a_v);
	const float x = wrappedU * static_cast<float>(size) - 0.5f;
	const float y = wrappedV * static_cast<float>(size) - 0.5f;
	const float fx = x - std::floor(x);
	const float fy = y - std::floor(y);
	const int x0 = static_cast<int>(std::floor(x));
	const int y0 = static_cast<int>(std::floor(y));

	auto wrap = [size](int a_index) {
		int wrapped = a_index % size;
		if (wrapped < 0) {
			wrapped += size;
		}
		return static_cast<UINT>(wrapped);
	};

	const Vec2 m00 = TexelMoments(a_mode, a_mip, wrap(x0));
	const Vec2 m10 = TexelMoments(a_mode, a_mip, wrap(x0 + 1));
	const Vec2 m01 = TexelMoments(a_mode, a_mip, wrap(x0));
	const Vec2 m11 = TexelMoments(a_mode, a_mip, wrap(x0 + 1));

	// The content only depends on u, so the two rows carry the same values and
	// the v filter does nothing. It is still written out, so the oracle models
	// the filter the hardware actually runs.
	const Vec2 top = { m00.x + (m10.x - m00.x) * fx, m00.y + (m10.y - m00.y) * fx };
	const Vec2 bottom = { m01.x + (m11.x - m01.x) * fx, m01.y + (m11.y - m01.y) * fx };
	return { top.x + (bottom.x - top.x) * fy, top.y + (bottom.y - top.y) * fy };
}

// ---------------------------------------------------------------------------
// The oracle. Its own arithmetic, no call into the shader.
// ---------------------------------------------------------------------------

static float Saturate(float a_value)
{
	return std::min(std::max(a_value, 0.0f), 1.0f);
}

static float Lerp(float a_from, float a_to, float a_t)
{
	return a_from + (a_to - a_from) * a_t;
}

static float SmoothStep(float a_edge0, float a_edge1, float a_x)
{
	const float t = Saturate((a_x - a_edge0) / (a_edge1 - a_edge0));
	return t * t * (3.0f - 2.0f * t);
}

// The Chebyshev bound on P(X >= t), the way the production helper computes it.
static float OracleComputeVSM(const Vec2& a_moments, float a_depth)
{
	const float variance = std::max(a_moments.y - a_moments.x * a_moments.x, 0.00001f);
	const float d = a_depth - a_moments.x;
	const float pMax = variance / (variance + d * d);
	return (a_depth <= a_moments.x) ? 1.0f : pMax;
}

// The bleeding reduction the production helper applies to the detailed shadow.
static float OracleReduceBleeding(float a_shadow, float a_amount)
{
	return Saturate((a_shadow - a_amount) / (1.0f - a_amount));
}

// What the oracle predicts for one case at one camera angle.
struct OracleResult
{
	float viewDepth = 0.0f;
	float ndcDepth = 0.0f;
	float fade = 0.0f;
	float fadeFactor = 0.0f;
	float cascadeSelect = 0.0f;
	unsigned primaryCascade = 0;
	bool blends = false;
	bool beyondRange = false;
	Vec3 lightSpace0;
	Vec3 lightSpace1;
	// The COVERAGE: whether each cascade's light space volume reaches the
	// point, and which cascades the reading came from (a bit mask: bit 0 is
	// cascade 0, bit 1 is cascade 1; zero means the map was not read at all).
	bool covered0 = false;
	bool covered1 = false;
	unsigned usedCascades = 0;
	// The cascade the reading came from: the preferred one when it covered the
	// point, the other one when only the other one covered it, and two when the
	// map was not read at all.
	unsigned actualCascade = 2;
	float shadow = 0.0f;
	float detailedShadow = 0.0f;
	// The map's own reading, with the cascade selection, the mip and the cascade
	// blend, but WITHOUT the distance fade. The production's shadow is
	// lerp(1, rawShadow, fadeFactor), and the host checks that composition
	// against the shader's own final shadow.
	float rawShadow = 0.0f;
};

// The valid range of the light space, the way the production judges it.
//
// The shadow map is a TEXTURE: the light space position is a texture
// coordinate, x and y are the map's UV and z is its depth, and all three run
// from zero to one. A point outside that range is not in the map at all, and
// sampling it would read the map's EDGE.
//
// This is the PRODUCTION's rule (VolumetricShadows::IsInsideShadowMapVolume),
// written out here because the oracle is the independent side of the
// comparison. The tolerance and the finite check are part of it.
static bool OracleIsInsideShadowMapVolume(const Vec3& a_lightSpace)
{
	const float components[3] = { a_lightSpace.x, a_lightSpace.y, a_lightSpace.z };
	for (int i = 0; i < 3; ++i) {
		if (!std::isfinite(components[i]))
			return false;
		if (components[i] < -1.0e-4f || components[i] > 1.0f + 1.0e-4f)
			return false;
	}
	return true;
}

// The oracle for the production helper.
//
// The view depth is the linear distance along the camera's view axis: the
// camera relative point is projected with the camera's view projection, and
// the NDC depth is linearised with the shared data block's camera data.
//
// The light space position is the absolute world point through the light
// transform, the cascade is picked from the view depth, the distance fade
// comes from the view depth as well, and the shadow map is sampled at the
// light space position of the picked cascade.
//
// THE COVERAGE. The production reads a cascade only when the point is inside
// that cascade's light space volume. The two cascades are blended only when
// BOTH cover the point, with one covering cascade that one is the reading,
// and with none the map is not read and the answer is "not occluded".
static OracleResult RunOracle(
	ShadowMapMode a_mode,
	const float* a_cameraViewProj,
	const float* a_lightTransform0,
	const float* a_lightTransform1,
	const Vec3& a_worldPoint)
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
	result.ndcDepth = clip.z / clip.w;
	// SharedData::GetScreenDepth: the camera data block holds (far, near,
	// far - near, near * far).
	result.viewDepth = (kNearPlane * kFarPlane) / (kFarPlane - result.ndcDepth * (kFarPlane - kNearPlane));

	// The light space position of both cascades, from the ABSOLUTE world point.
	Vec4 light0;
	Vec4 light1;
	MulRowVector(a_lightTransform0, { a_worldPoint.x, a_worldPoint.y, a_worldPoint.z, 1.0f }, light0);
	MulRowVector(a_lightTransform1, { a_worldPoint.x, a_worldPoint.y, a_worldPoint.z, 1.0f }, light1);
	result.lightSpace0 = { light0.x, light0.y, light0.z };
	result.lightSpace1 = { light1.x, light1.y, light1.z };
	result.covered0 = OracleIsInsideShadowMapVolume(result.lightSpace0);
	result.covered1 = OracleIsInsideShadowMapVolume(result.lightSpace1);

	// The fade and the cascade selection, computed BEFORE the range test, the
	// way the production's decomposition computes them: past the last cascade
	// they still have a value, and the range test is what decides whether the
	// map is read at all.
	result.fade = Saturate(result.viewDepth / kEndSplitDistances.y);
	result.fadeFactor = 1.0f - std::pow(result.fade * result.fade, 8.0f);
	result.cascadeSelect = Saturate((result.viewDepth - kStartSplitDistances.y)
		/ (kEndSplitDistances.x - kStartSplitDistances.y));
	result.primaryCascade = static_cast<unsigned>(result.cascadeSelect);
	result.blends = (result.cascadeSelect > 0.0f) && (result.cascadeSelect < 1.0f);

	if (result.viewDepth >= kEndSplitDistances.y) {
		result.beyondRange = true;
		result.shadow = 1.0f;
		result.detailedShadow = 1.0f;
		// The production returns before it reads the map, so the map's own
		// reading does not exist either. The decomposition reports one, and it
		// has to be the same: the production's early out IS one.
		result.rawShadow = 1.0f;
		return result;
	}

	auto sampleCascade = [&](unsigned a_cascade, const Vec3& a_lightSpace) {
		// The production saturates the XY before it samples. For a covered
		// point that is a no-op; it is written out because the production does
		// it.
		Vec3 clamped = a_lightSpace;
		clamped.x = Saturate(clamped.x);
		clamped.y = Saturate(clamped.y);
		const Vec2 moments = SampleMoments(a_mode, 1u - a_cascade, clamped.x, clamped.y);
		return OracleComputeVSM(moments, clamped.z);
	};

	const unsigned secondaryCascade = 1u - result.primaryCascade;
	const bool primaryCovered = (result.primaryCascade == 0u) ? result.covered0 : result.covered1;
	const bool secondaryCovered = (secondaryCascade == 0u) ? result.covered0 : result.covered1;
	const Vec3& primarySpace = (result.primaryCascade == 0u) ? result.lightSpace0 : result.lightSpace1;
	const Vec3& secondarySpace = (secondaryCascade == 0u) ? result.lightSpace0 : result.lightSpace1;

	float shadow = 1.0f;
	bool primaryUsed = false;
	bool secondaryUsed = false;

	if (primaryCovered) {
		shadow = sampleCascade(result.primaryCascade, primarySpace);
		primaryUsed = true;
		// The blend is between TWO READINGS, so it is only applied when both
		// cascades cover the point. With one cascade covering it, that one is
		// the reading.
		if (result.blends && secondaryCovered) {
			const float shadowBlend = sampleCascade(secondaryCascade, secondarySpace);
			shadow = Lerp(shadow, shadowBlend, SmoothStep(0.0f, 1.0f, result.cascadeSelect));
			secondaryUsed = true;
		}
	} else {
		// The PREFERRED cascade does not reach the point. The cascade selection
		// says which cascade is preferred, not that the other one is forbidden:
		// the other cascade may cover the point, and when it does, ITS reading
		// is the reading - with or without a blend.
		//
		// This is the rule the production had to be changed for. Before it, the
		// other cascade was only looked at while the two were being blended, so
		// a point that only the other cascade covered was answered with the
		// safe "not occluded" one.
		if (secondaryCovered) {
			shadow = sampleCascade(secondaryCascade, secondarySpace);
			secondaryUsed = true;
		}
	}

	result.usedCascades = 0u;
	result.actualCascade = 2u;
	if (primaryUsed) {
		result.usedCascades |= (1u << result.primaryCascade);
	}
	if (secondaryUsed) {
		result.usedCascades |= (1u << secondaryCascade);
	}
	// The cascade the reading came from, derived from the mask: one is cascade
	// 0, two is cascade 1, three means both were read and the preferred one is
	// the one the blend starts from, and zero means the map was not read.
	if (result.usedCascades == 1u)
		result.actualCascade = 0u;
	else if (result.usedCascades == 2u)
		result.actualCascade = 1u;
	else if (result.usedCascades == 3u)
		result.actualCascade = result.primaryCascade;

	result.shadow = Lerp(1.0f, shadow, result.fadeFactor);
	result.detailedShadow = Lerp(1.0f, OracleReduceBleeding(shadow, 0.2f), result.fadeFactor);
	// The map's own reading, before the fade: this is the factor the fade
	// multiplies, and the production's shadow is lerp(1, rawShadow, fadeFactor).
	result.rawShadow = shadow;
	return result;
}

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
// The D3D side.
// ---------------------------------------------------------------------------

struct alignas(16) ProbeCaseData
{
	Vec4 worldPoint;
};

// The nine pixels of a case, as the shader writes them.
struct alignas(16) CasePixels
{
	Vec4 shadow;          // x = the shadow, y = the detailed shadow, z = the NDC depth, w = the view depth
	Vec4 lightSpace0;     // xyz = cascade 0's raw light space position, w = cascade 1's x
	Vec4 mixed;           // x, y = the rest of cascade 1, z, w = the camera relative x and y
	Vec4 worldPoint;      // x = the camera relative z, y, z, w = the world point
	Vec4 cameraData;      // the shared data block's camera data
	Vec4 splitDistances;  // the cascade split distances
	Vec4 decomposition;   // x = the raw VSM, y = the fade factor, z = the fade ratio, w = the cascade selection
	Vec4 selection;       // x = the primary cascade, y = the blending flag, z = the beyond range flag, w = the decomposition's final shadow
	Vec4 coverage;        // x = the used cascades mask, y = cascade 0 covered, z = cascade 1 covered
};
static_assert(sizeof(CasePixels) == 144, "a case is nine float4 pixels");

// The offsets inside the blocks. They are the ones the shared headers put the
// members at, and the probe checks them: the shader echoes what it reads, so a
// wrong offset fails the run instead of quietly testing nothing.
static const UINT kCameraDataOffset = 528;         // b5: WaterData[25] + eight float4s + CameraData
static const UINT kCameraViewProjOffset = 128;      // b12: the third float4x4
static const UINT kCameraPosAdjustOffset = 640;     // b12: the forty first float4
static const UINT kBlockByteCount = 1024;

static bool Close(float a_actual, float a_expected, float a_tolerance)
{
	return std::fabs(a_actual - a_expected) <= a_tolerance;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);

	const std::string binPath = argc > 1 ? argv[1] : "shadow_camera_probe.bin";
	const std::string modeName = argc > 2 ? argv[2] : "consistent";

	ShadowMapMode mode = ShadowMapMode::Consistent;
	if (modeName == "divergent") {
		mode = ShadowMapMode::Divergent;
	} else if (modeName == "spatial") {
		mode = ShadowMapMode::Spatial;
	} else if (modeName == "coverage") {
		mode = ShadowMapMode::Coverage;
	} else if (modeName != "consistent") {
		std::printf("unknown mode: %s\n", modeName.c_str());
		return 2;
	}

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

	// The case table: the fixed world test points.
	std::vector<ProbeCaseData> caseData;
	for (const auto& testCase : kTestCases) {
		ProbeCaseData data;
		data.worldPoint = { testCase.worldPoint.x, testCase.worldPoint.y, testCase.worldPoint.z, 0.0f };
		caseData.push_back(data);
	}

	D3D11_BUFFER_DESC caseDesc{};
	caseDesc.ByteWidth = sizeof(ProbeCaseData) * caseData.size();
	caseDesc.Usage = D3D11_USAGE_IMMUTABLE;
	caseDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	caseDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	caseDesc.StructureByteStride = sizeof(ProbeCaseData);
	D3D11_SUBRESOURCE_DATA caseInit{};
	caseInit.pSysMem = caseData.data();
	ID3D11Buffer* caseBuffer = nullptr;
	hr = device->CreateBuffer(&caseDesc, &caseInit, &caseBuffer);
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

	// The shared shadow map. The production helper samples it at t18.
	ID3D11Texture2D* shadowMap = nullptr;
	ID3D11ShaderResourceView* shadowMapSRV = nullptr;
	{
		D3D11_TEXTURE2D_DESC texDesc{};
		texDesc.Width = kShadowMapSize;
		texDesc.Height = kShadowMapSize;
		texDesc.MipLevels = kShadowMapMipCount;
		texDesc.ArraySize = 1;
		texDesc.Format = DXGI_FORMAT_R32G32_FLOAT;
		texDesc.SampleDesc.Count = 1;
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		hr = device->CreateTexture2D(&texDesc, nullptr, &shadowMap);
		if (FAILED(hr) || !shadowMap) {
			std::printf("CreateTexture2D(shadowMap) failed: 0x%08lx\n", hr);
			return 1;
		}
		for (UINT mip = 0; mip < kShadowMapMipCount; ++mip) {
			const UINT size = kShadowMapSize >> mip;
			std::vector<float> texels(static_cast<size_t>(size) * size * 2, 0.0f);
			for (UINT y = 0; y < size; ++y) {
				for (UINT x = 0; x < size; ++x) {
					const Vec2 moments = TexelMoments(mode, mip, x);
					texels[(static_cast<size_t>(y) * size + x) * 2 + 0] = moments.x;
					texels[(static_cast<size_t>(y) * size + x) * 2 + 1] = moments.y;
				}
			}
			context->UpdateSubresource(shadowMap, mip, nullptr, texels.data(), static_cast<UINT>(size * 2 * sizeof(float)), 0);
		}
		hr = device->CreateShaderResourceView(shadowMap, nullptr, &shadowMapSRV);
		if (FAILED(hr) || !shadowMapSRV) {
			std::printf("CreateSRV(shadowMap) failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// The sampler. WRAP addressing on purpose: with the game's clamp
	// addressing the helper's own saturate() would be invisible.
	ID3D11SamplerState* sampler = nullptr;
	{
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
		samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		samplerDesc.MaxAnisotropy = 1;
		samplerDesc.MinLOD = 0;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
		hr = device->CreateSamplerState(&samplerDesc, &sampler);
		if (FAILED(hr) || !sampler) {
			std::printf("CreateSamplerState failed: 0x%08lx\n", hr);
			return 1;
		}
	}

	// The directional shadow light data, at t98. The layout is the production
	// one: two projections, two inverse projections and the two pairs of split
	// distances.
	//
	// The two cascades carry the SAME transform in every run but the coverage
	// one: the probe is about the camera, and a different transform per cascade
	// would be a second variable. In the coverage run the far cascade's map
	// covers different ground - the near cascade of a real cascade split is
	// small and the far one is large - and that is what makes the four
	// coverage combinations reachable.
	float lightTransform0[16];
	float lightTransform1[16];
	MakeLightTransform(lightTransform0);
	MakeLightTransform(lightTransform1, mode == ShadowMapMode::Coverage ? 0.75f : 0.0f);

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
		const float* transform = (cascade == 0) ? lightTransform0 : lightTransform1;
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

	// The shared data block: only the camera data matters here. It is (far,
	// near, far - near, near * far), the four numbers the shared header's
	// GetScreenDepth divides with.
	{
		std::vector<uint8_t> bytes(kBlockByteCount, 0);
		const float cameraData[4] = { kFarPlane, kNearPlane, kFarPlane - kNearPlane, kNearPlane * kFarPlane };
		std::memcpy(&bytes[kCameraDataOffset], cameraData, sizeof(cameraData));
		if (!writeBlock(sharedDataBuffer, bytes))
			return 1;
	}
	if (!writeBlock(featureDataBuffer, std::vector<uint8_t>(kBlockByteCount, 0)))
		return 1;

	// The render target: one pixel per part per case.
	const UINT pixelCount = static_cast<UINT>(kTestCaseCount) * 9u;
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

	// The results, one entry per case and angle.
	struct Result
	{
		float shadow = 0.0f;
		float detailedShadow = 0.0f;
		float ndcDepth = 0.0f;
		float viewDepth = 0.0f;
		Vec3 lightSpace0;
		Vec3 lightSpace1;
		Vec3 cameraRelative;
		Vec3 worldPoint;
		Vec4 cameraData;
		Vec4 splitDistances;
		// The production's decomposition, as the shader reports it.
		float rawShadow = 0.0f;
		float fadeFactor = 0.0f;
		float fadeRatio = 0.0f;
		float cascadeSelect = 0.0f;
		unsigned primaryCascade = 0;
		bool blends = false;
		bool beyondRange = false;
		float decomposedShadow = 0.0f;
		// The coverage, as the production's own decomposition reports it.
		unsigned usedCascades = 0;
		unsigned actualCascade = 2;
		bool coveredCascade0 = false;
		bool coveredCascade1 = false;
	};
	std::vector<Result> results(static_cast<size_t>(kTestCaseCount) * kCameraAngleCount);

	auto drawAndRead = [&](int a_angleIndex) -> bool {
		const float radians = kCameraAngles[a_angleIndex] * 3.14159265358979323846f / 180.0f;
		// The per frame block: the camera's view projection and the camera's
		// position. Only these two change from angle to angle.
		std::vector<uint8_t> bytes(kBlockByteCount, 0);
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
		// The render target is cleared to a colour the shader never writes, so
		// a target the draw did not reach is distinguishable from a target the
		// shader wrote zeros into.
		const float clearColour[4] = { -1.0f, -2.0f, -3.0f, -4.0f };
		context->ClearRenderTargetView(targetRTV, clearColour);		context->VSSetShader(vertexShader, nullptr, 0);
		context->PSSetShader(pixelShader, nullptr, 0);
		ID3D11ShaderResourceView* resources[3] = { caseSRV, shadowMapSRV, lightSRV };
		context->PSSetShaderResources(0, 1, &resources[0]);
		context->PSSetShaderResources(18, 1, &resources[1]);
		context->PSSetShaderResources(98, 1, &resources[2]);
		context->PSSetSamplers(0, 1, &sampler);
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
		ID3D11SamplerState* nullSampler = nullptr;
		context->PSSetShaderResources(0, 1, &nullSRV);
		context->PSSetShaderResources(18, 1, &nullSRV);
		context->PSSetShaderResources(98, 1, &nullSRV);
		context->PSSetSamplers(0, 1, &nullSampler);
		context->PSSetShader(nullptr, nullptr, 0);
		context->VSSetShader(nullptr, nullptr, 0);
		context->OMSetRenderTargets(0, nullptr, nullptr);

		context->CopyResource(targetStaging, target);
		HRESULT removedAfterCopy = device->GetDeviceRemovedReason();
		if (FAILED(removedAfterCopy)) {
			std::printf("the device was removed by the copy: 0x%08lx\n", removedAfterCopy);
			return false;
		}
		context->CopyResource(targetStaging, target);
		D3D11_MAPPED_SUBRESOURCE readback{};
		HRESULT mapHr = context->Map(targetStaging, 0, D3D11_MAP_READ, 0, &readback);
		if (FAILED(mapHr)) {
			std::printf("Map(staging) failed: 0x%08lx\n", mapHr);
			return false;
		}
		std::vector<Vec4> pixels(pixelCount);
		std::memcpy(pixels.data(), readback.pData, sizeof(Vec4) * pixelCount);
		context->Unmap(targetStaging, 0);

		for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
			const Vec4* parts = &pixels[static_cast<size_t>(caseIndex) * 9u];
			Result& result = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + a_angleIndex];
			result.shadow = parts[0].x;
			result.detailedShadow = parts[0].y;
			result.ndcDepth = parts[0].z;
			result.viewDepth = parts[0].w;
			result.lightSpace0 = { parts[1].x, parts[1].y, parts[1].z };
			result.lightSpace1 = { parts[1].w, parts[2].x, parts[2].y };
			result.cameraRelative = { parts[2].z, parts[2].w, parts[3].x };
			result.worldPoint = { parts[3].y, parts[3].z, parts[3].w };
			result.cameraData = parts[4];
			result.splitDistances = parts[5];
			result.rawShadow = parts[6].x;
			result.fadeFactor = parts[6].y;
			result.fadeRatio = parts[6].z;
			result.cascadeSelect = parts[6].w;
			result.primaryCascade = static_cast<unsigned>(parts[7].x + 0.5f);
			result.blends = parts[7].y > 0.5f;
			result.beyondRange = parts[7].z > 0.5f;
			result.decomposedShadow = parts[7].w;
			result.usedCascades = static_cast<unsigned>(parts[8].x + 0.5f);
			result.coveredCascade0 = parts[8].y > 0.5f;
			result.coveredCascade1 = parts[8].z > 0.5f;
			result.actualCascade = static_cast<unsigned>(parts[8].w + 0.5f);
		}
		return true;
	};

	// -------------------------------------------------------------------------
	// The run: one draw per camera angle.
	// -------------------------------------------------------------------------
	std::printf("================================================================\n");
	std::printf("the shadow camera probe: the shadow map mode '%s'\n", ModeName(mode));
	switch (mode) {
	case ShadowMapMode::Consistent:
		std::printf("  both cascades hold the SAME occlusion (fully occluded)\n");
		break;
	case ShadowMapMode::Divergent:
		std::printf("  the cascades hold DIFFERENT data on purpose (the second one lit, the first one occluded)\n");
		std::printf("  this is an artificial setup: it shows what a cascade SELECTION change would do\n");
		break;
	case ShadowMapMode::Spatial:
		std::printf("  the content varies along the u axis (occluded at the two ends, lit in the middle)\n");
		break;
	case ShadowMapMode::Coverage:
		std::printf("  the two cascades cover DIFFERENT ground: the far cascade's map is shifted by 0.75 in u\n");
		std::printf("  this is the run that covers the four coverage combinations\n");
		break;
	}
	std::printf("================================================================\n");

	std::vector<std::vector<OracleResult>> oracleResults(static_cast<size_t>(kTestCaseCount),
		std::vector<OracleResult>(kCameraAngleCount));

	for (int angleIndex = 0; angleIndex < kCameraAngleCount; ++angleIndex) {
		const float angle = kCameraAngles[angleIndex];
		const float radians = angle * 3.14159265358979323846f / 180.0f;
		if (!drawAndRead(angleIndex))
			return 1;

		float cameraViewProj[16];
		MakeCameraViewProj(radians, cameraViewProj);
		for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
			oracleResults[static_cast<size_t>(caseIndex)][static_cast<size_t>(angleIndex)] =
				RunOracle(mode, cameraViewProj, lightTransform0, lightTransform1, kTestCases[caseIndex].worldPoint);
		}
	}

	// -------------------------------------------------------------------------
	// The report.
	// -------------------------------------------------------------------------
	std::printf("\nthe camera's position is fixed at (%.2f, %.2f, %.2f); only its ViewProj rotates.\n",
		kCameraPosition.x, kCameraPosition.y, kCameraPosition.z);
	std::printf("the near plane is %.1f, the far plane is %.1f, the vertical field of view is 60 degrees.\n",
		kNearPlane, kFarPlane);
	std::printf("the cascade split distances: the first cascade ends at %.0f, the second one at %.0f, the second one starts at %.0f.\n",
		kEndSplitDistances.x, kEndSplitDistances.y, kStartSplitDistances.y);
	std::printf("the shadow map is %ux%u with %u mips; the production helper picks mip 1 for the first cascade and mip 0 for the second.\n\n",
		kShadowMapSize, kShadowMapSize, kShadowMapMipCount);

	for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
		const TestCase& testCase = kTestCases[caseIndex];
		std::printf("--------------------------------------------------------------------------------\n");
		std::printf("case %d  %s\n", caseIndex, testCase.name);
		std::printf("  the world point is FIXED at (%.2f, %.2f, %.2f)\n",
			testCase.worldPoint.x, testCase.worldPoint.y, testCase.worldPoint.z);
		std::printf("  %6s %14s %14s %7s %9s %14s %14s %14s\n",
			"angle", "viewDepth", "viewDepth(or)", "cascade", "fade", "shadow", "shadow(oracle)", "detailed");
		std::printf("  %6s %14s %14s %7s %9s %14s %14s %14s\n",
			"", "(shader)", "", "", "", "(shader)", "", "(shader)");

		float minShadow = 1.0e30f;
		float maxShadow = -1.0e30f;
		float maxViewDepthDrift = 0.0f;
		float maxLightSpaceDrift = 0.0f;
		bool sawBeyondRange = false;
		bool sawInsideRange = false;

		for (int angleIndex = 0; angleIndex < kCameraAngleCount; ++angleIndex) {
			const Result& result = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + angleIndex];
			const OracleResult& oracle = oracleResults[static_cast<size_t>(caseIndex)][static_cast<size_t>(angleIndex)];

			std::printf("  %5.1f %14.4f %14.4f %7u %9.5f %14.7f %14.7f %14.7f\n",
				kCameraAngles[angleIndex],
				result.viewDepth, oracle.viewDepth,
				oracle.primaryCascade, oracle.fade,
				result.shadow, oracle.shadow, result.detailedShadow);

			// The oracle and the shader have to agree.
			if (!Close(result.shadow, oracle.shadow, 1e-4f)) {
				fail("the shadow and the oracle disagree");
			}
			if (!Close(result.detailedShadow, oracle.detailedShadow, 1e-4f)) {
				fail("the detailed shadow and the oracle disagree");
			}
			if (!Close(result.viewDepth, oracle.viewDepth, 0.05f)) {
				fail("the view depth and the oracle disagree");
			}
			if (!Close(result.ndcDepth, oracle.ndcDepth, 1e-5f)) {
				fail("the NDC depth and the oracle disagree");
			}

			// The DECOMPOSITION, field by field: the map's own reading, the fade's
			// contribution, the raw fade ratio and the cascade selection. These
			// are the numbers the GPUParticles shadow diagnostic shows in its
			// 'Raw VSM' and 'Distance fade' views.
			if (!Close(result.rawShadow, oracle.rawShadow, 1e-4f)) {
				fail("the raw VSM and the oracle disagree");
			}
			if (!Close(result.fadeFactor, oracle.fadeFactor, 1e-4f)) {
				fail("the fade factor and the oracle disagree");
			}
			if (!Close(result.fadeRatio, oracle.fade, 1e-4f)) {
				fail("the fade ratio and the oracle disagree");
			}
			if (!Close(result.cascadeSelect, oracle.cascadeSelect, 1e-5f)) {
				fail("the cascade selection and the oracle disagree");
			}
			if (result.primaryCascade != oracle.primaryCascade) {
				fail("the primary cascade and the oracle disagree");
			}
			if (result.blends != oracle.blends) {
				fail("the blending flag and the oracle disagree");
			}
			if (result.beyondRange != oracle.beyondRange) {
				fail("the beyond range flag and the oracle disagree");
			}

			// The COVERAGE: which cascades the production read, and whether each
			// cascade's light space volume reaches the point. The production only
			// reads a cascade that covers the point, so this is the check that
			// an out of range point is not read from the map's edge.
			if (result.usedCascades != oracle.usedCascades) {
				fail("the used cascades and the oracle disagree");
			}
			if (result.coveredCascade0 != oracle.covered0 || result.coveredCascade1 != oracle.covered1) {
				fail("the coverage and the oracle disagree");
			}

			// The cascade the reading came from. It has to agree with the
			// oracle, and it has to agree with the used cascades mask: a mask of
			// one means cascade 0, a mask of two means cascade 1, a mask of zero
			// means the map was not read at all, and a mask of three means both
			// were read and the preferred one is the one the blend starts from.
			if (result.actualCascade != oracle.actualCascade) {
				fail("the actual cascade and the oracle disagree");
			}
			{
				unsigned expected = 2u;
				if (oracle.usedCascades == 1u)
					expected = 0u;
				else if (oracle.usedCascades == 2u)
					expected = 1u;
				else if (oracle.usedCascades == 3u)
					expected = oracle.primaryCascade;
				if (result.actualCascade != expected) {
					fail("the actual cascade and the used cascades disagree");
				}
			}

			// The decomposition did not change the production: the wrapper and the
			// decomposition have to return the same shadow.
			if (!Close(result.decomposedShadow, result.shadow, 1e-6f)) {
				fail("the decomposition and the production wrapper disagree");
			}

			// THE COMPOSITION, from the oracle's own numbers: the production's
			// shadow IS lerp(1, raw VSM, fade factor). This is the independent
			// check of the two factors the diagnostic shows separately - if the
			// production ever stopped being that composition, this fails.
			const float composed = Lerp(1.0f, oracle.rawShadow, oracle.fadeFactor);
			if (!Close(composed, result.shadow, 1e-4f)) {
				fail("the raw VSM weighted by the fade factor is not the production's shadow");
			}

			// The bindings have to be where the probe thinks they are.
			if (!Close(result.cameraData.x, kFarPlane, 1e-4f) || !Close(result.cameraData.y, kNearPlane, 1e-4f)
				|| !Close(result.cameraData.z, kFarPlane - kNearPlane, 1e-3f)
				|| !Close(result.cameraData.w, kNearPlane * kFarPlane, 1.0f)) {
				fail("the shared data block's camera data is not where the probe put it");
			}
			if (!Close(result.splitDistances.x, kEndSplitDistances.x, 1e-4f)
				|| !Close(result.splitDistances.y, kEndSplitDistances.y, 1e-4f)
				|| !Close(result.splitDistances.z, kStartSplitDistances.x, 1e-4f)
				|| !Close(result.splitDistances.w, kStartSplitDistances.y, 1e-4f)) {
				fail("the cascade split distances are not where the probe put them");
			}
			if (!Close(result.cameraRelative.x, testCase.worldPoint.x - kCameraPosition.x, 1e-3f)
				|| !Close(result.cameraRelative.y, testCase.worldPoint.y - kCameraPosition.y, 1e-3f)
				|| !Close(result.cameraRelative.z, testCase.worldPoint.z - kCameraPosition.z, 1e-3f)) {
				fail("the camera relative position is not what the probe asked for");
			}
			if (!Close(result.worldPoint.x, testCase.worldPoint.x, 1e-3f)
				|| !Close(result.worldPoint.y, testCase.worldPoint.y, 1e-3f)
				|| !Close(result.worldPoint.z, testCase.worldPoint.z, 1e-3f)) {
				fail("the world point the shader read is not the one the probe asked for");
			}

			// The light space position: the shader's own product against the
			// oracle's, in the row vector convention the column_major
			// declaration implies.
			const OracleResult& oracle0 = oracle;
			if (!Close(result.lightSpace0.x, oracle0.lightSpace0.x, 1e-3f)
				|| !Close(result.lightSpace0.y, oracle0.lightSpace0.y, 1e-3f)
				|| !Close(result.lightSpace0.z, oracle0.lightSpace0.z, 1e-3f)
				|| !Close(result.lightSpace1.x, oracle0.lightSpace1.x, 1e-3f)
				|| !Close(result.lightSpace1.y, oracle0.lightSpace1.y, 1e-3f)
				|| !Close(result.lightSpace1.z, oracle0.lightSpace1.z, 1e-3f)) {
				fail("the light space position and the oracle disagree");
			}

			// The matrix conventions are PINNED, so a silent convention change
			// cannot make the run pass for the wrong reason: the shader's light
			// space position has to be the row vector product (the
			// column_major declaration) and must NOT be the column vector
			// product, and the view depth has to be the column vector product
			// (the row_major declaration) and must NOT be the row vector one.
			{
				Vec4 wrongLight;
				MulColumnVector(lightTransform0,
					{ testCase.worldPoint.x, testCase.worldPoint.y, testCase.worldPoint.z, 1.0f }, wrongLight);
				if (Close(wrongLight.x, result.lightSpace0.x, 1e-3f)
					&& Close(wrongLight.y, result.lightSpace0.y, 1e-3f)
					&& Close(wrongLight.z, result.lightSpace0.z, 1e-3f)) {
					fail("the light space position also matches the column vector product: the matrix convention is not pinned");
				}
			}
			{
				float cameraViewProj[16];
				MakeCameraViewProj(kCameraAngles[angleIndex] * 3.14159265358979323846f / 180.0f, cameraViewProj);
				Vec4 wrong;
				MulRowVector(cameraViewProj,
					{ testCase.worldPoint.x - kCameraPosition.x,
					  testCase.worldPoint.y - kCameraPosition.y,
					  testCase.worldPoint.z - kCameraPosition.z,
					  1.0f },
					wrong);
				const float wrongNdc = wrong.z / wrong.w;
				const float wrongViewDepth = (kNearPlane * kFarPlane)
					/ (kFarPlane - wrongNdc * (kFarPlane - kNearPlane));
				if (Close(wrongViewDepth, result.viewDepth, 0.05f)) {
					fail("the view depth also matches the row vector product: the camera matrix convention is not pinned");
				}
			}

			minShadow = std::min(minShadow, result.shadow);
			maxShadow = std::max(maxShadow, result.shadow);
			if (oracle.beyondRange) {
				sawBeyondRange = true;
			} else {
				sawInsideRange = true;
			}
		}

		// The control: the world to light mapping must not move with the camera.
		for (int angleIndex = 1; angleIndex < kCameraAngleCount; ++angleIndex) {
			const Result& first = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + 0];
			const Result& other = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + angleIndex];
			maxLightSpaceDrift = std::max(maxLightSpaceDrift,
				std::fabs(other.lightSpace0.x - first.lightSpace0.x));
			maxLightSpaceDrift = std::max(maxLightSpaceDrift,
				std::fabs(other.lightSpace0.y - first.lightSpace0.y));
			maxLightSpaceDrift = std::max(maxLightSpaceDrift,
				std::fabs(other.lightSpace0.z - first.lightSpace0.z));
			maxLightSpaceDrift = std::max(maxLightSpaceDrift,
				std::fabs(other.lightSpace1.x - first.lightSpace1.x));
			maxLightSpaceDrift = std::max(maxLightSpaceDrift,
				std::fabs(other.lightSpace1.y - first.lightSpace1.y));
			maxLightSpaceDrift = std::max(maxLightSpaceDrift,
				std::fabs(other.lightSpace1.z - first.lightSpace1.z));
		}
		const Result& firstResult = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + 0];
		const Result& lastResult = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + kCameraAngleCount - 1];
		maxViewDepthDrift = std::fabs(lastResult.viewDepth - firstResult.viewDepth);

		std::printf("  the light space position is the SAME at every angle (the largest drift is %.8f)\n", maxLightSpaceDrift);
		std::printf("  the view depth moves from %.4f to %.4f over the rotation\n",
			firstResult.viewDepth, lastResult.viewDepth);
		std::printf("  the shadow at the FIXED world point moves from %.7f to %.7f\n", minShadow, maxShadow);
		// The two factors the GPUParticles shadow diagnostic shows separately: the
		// map's own reading and the distance fade's contribution. Which of the
		// two moved is the question the diagnostic exists to answer, so the probe
		// prints both.
		std::printf("  the raw VSM at the FIXED world point moves from %.7f to %.7f\n",
			firstResult.rawShadow, lastResult.rawShadow);
		std::printf("  the fade factor at the FIXED world point moves from %.7f to %.7f\n",
			firstResult.fadeFactor, lastResult.fadeFactor);
		if (maxLightSpaceDrift > 1e-4f) {
			fail("the light space position moved with the camera: the control case failed");
		}

		// The run specific observations.
		if (mode == ShadowMapMode::Consistent) {
			if (caseIndex == 0) {
				const float change = firstResult.shadow - lastResult.shadow;
				std::printf("  FINDING: the two cascades agree, so the ONLY thing that can change the result is the fade.\n");
				std::printf("           the shadow moved by %.7f while the camera rotated by %.1f degrees.\n",
					change, kCameraAngles[kCameraAngleCount - 1] - kCameraAngles[0]);
				if (std::fabs(change) < 0.05f) {
					fail("the camera dependence the probe was built to expose is not there");
				}
			}
			if (caseIndex == 1) {
				std::printf("  the case is beyond the cascade range at %s angles and inside it at the others.\n",
					sawBeyondRange ? "some" : "no");
				if (!sawBeyondRange || !sawInsideRange) {
					fail("the case never crossed the end of the cascade range");
				}
				for (int angleIndex = 0; angleIndex < kCameraAngleCount; ++angleIndex) {
					const Result& result = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + angleIndex];
					const OracleResult& oracle = oracleResults[static_cast<size_t>(caseIndex)][static_cast<size_t>(angleIndex)];
					if (oracle.beyondRange && !Close(result.shadow, 1.0f, 1e-6f)) {
						fail("beyond the cascade range the helper did not return 1");
					}
					if (!oracle.beyondRange && Close(result.shadow, 1.0f, 1e-6f)) {
						fail("inside the cascade range the helper returned 1 anyway");
					}
				}
			}
		}
		if (mode == ShadowMapMode::Divergent && caseIndex == 0) {
			std::printf("  the cascade the helper picked: %u at %.0f degrees and %u at %.0f degrees\n",
				oracleResults[0][0].primaryCascade, kCameraAngles[0],
				oracleResults[0][kCameraAngleCount - 1].primaryCascade, kCameraAngles[kCameraAngleCount - 1]);
			std::printf("  the shadow moved from %.7f to %.7f\n", firstResult.shadow, lastResult.shadow);
			if (firstResult.shadow < 0.9f || lastResult.shadow > 0.01f) {
				fail("the cascade selection did not become visible");
			}
			if (oracleResults[0][0].primaryCascade == oracleResults[0][kCameraAngleCount - 1].primaryCascade) {
				fail("the cascade selection did not change over the rotation");
			}
		}
		if (mode == ShadowMapMode::Spatial && caseIndex == 2) {
			// What the helper does with a point OUTSIDE the map. The map is not
			// read at all, so the answer is the safe "not occluded" one.
			//
			// This is the behaviour that CHANGED: the helper used to saturate
			// the light space position into the map and read its EDGE, so an
			// outside point was measured against the edge texel. The edge
			// reading is not a measurement of this point.
			float cameraViewProj[16];
			MakeCameraViewProj(kCameraAngles[0] * 3.14159265358979323846f / 180.0f, cameraViewProj);
			const OracleResult oracle = RunOracle(mode, cameraViewProj, lightTransform0, lightTransform1, kTestCases[2].worldPoint);
			std::printf("  the raw light space u is %.4f (outside the shadow map)\n", oracle.lightSpace0.x);
			std::printf("  the map is not read: the answer is %.7f (the safe 'not occluded' one)\n", firstResult.shadow);
			if (oracle.covered0 || oracle.covered1) {
				fail("the point outside the map is reported as covered");
			}
			if (!Close(firstResult.shadow, 1.0f, 1e-4f)) {
				fail("a point outside the map was not left unoccluded");
			}
		}
		std::printf("\n");
	}

	// -------------------------------------------------------------------------
	// The coverage run: the four combinations, and what each of them answers.
	// -------------------------------------------------------------------------
	if (mode == ShadowMapMode::Coverage) {
		bool sawNeither = false;
		bool sawOnlyCascade0 = false;
		bool sawOnlyCascade1 = false;
		bool sawBoth = false;
		// The same combinations again, but in the regime where the production
		// does NOT blend the two cascades: the cascade selection is exactly zero
		// or exactly one, so the preferred cascade is the only one the
		// production used to look at. This is the regime the fallback rule is
		// about, and it has to be reached as well - the four combinations of
		// the blended regime do not cover it.
		bool sawNeitherWithoutBlend = false;
		bool sawOnlyCascade0WithoutBlend = false;
		bool sawOnlyCascade1WithoutBlend = false;
		for (int caseIndex = 0; caseIndex < kTestCaseCount; ++caseIndex) {
			for (int angleIndex = 0; angleIndex < kCameraAngleCount; ++angleIndex) {
				const OracleResult& oracle = oracleResults[static_cast<size_t>(caseIndex)][static_cast<size_t>(angleIndex)];
				const Result& result = results[static_cast<size_t>(caseIndex) * kCameraAngleCount + angleIndex];
				if (oracle.beyondRange)
					continue;
				switch (oracle.usedCascades) {
				case 0u:
					sawNeither = true;
					if (!oracle.blends)
						sawNeitherWithoutBlend = true;
					// Nothing covers the point: the map is not read, and the
					// answer is the safe "not occluded" one.
					if (!Close(result.shadow, 1.0f, 1e-4f)) {
						fail("a point no cascade covers was not left unoccluded");
					}
					break;
				case 1u:
					sawOnlyCascade0 = true;
					if (!oracle.blends)
						sawOnlyCascade0WithoutBlend = true;
					// Only cascade 0 covers it, and cascade 0 holds the
					// OCCLUDING moments: the answer is the occluded one.
					if (result.shadow > 0.5f) {
						fail("only cascade 0 covers the point, but the answer is the lit one");
					}
					break;
				case 2u:
					sawOnlyCascade1 = true;
					if (!oracle.blends)
						sawOnlyCascade1WithoutBlend = true;
					// Only cascade 1 covers it, and cascade 1 holds the LIT
					// moments: the answer is the lit one.
					if (result.shadow < 0.5f) {
						fail("only cascade 1 covers the point, but the answer is the occluded one");
					}
					break;
				case 3u:
					sawBoth = true;
					break;
				}
			}
		}
		std::printf("the coverage combinations that occurred: neither %s, only cascade 0 %s, only cascade 1 %s, both %s\n",
			sawNeither ? "yes" : "no", sawOnlyCascade0 ? "yes" : "no",
			sawOnlyCascade1 ? "yes" : "no", sawBoth ? "yes" : "no");
		std::printf("the same combinations WITHOUT a blend: neither %s, only cascade 0 %s, only cascade 1 %s\n",
			sawNeitherWithoutBlend ? "yes" : "no", sawOnlyCascade0WithoutBlend ? "yes" : "no",
			sawOnlyCascade1WithoutBlend ? "yes" : "no");
		if (!sawNeither || !sawOnlyCascade0 || !sawOnlyCascade1 || !sawBoth) {
			fail("not every coverage combination was reached: the run does not cover the contract");
		}
		if (!sawNeitherWithoutBlend || !sawOnlyCascade0WithoutBlend || !sawOnlyCascade1WithoutBlend) {
			fail("not every coverage combination was reached WITHOUT a blend: the fallback rule is not covered");
		}
	}

	// -------------------------------------------------------------------------
	// The verdict.
	// -------------------------------------------------------------------------
	std::printf("================================================================\n");
	if (failures == 0) {
		std::printf("PROBE OK (mode '%s'): the oracle and the production helper agree everywhere,\n", ModeName(mode));
		std::printf("  the world to light mapping does not move with the camera, and the camera\n");
		std::printf("  dependence the probe was built to expose is reproduced and explained.\n");
		std::printf("  This is a LOCALISATION result, not a verdict on the production code.\n");
	} else {
		std::printf("PROBE FAILED (mode '%s'): %d check(s) failed.\n", ModeName(mode), failures);
	}
	std::printf("================================================================\n");

	if (failures > 0)
		return 1;
	return 0;
}
