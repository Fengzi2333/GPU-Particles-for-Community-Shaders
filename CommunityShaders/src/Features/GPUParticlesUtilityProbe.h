#pragma once

#include <cstdint>
#include <d3d11.h>

namespace GPUParticlesUtilityProbe
{
	/**
	 * @brief The decision about a captured sample: whether it may be shown, and
	 *        where it was actually taken.
	 * @details A sample belongs to the anchor it was captured at. When the
	 * anchor is placed again, bound to a node, jumped back onto its node or
	 * cleared, the point is a DIFFERENT one, and a sample of the old point must
	 * not be shown as the new point's measurement.
	 *
	 * The world point the decision carries is the CAPTURED one, not the
	 * anchor's current one: an anchor that follows its node moves, and the
	 * sample still has to say where it was measured.
	 */
	struct SampleDecision
	{
		/** @brief Whether the sample may be shown as the current anchor's measurement. */
		bool accepted = false;
		/** @brief The world point the sample was taken at. */
		float sampleWorld[3]{ 0.0f, 0.0f, 0.0f };
	};

	/**
	 * @brief Decides whether a captured sample still describes the anchor.
	 * @param a_capturedRevision The anchor revision the sample was captured at.
	 * @param a_currentRevision The anchor's revision right now.
	 * @param a_capturedWorld The world point the sample was taken at.
	 * @return The decision, carrying the sampled world point.
	 */
	inline SampleDecision DecideSample(uint64_t a_capturedRevision, uint64_t a_currentRevision, const float* a_capturedWorld)
	{
		SampleDecision decision;
		decision.accepted = a_capturedRevision == a_currentRevision;
		if (a_capturedWorld) {
			decision.sampleWorld[0] = a_capturedWorld[0];
			decision.sampleWorld[1] = a_capturedWorld[1];
			decision.sampleWorld[2] = a_capturedWorld[2];
		}
		return decision;
	}

	/**
	 * @brief The state of the probe's completed sample: which anchor it belongs to.
	 * @details The sample's owner is the anchor REVISION it was captured at. The
	 * revision changes when the anchor is placed again, bound to a node, jumped
	 * back onto its node or cleared; it does not change while the anchor follows
	 * its node, because that is the same point.
	 *
	 * The state answers two questions, and both are asked at the moment they
	 * matter rather than only once:
	 *
	 *   - AcceptReadback(): may this read back become the completed sample? A
	 *     read back that arrives after the anchor was placed again describes the
	 *     OLD point and is dropped.
	 *   - CanDisplay(): may the completed sample be shown right now? It is asked
	 *     every time the readout is drawn, because the anchor can be replaced
	 *     long after the sample was completed - and until the question is asked
	 *     again, a finished sample of the old anchor would still be on the panel.
	 */
	struct SampleState
	{
		/** @brief The anchor revision the completed sample was captured at. */
		uint64_t revision = 0;
		/** @brief The world point the completed sample was taken at. */
		float sampleWorld[3]{ 0.0f, 0.0f, 0.0f };
		/** @brief Whether a completed sample exists at all. */
		bool haveSample = false;

		/**
		 * @brief Accepts a read back that was captured at a_capturedRevision.
		 * @param a_capturedRevision The anchor revision the read back was captured at.
		 * @param a_currentRevision The anchor's revision right now.
		 * @param a_capturedWorld The world point the read back was taken at.
		 * @return Whether the read back was accepted as the current anchor's measurement.
		 */
		bool AcceptReadback(uint64_t a_capturedRevision, uint64_t a_currentRevision, const float* a_capturedWorld)
		{
			const SampleDecision decision = DecideSample(a_capturedRevision, a_currentRevision, a_capturedWorld);
			revision = a_capturedRevision;
			sampleWorld[0] = decision.sampleWorld[0];
			sampleWorld[1] = decision.sampleWorld[1];
			sampleWorld[2] = decision.sampleWorld[2];
			haveSample = decision.accepted;
			return decision.accepted;
		}

		/**
		 * @brief Whether the completed sample may be shown right now.
		 * @param a_anchorEnabled Whether the anchor measurement is switched on.
		 * @param a_anchorCaptured Whether the anchor has a world point at all.
		 * @param a_currentRevision The anchor's revision right now.
		 * @return Whether the sample may be shown as the current anchor's measurement.
		 */
		bool CanDisplay(bool a_anchorEnabled, bool a_anchorCaptured, uint64_t a_currentRevision) const
		{
			if (!haveSample)
				return false;
			if (!a_anchorEnabled || !a_anchorCaptured)
				return false;
			// The sample belongs to the anchor revision it was captured at. A
			// replaced anchor is a different point, so its sample is not this
			// one's measurement any more.
			return revision == a_currentRevision;
		}
	};

	/** @brief Records only reflected Utility directional shadow PS contracts as shader private data. */
	void RegisterPixelShader(ID3D11PixelShader* shader, const void* bytecode, size_t size);
	/** @brief Queries whether a bound PS matches the directional Utility shadowmask contract and returns its t3/t4 slot. */
	bool QueryDirectionalShadowmaskContract(ID3D11PixelShader* shader, uint32_t& shadowSrvSlot) noexcept;
	/** @brief Measures the actual bound Utility draw inputs, at most once a second. */
	void BeforeDraw(ID3D11DeviceContext* context);
	/** @brief Captures the Utility shadowmask output immediately after a matching draw when requested. */
	void AfterDraw(ID3D11DeviceContext* context) noexcept;
	/** @brief Displays the latest completed nonblocking measurement. */
	void DrawReadout();
}
