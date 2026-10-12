#include "Common/FrameBuffer.hlsli"
#include "GPUParticles/GPUParticles.hlsli"

// Culling pass for the GPUParticles feature. It sits between SimulateCS.hlsl and
// the instanced draw and turns the full slot range into a compact draw list.
//
// Two kinds of slot are dropped here:
//   1. slots that are not alive (never simulated, or expired). They used to reach
//      the vertex shader as degenerate quads, which still paid for a vertex shader
//      invocation and a primitive setup per slot;
//   2. slots whose billboard lies entirely outside the camera frustum.
//
// The surviving slot indices are appended to GPUParticles_VisibleList and the
// matching count is atomically published into the indirect draw arguments, so the
// draw needs neither a CPU readback nor any CPU side knowledge of how many
// particles survived.

// Full simulation output, every slot including the dead ones.
StructuredBuffer<ParticleData> particles : register(t0);

// Single-element counter. The culling pass increments it with InterlockedAdd and
// the C++ side copies it into the indirect argument block, because that block
// cannot carry a UAV (DRAWINDIRECT_ARGS forbids raw and structured views).
RWStructuredBuffer<uint> GPUParticles_Counter : register(u0);

// Compact list of surviving slot indices. RenderVS.hlsl indexes this with
// SV_InstanceID instead of indexing the particle buffer directly.
RWStructuredBuffer<uint> GPUParticles_VisibleList : register(u1);

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

// Mirrors GPUParticles.h:PerFrameData; the cull pass only needs the camera position.
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Padding0;
	float4 GPUParticles_CameraPosAdjust;
	// The projection probe's injected position (docs/particle-emission-pool.md section 17):
	// declared only to keep the block identical to PerFrameData, read only by RenderVS.hlsl.
	float4 GPUParticles_DebugParticlePos;
};

[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	uint slotIndex = dispatchThreadID.x;
	if (slotIndex >= emitter.maxParticles)
		return;

	ParticleData particle = particles[slotIndex];

	// maxLife == 0 marks a slot the simulation has never touched and
	// life >= maxLife an expired one; neither of them has anything to draw.
	if (particle.maxLife <= 0.0 || particle.life >= particle.maxLife)
		return;

	// Billboard half extent, resolved exactly the way RenderVS.hlsl resolves the
	// quad size, so a billboard that survives the frustum test below can never be
	// clipped by it.
	float t = saturate(particle.life / max(particle.maxLife, 1e-5));
	float radius = GPUParticles_SampleCurve4(emitter.sizeKeys, t).x * particle.size * 0.5;

	// Gribb-Hartmann extraction. The shared matrix is row major and the shader
	// multiplies it from the left (FrameBuffer::GetShadowDepth does the same), so
	// the six clip planes are sums and differences of its rows.
	float4x4 viewProj = FrameBuffer::CameraViewProj;
	float4 planes[6] = {
		viewProj[3] + viewProj[0],  // left
		viewProj[3] - viewProj[0],  // right
		viewProj[3] + viewProj[1],  // bottom
		viewProj[3] - viewProj[1],  // top
		viewProj[2],                // near
		viewProj[3] - viewProj[2]   // far
	};

	// Those row combinations are not unit length, so normalise them before the
	// radius is used as a world space distance. Feeding an unnormalised plane into
	// the comparison below would cull particles that are still on screen.
	[unroll] for (uint plane = 0; plane < 6; plane++)
		planes[plane] /= length(planes[plane].xyz);

	// A particle is kept when its centre is at most one radius outside every
	// plane, which is the conservative version of "the billboard intersects the
	// frustum". particle.position is absolute world space, so bring it into the
	// camera relative space CameraViewProj consumes before the plane tests. The
	// camera position comes from our own per frame block (register(b1)) for the
	// same reason RenderVS.hlsl uses it: the engine's register(b12) per frame
	// buffer is not reliable for the active camera's position.
	float4 position = float4(particle.position - GPUParticles_CameraPosAdjust.xyz, 1.0);
	[unroll] for (uint planeIndex = 0; planeIndex < 6; planeIndex++) {
		if (dot(planes[planeIndex], position) < -radius)
			return;
	}

	// Reserve one entry in the draw list and publish the length in the same atomic
	// step. The order the threads finish in does not matter: the list carries no
	// ordering requirement because additive blending is order independent.
	uint visibleIndex;
	InterlockedAdd(GPUParticles_Counter[0], 1u, visibleIndex);
	GPUParticles_VisibleList[visibleIndex] = slotIndex;
}
