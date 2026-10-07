#include "Common/FrameBuffer.hlsli"
#include "GPUParticles/GPUParticles.hlsli"

StructuredBuffer<ParticleData> particles : register(t0);

#ifdef GPUPARTICLES_VISIBLE_LIST
// Compacted survivor list built by CullCS.hlsl. When it is available
// SV_InstanceID is an index into this list rather than a slot in the particle
// buffer, which is what keeps dead and off screen slots out of the vertex
// shader. The C++ side compiles this same file without the define for the
// fallback path that draws the whole slot range.
StructuredBuffer<uint> GPUParticles_VisibleList : register(t1);
#endif

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

// Per frame constants, byte for byte the same block SimulateCS.hlsl / EmitCS.hlsl
// declare and GPUParticles.h:PerFrameData mirrors. GPUParticles_CameraPosAdjust is
// the active camera's absolute world space eye position, uploaded by the CPU from
// Util::GetEyePosition() (shadowState->posAdjust, the camera the engine is rendering
// with). It replaces FrameBuffer::CameraPosAdjust below so the offset cannot come
// from a stale source - neither a register(b12) value the engine did not refresh for
// the vertex stage nor the frameBufferCached snapshot, which can lag behind the last
// per frame upload (either one dragged particles along with the camera in third
// person and TFC, see docs/particle-emission-pool.md section 4.2).
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Padding0;
	float4 GPUParticles_CameraPosAdjust;
};

struct VSOutput
{
	float4 positionCS : SV_POSITION;
	float2 uv : TEXCOORD0;
	float4 color : COLOR0;
	// Soft particle inputs: the pixel shader compares the particle's own view
	// space depth against the scene depth read at the same screen position.
	float2 screenUV : TEXCOORD1;
	float viewDepth : TEXCOORD2;
	float3 positionWS : TEXCOORD3;
	float3 cameraWS : TEXCOORD4;
};

// Expands one camera facing quad per particle instance.
//
// There is no vertex buffer, no index buffer, no input layout and no geometry
// shader: the quad corners come from SV_VertexID (a four vertex triangle strip)
// and the particle itself from SV_InstanceID, which is either the particle slot
// itself or an entry of the compacted list CullCS.hlsl produced.
VSOutput main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
	uint slotIndex = instanceID;
#ifdef GPUPARTICLES_VISIBLE_LIST
	slotIndex = GPUParticles_VisibleList[instanceID];
#endif

	ParticleData particle = particles[slotIndex];

	float t = saturate(particle.life / max(particle.maxLife, 1e-5));
	float size = GPUParticles_SampleCurve4(emitter.sizeKeys, t).x * particle.size;
	float4 color = GPUParticles_SampleCurve4(emitter.colorKeys, t);
	color.rgb *= particle.color;

	// A slot that has never been simulated reports maxLife == 0; collapse it to a
	// degenerate quad rather than drawing a full size billboard at the origin.
	// CullCS.hlsl already drops dead slots, so this only matters on the fallback
	// path that draws the full slot range.
	if (particle.maxLife <= 0.0)
		size = 0.0;

	// Triangle strip corners, in order: (-1,-1), (1,-1), (-1,1), (1,1).
	float2 corner = float2(
		(vertexID & 1u) ? 1.0 : -1.0,
		(vertexID & 2u) ? 1.0 : -1.0);

	// Expanding in view space keeps the quad facing the camera. WorldToView uses
	// the shared CameraView matrix Community Shaders uploads into register(b12),
	// so no matrix of our own has to be passed in. particle.position is absolute
	// world space, so subtract the current camera position to land in the camera
	// relative space CameraView consumes. That position comes from our own per
	// frame block (register(b1), GPUParticles_CameraPosAdjust), uploaded from the
	// renderer's shadow state eye position, rather than FrameBuffer::CameraPosAdjust:
	// neither the engine's per frame buffer (register(b12), not guaranteed refreshed
	// for the vertex stage) nor the frameBufferCached snapshot (can lag behind the
	// last per frame upload) reliably holds the active camera's position, which was
	// what made the source follow the camera in third person and TFC.
	float3 viewPosition = FrameBuffer::WorldToView(particle.position - GPUParticles_CameraPosAdjust.xyz);
	viewPosition.xy += corner * size * 0.5;

	VSOutput output;
	output.positionCS = mul(FrameBuffer::CameraProj, float4(viewPosition, 1.0));
	output.uv = corner * 0.5 + 0.5;
	output.color = color;

	// View space looks down -Z, so the negated Z is the distance from the camera
	// in world units: the same quantity SharedData::GetScreenDepth returns, which
	// is what the soft particle fade subtracts. The screen UV is resolved here
	// rather than in the pixel shader so the per pixel cost is a texture read.
	output.screenUV = FrameBuffer::ViewToUV(viewPosition);
	output.viewDepth = -viewPosition.z;
	output.positionWS = particle.position;
	output.cameraWS = GPUParticles_CameraPosAdjust.xyz;
	return output;
}
