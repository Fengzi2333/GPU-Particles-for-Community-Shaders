#pragma once

#include <cmath>
#include <cstdint>

namespace GPUParticlesUtil
{
	/**
	 * @brief The viewport the scene was rasterised with, in the form the draw needs.
	 * @details The particle draw does not run where the scene was rasterised any
	 *          more - it runs in the post processing pass, where the current
	 *          viewport belongs to whatever the engine did last (the volumetric
	 *          lighting pass runs at half resolution, for one). The viewport the
	 *          scene itself was drawn with is therefore captured where the scene
	 *          was drawn and carried over.
	 */
	struct SceneViewport
	{
		float x = 0.0f;
		float y = 0.0f;
		float width = 0.0f;
		float height = 0.0f;
		float minDepth = 0.0f;
		float maxDepth = 1.0f;

		/**
		 * @brief Whether the viewport is usable as a draw viewport.
		 * @details A viewport that is not finite, has no area, or carries an
		 *          inverted depth range would put the draw into undefined
		 *          territory, and a NaN that reached the rasterizer would not
		 *          show up as an error - it would simply draw nothing, or draw
		 *          everywhere. Every field is therefore checked.
		 */
		bool IsUsable() const
		{
			if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height))
				return false;
			if (!std::isfinite(minDepth) || !std::isfinite(maxDepth))
				return false;
			if (width <= 0.0f || height <= 0.0f)
				return false;
			// The clip space depth range is [0, 1]; a viewport that says otherwise
			// describes a depth range the rasterizer cannot honour.
			if (minDepth < 0.0f || maxDepth > 1.0f)
				return false;
			if (minDepth >= maxDepth)
				return false;
			return true;
		}
	};

	/**
	 * @brief The gate the post processing draw goes through.
	 * @details Pure CPU and free of any engine dependency, so the production code
	 *          and the regression probe can share one implementation instead of two
	 *          that drift apart.
	 *
	 *          The post processing entry point is not a place the engine calls once
	 *          per frame: it is called again for the second eye in VR, and the
	 *          loading and main menus run their own frame without a scene. Every one
	 *          of those has to end in "do not draw" rather than in a second set of
	 *          particles on the screen, which is what the gates below decide.
	 *
	 *          The VR case is a SAFETY net, not a support statement: this round
	 *          does not verify what the second eye's call site does with the
	 *          colour buffer, and the latch below keeps the second call from
	 *          drawing a second set of particles into it. Whether the particles
	 *          land correctly in VR is not established here.
	 *
	 *          The target the gate asks about is the render target the DRAW
	 *          binds - the main one - and not the target the engine handed the
	 *          post processing entry point. That argument is not consumed by
	 *          this draw, and the local kMAIN input contract does not require
	 *          the two to be equal, so comparing them is not a condition this
	 *          gate may impose: if they differ, it rejects the draw, and because
	 *          the rejection happens before the draw, it also prevents the first
	 *          pool rebuild.
	 */
	class PostProcessDrawGate
	{
	public:
		/** @brief Why the post processing draw did or did not happen. */
		enum class Decision
		{
			Draw,
			FeatureOff,
			MenuOpen,
			NoCamera,
			NoViewport,
			StaleViewport,
			InvalidViewport,
			AlreadyDrawn,
			NoTarget,
		};

		/** @brief What the caller knows about the frame it is about to draw in. */
		struct Inputs
		{
			/** @brief The frame counter the draw belongs to. */
			uint32_t frame = 0;
			/** @brief Whether the feature is enabled at all. */
			bool featureEnabled = true;
			/** @brief Whether the main or the loading menu is up. */
			bool menuOpen = false;
			/** @brief Whether a world camera exists this frame. */
			bool cameraPresent = true;
			/**
			 * @brief Whether the render target the draw binds is present and usable.
			 * @details This is the MAIN render target, which is where the particle
			 *          draw goes and what the local upscale reads afterwards. The
			 *          target the engine handed the post processing entry point is
			 *          not consumed by this draw, and the local kMAIN input contract
			 *          does not require the two to be equal, so that argument cannot
			 *          decide whether the draw is allowed to happen.
			 */
			bool targetReady = true;
		};

		/**
		 * @brief Records the viewport the scene was rasterised with.
		 * @param a_viewport The viewport, in the form SceneViewport describes.
		 * @param a_frame The frame the viewport belongs to.
		 */
		void CaptureViewport(SceneViewport const& a_viewport, uint32_t a_frame)
		{
			viewport = a_viewport;
			capturedFrame = a_frame;
			hasViewport = true;
		}

		/**
		 * @brief Decides whether this frame's draw may go ahead.
		 * @details Pure: it changes nothing, so the caller can ask as often as it
		 *          likes and only act on the answer.
		 */
		Decision Evaluate(Inputs const& a_inputs) const
		{
			if (!a_inputs.featureEnabled)
				return Decision::FeatureOff;
			if (a_inputs.menuOpen)
				return Decision::MenuOpen;
			if (!a_inputs.cameraPresent)
				return Decision::NoCamera;
			if (!hasViewport)
				return Decision::NoViewport;
			// The capture belongs to an earlier frame: the scene was not rendered
			// this frame, so there is nothing to draw onto.
			if (capturedFrame != a_inputs.frame)
				return Decision::StaleViewport;
			if (!viewport.IsUsable())
				return Decision::InvalidViewport;
			// The post processing entry point runs more than once per frame in
			// some configurations, and the particles must only be drawn once.
			if (hasDrawAttempt && attemptFrame == a_inputs.frame)
				return Decision::AlreadyDrawn;
			// The render target the draw binds is not there (or not usable), so
			// there is nowhere to put the particles: drawing would either do
			// nothing or write into a resource nobody looks at.
			if (!a_inputs.targetReady)
				return Decision::NoTarget;
			return Decision::Draw;
		}

		/**
		 * @brief Records that this frame's draw has been ATTEMPTED.
		 * @details Attempted, not succeeded: the latch exists so a second call
		 *          in the same frame cannot start a second set of particles, and
		 *          it has to be set before the draw begins, because the draw
		 *          itself simulates the particles and a half finished simulation
		 *          must not be repeated. Whether the draw then succeeded is not
		 *          what this records.
		 */
		void MarkDrawAttempted(uint32_t a_frame)
		{
			attemptFrame = a_frame;
			hasDrawAttempt = true;
		}

		/** @brief The captured viewport; only meaningful when HasViewport() is true. */
		SceneViewport const& Viewport() const { return viewport; }
		/** @brief The frame the captured viewport belongs to. */
		uint32_t CapturedFrame() const { return capturedFrame; }
		/** @brief Whether a viewport was ever captured. */
		bool HasViewport() const { return hasViewport; }
		/** @brief The frame the last draw attempt happened in. */
		uint32_t AttemptFrame() const { return attemptFrame; }
		/** @brief Whether a draw was ever attempted. */
		bool HasDrawAttempt() const { return hasDrawAttempt; }

		/** @brief The name of a decision, for the log and the settings panel. */
		static const char* DecisionName(Decision a_decision)
		{
			switch (a_decision) {
			case Decision::Draw:
				return "Draw";
			case Decision::FeatureOff:
				return "FeatureOff";
			case Decision::MenuOpen:
				return "MenuOpen";
			case Decision::NoCamera:
				return "NoCamera";
			case Decision::NoViewport:
				return "NoViewport";
			case Decision::StaleViewport:
				return "StaleViewport";
			case Decision::InvalidViewport:
				return "InvalidViewport";
			case Decision::AlreadyDrawn:
				return "AlreadyDrawn";
			case Decision::NoTarget:
				return "NoTarget";
			}
			return "Unknown";
		}

	private:
		SceneViewport viewport{};
		uint32_t capturedFrame = 0;
		uint32_t attemptFrame = 0;
		bool hasViewport = false;
		bool hasDrawAttempt = false;
	};
}
