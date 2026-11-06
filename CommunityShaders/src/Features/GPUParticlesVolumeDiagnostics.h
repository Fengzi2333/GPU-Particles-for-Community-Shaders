#pragma once
#include <cstdint>

namespace GPUParticlesVolume
{
	/// Session-only independent visibility experiments; never emitter configuration.
	struct VisibilityTests
	{
		bool bypassSpriteDepth = false;
		bool relaxCamera = false;
		bool disableSceneDepth = false;
	};
	struct SpriteDepthDecision
	{
		bool continueDraw, drawSprites, bindDepth;
	};
	/// An incompatible DSV is never bound, and sprites never lose their depth safety.
	inline SpriteDepthDecision DecideSpriteDepth(const VisibilityTests& tests, bool mismatch, bool hasVolumeRequests)
	{
		return { !mismatch || (tests.bypassSpriteDepth && hasVolumeRequests), !mismatch, !mismatch };
	}
	/// Relax only volume-specific camera provenance, never viewport validity.
	inline bool VolumeCameraGate(const VisibilityTests& tests, bool resolved, bool mirror, bool viewportValid)
	{
		return viewportValid && (tests.relaxCamera || (resolved && mirror));
	}
	/// Change request metadata only; sprite depth and authored emitter state are untouched.
	inline bool VolumeOcclusion(const VisibilityTests& tests, bool authoredOcclusion)
	{
		return authoredOcclusion && !tests.disableSceneDepth;
	}
	enum class DrawResult { NotReached, MissingInputs, NoAcceptedAssets, UploadFailed, Submitted };
	/// A fresh CPU snapshot is created at EVERY Draw entry, including early exits.
	struct VisibilityAttempt
	{
		bool valid = false;
		uint32_t frame = 0;
		int spriteMismatch = -1, mirror = -1, resolved = -1, cameraGate = -1, inverseFinite = -1;
		uint32_t requests = 0;
		bool previousCamera = false;
		DrawResult result = DrawResult::NotReached;
	};
}
