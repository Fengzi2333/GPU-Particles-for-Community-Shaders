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
// declare and GPUParticles.h:PerFrameData mirrors. GPUParticles_CameraPosAdjust is the
// absolute world space camera position this draw subtracts, uploaded by the CPU. It is
// normally Util::GetEyePosition() (shadowState->posAdjust, the camera the engine is
// rendering with), which is what replaces FrameBuffer::CameraPosAdjust below: neither a
// register(b12) value the engine did not refresh for the vertex stage nor the
// frameBufferCached snapshot can be trusted to hold the active camera, and either one
// dragged particles along with the camera in third person and TFC
// (docs/particle-emission-pool.md section 4.2). Which of the three actually arrives is
// selectable per frame from the panel's Camera Origin probe (section 17.11) - the CPU
// decides it, this block cannot tell the difference, and Off/eye is the shipping path.
//
// GPUParticles_Flags is that block's spare dword. bit 0 is the soft particle UV probe
// (RenderPS.hlsl reads it), bits 1-4 are the projection probe this file switches on;
// the two compute shaders declare the word but read neither.
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Flags;
	float4 GPUParticles_CameraPosAdjust;
	// Position the projection probe injects, uploaded by GPUParticles::Draw() after the
	// simulation ran. Zero while the probe is off, which is every shipping frame.
	float4 GPUParticles_DebugParticlePos;
};

// Which expression this draw projects with; see GPUParticles::DebugProjectionMode and
// docs/particle-emission-pool.md section 17. Mode 0 is the shipping path, so a frame whose
// flags say 0 is projected exactly as it was before the probe existed. The modes above 4
// each remove, repeat or replace exactly one term of that expression, which is what makes
// them answerable by looking at one frame: the rotation (5-7), the sprite extent (8-9) and
// the particle's own position (10).
static const uint GPUPARTICLES_PROJECTION_SHIFT = 1u;
static const uint GPUPARTICLES_PROJECTION_MASK = 0xFu;
static const uint GPUPARTICLES_PROJECTION_ABSOLUTE = 1u;
static const uint GPUPARTICLES_PROJECTION_CAMERA_RELATIVE = 2u;
static const uint GPUPARTICLES_PROJECTION_NO_SUBTRACT = 3u;
static const uint GPUPARTICLES_PROJECTION_CAMERA_MINUS_WORLD = 4u;
static const uint GPUPARTICLES_PROJECTION_NO_VIEW = 5u;
static const uint GPUPARTICLES_PROJECTION_VIEW_TWICE = 6u;
static const uint GPUPARTICLES_PROJECTION_INVERSE_VIEW_FIRST = 7u;
static const uint GPUPARTICLES_PROJECTION_NO_BILLBOARD = 8u;
static const uint GPUPARTICLES_PROJECTION_WORLD_BILLBOARD = 9u;
static const uint GPUPARTICLES_PROJECTION_EMITTER_CENTRE = 10u;

struct VSOutput
{
	float4 positionCS : SV_POSITION;
	float2 uv : TEXCOORD0;
	float4 color : COLOR0;
	// Soft particle input, used only by the panel's "viewToUV" probe: the pixel shader resolves
	// its own depth from its own position instead (see RenderPS.hlsl).
	float2 screenUV : TEXCOORD1;
	float3 positionWS : TEXCOORD2;
	float3 cameraWS : TEXCOORD3;
};

// Expands one camera facing quad per particle instance.
//
// There is no vertex buffer, no index buffer, no input layout and no geometry
// shader: the quad corners come from SV_VertexID (a four vertex triangle strip)
// and the particle itself from SV_InstanceID. The CPU draws each emitter with
// StartInstanceLocation 0, which per D3D semantics does NOT raise SV_InstanceID's
// start value, so SV_InstanceID is relative to that emitter. This shader lifts it
// into the pool by adding the emitter's slotBase; the emitter block is
// re-published before each draw, so slotBase always matches the emitter being
// rendered. With GPUPARTICLES_VISIBLE_LIST the lifted slot indexes the compacted
// list CullCS.hlsl produced instead of the raw particle buffer.
VSOutput main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
	uint slotIndex = emitter.slotBase + instanceID;
