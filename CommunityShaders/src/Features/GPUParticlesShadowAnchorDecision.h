#pragma once

#include <cstdint>

namespace GPUParticlesShadowAnchor
{
	/**
	 * @brief The state of the shadow input the fixed world anchor probe measures.
	 * @details The probe measures the shadow map the PARTICLES read, at the slot
	 * the particle pass bound. That input can be missing: the volumetric shadow
	 * feature may not be loaded, it may have published no map this frame, or the
	 * directional shadow data may be gone. When it is missing there is no shadow
	 * to measure, and the probe must not run: a shadow map that is not bound
	 * reads as zero moments, and zero moments read as FULLY OCCLUDED, so
	 * publishing that would publish the map's absence as a shadow.
	 */
	enum class ShadowAnchorInput : int
	{
		/** @brief The shadow map and the directional shadow data are both there. */
		Available = 0,
		/** @brief Something the probe needs is missing, so there is nothing to measure. */
		Unavailable = 1
	};

	/**
	 * @brief What the production does with the probe's input and its last result.
	 * @details This is the ONE decision the fixed world anchor probe makes, and it
	 * is shared by the two places that need it: the submission gate (may the
	 * probe run this frame?) and the read back (may a completed measurement be
	 * shown?). Both answers come from the same rule, so they cannot disagree.
	 */
	struct ShadowAnchorDecision
	{
		/**
		 * @brief The probe may run: the shadow input is there right now.
		 * @details When this is false the probe is NOT submitted, and any
		 * measurement it had is not shown either - the input that produced it is
		 * gone.
		 */
		bool maySubmit = false;
		/**
		 * @brief A completed measurement may be shown.
		 * @details The numbers have to be valid AND the shadow input has to have
		 * been there when they were measured AND to be there now. A read back
		 * that arrives after the input went away must not put an old valid
		 * reading back on the panel as if it were current.
		 */
		bool mayDisplay = false;
		/**
		 * @brief The read back failed - and NOT the input being missing.
		 * @details A missing input is not a failure: there is simply nothing to
		 * measure, and the probe runs again as soon as the input is there. A
		 * failure is the read back producing unusable numbers while the input
		 * was there.
		 */
		bool gpuFailure = false;
	};

	/**
	 * @brief Decides what the fixed world anchor probe does with its input.
	 * @param a_inputNow The shadow input's state right now.
	 * @param a_inputLastFrame The shadow input's state on the frame the probe ran.
	 * @param a_dataValid Whether the numbers that came back are usable.
	 * @return The decision: may the probe run, may a measurement be shown, and
	 *         did the read back fail.
	 */
	inline ShadowAnchorDecision DecideShadowAnchor(ShadowAnchorInput a_inputNow, ShadowAnchorInput a_inputLastFrame, bool a_dataValid)
	{
		ShadowAnchorDecision decision;
		const bool inputNow = a_inputNow == ShadowAnchorInput::Available;
		const bool inputLastFrame = a_inputLastFrame == ShadowAnchorInput::Available;

		// The probe runs when the input is there, and only then.
		decision.maySubmit = inputNow;

		// A measurement may be shown when the numbers are usable and the input
		// was there when they were measured and is there now.
		decision.mayDisplay = a_dataValid && inputNow && inputLastFrame;

		// A missing input is never a GPU failure: there is nothing to measure,
		// and the probe runs again as soon as the input is back. The failure is
		// the read back producing unusable numbers while the input was there.
		decision.gpuFailure = !a_dataValid && inputNow;

		return decision;
	}
}