#ifdef GPUPARTICLES_VISIBLE_LIST
	slotIndex = GPUParticles_VisibleList[slotIndex];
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
	// so no matrix of our own has to be passed in, and it consumes a camera
	// relative position: particle.position is absolute world space, so the camera
	// position comes off first. That position is ours (register(b1),
	// GPUParticles_CameraPosAdjust, uploaded from the renderer's shadow state eye
	// position) rather than FrameBuffer::CameraPosAdjust: neither the engine's per
	// frame buffer (register(b12), not guaranteed refreshed for the vertex stage) nor
	// the frameBufferCached snapshot (can lag behind the last per frame upload)
	// reliably holds the active camera's position, which was what made the source
	// follow the camera in third person and TFC.
	//
	// The probes below are that same expression with the parts that could be wrong made
	// individually selectable from the panel (GPUParticles::DebugProjectionMode,
	// docs/particle-emission-pool.md section 17). The injected position arrives in the
	// per frame block, NOT in the particle buffer, so the simulation's own output stays
	// untouched and the panel's ParticlePos readout stays comparable. Mode 0 is the
	// shipping expression, and a frame with flags == 0 is bit for bit the old draw.
	float3 worldPosition = particle.position;
	const uint projectionProbe = (GPUParticles_Flags >> GPUPARTICLES_PROJECTION_SHIFT) & GPUPARTICLES_PROJECTION_MASK;
	if (projectionProbe == GPUPARTICLES_PROJECTION_ABSOLUTE) {
		worldPosition = GPUParticles_DebugParticlePos.xyz;
	} else if (projectionProbe == GPUPARTICLES_PROJECTION_EMITTER_CENTRE) {
		// Probe: every particle of this emitter draws at the emission point itself, the
		// re-published absolute world position EmitCS.hlsl spawns from and the panel shows
		// as "World source". The question becomes "does this known world point project to
		// where it is", which needs no assumption about the simulation at all.
		worldPosition = emitter.position;
	}

	// Probe 9 expands the quad along the world axes instead of the view axes. That has to
	// happen before the camera transform, so it is applied to the world position here and
	// the view space expansion below is skipped for that mode.
	if (projectionProbe == GPUPARTICLES_PROJECTION_WORLD_BILLBOARD)
		worldPosition += float3(corner * size * 0.5, 0.0);

	float3 cameraRelative = worldPosition - GPUParticles_CameraPosAdjust.xyz;
	if (projectionProbe == GPUPARTICLES_PROJECTION_CAMERA_RELATIVE) {
		// The injected vector is taken as already camera relative: the probe for "the
		// consumer subtracts nothing because CameraView carries the translation".
		cameraRelative = GPUParticles_DebugParticlePos.xyz;
	} else if (projectionProbe == GPUPARTICLES_PROJECTION_NO_SUBTRACT) {
		// Probe: no subtraction at all, i.e. the absolute position is projected as is.
		cameraRelative = worldPosition;
	} else if (projectionProbe == GPUPARTICLES_PROJECTION_CAMERA_MINUS_WORLD) {
		// Probe: the subtraction points the other way.
		cameraRelative = GPUParticles_CameraPosAdjust.xyz - worldPosition;
	}
	// Probe: the "a transform is missing" candidate, applied where it would be missing
	// (before the shipping WorldToView rather than after it) so the comparison is the same
	// expression with one step inserted.
	if (projectionProbe == GPUPARTICLES_PROJECTION_INVERSE_VIEW_FIRST)
		cameraRelative = FrameBuffer::ViewToWorld(cameraRelative);

	float3 viewPosition = FrameBuffer::WorldToView(cameraRelative);
	// Probes 5 and 6 make the rotation the term under test: dropped entirely, or applied a
	// second time. Neither is a correction - a matrix that carries a translation is not
	// undone by applying it twice - they are the two ways one rotation can be wrong.
	if (projectionProbe == GPUPARTICLES_PROJECTION_NO_VIEW) {
		viewPosition = cameraRelative;
	} else if (projectionProbe == GPUPARTICLES_PROJECTION_VIEW_TWICE) {
		viewPosition = FrameBuffer::WorldToView(viewPosition);
	}

	// The sprite extent. No billboard keeps the quad and shrinks it to a dot per particle
	// instead of collapsing it, because a zero sized triangle rasterises nothing at all -
	// and "nothing at all" would be indistinguishable from "the cloud is broken", which is
	// the state being investigated. World axis billboard's offset has already been applied
	// to the world position above.
	if (projectionProbe == GPUPARTICLES_PROJECTION_NO_BILLBOARD)
		viewPosition.xy += corner * 0.25;
	else if (projectionProbe != GPUPARTICLES_PROJECTION_WORLD_BILLBOARD)
		viewPosition.xy += corner * size * 0.5;

	VSOutput output;
	output.positionCS = mul(FrameBuffer::CameraProj, float4(viewPosition, 1.0));
	output.uv = corner * 0.5 + 0.5;
	output.color = color;

	// The screen UV is resolved here rather than in the pixel shader, so the per pixel cost is a
	// texture read. It is the alternative the panel's Soft Particle UV probe selects; the
	// particle's own depth is deliberately NOT shipped from here - see the note in RenderPS.hlsl,
	// which resolves it from its own position the way Lighting.hlsl resolves its terrain blending
	// depth. Deriving it here went wrong once: the negated view space Z assumed the wrong view
	// space handedness, the fade came out saturated on every pixel, and nothing about the sprite
	// said so (docs/particle-emission-pool.md section 17).
	output.screenUV = FrameBuffer::ViewToUV(viewPosition);
	output.positionWS = worldPosition;
	output.cameraWS = GPUParticles_CameraPosAdjust.xyz;
	return output;
}
