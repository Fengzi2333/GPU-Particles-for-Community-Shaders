// No FrameBuffer.hlsli here on purpose: this pass projects with the matrices uploaded into its
// own per frame block, so it reads no part of the engine's shared register(b12) block
// (docs/issues/camera-space-saga.md section 39.11).
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/SortCommon.hlsli"
#include "GPUParticles/InstancePose.hlsli"
StructuredBuffer<GPUParticles_InstancePose> GPUParticles_InstancePoses : register(t19);

#ifdef GPUPARTICLES_CROSS_BILLBOARD
#include "GPUParticles/CrossBillboard.hlsli"
StructuredBuffer<GPUParticles_CrossEmitterData> GPUParticles_CrossEmitters : register(t4);
StructuredBuffer<GPUParticles_CrossState> GPUParticles_CrossStates : register(t5);
cbuffer DrawGeometryCB : register(b2) { uint4 GPUParticles_DrawGeometry; };
#endif
StructuredBuffer<ParticleData> particles : register(t0);
#ifdef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
#include "GPUParticles/TransmittanceSurface.hlsli"
#else
#include "GPUParticles/ParticleSceneLightContract.hlsli"
namespace LightLimitFix {
#include "LightLimitFix/Common.hlsli"
}
StructuredBuffer<float4> GPUParticles_PointResults : register(t3);

#if defined(GPUPARTICLES_SORTED_LIST) || defined(GPUPARTICLES_VISIBLE_LIST)
StructuredBuffer<uint> GPUParticles_ParticleList : register(t1);
#elif defined(GPUPARTICLES_BATCHED_SLABS)
StructuredBuffer<uint2> GPUParticles_ActiveSlabs : register(t1);
#endif

// Always bindable at t2 across both additive and batched/sorted draws.
StructuredBuffer<EmitterRenderData> emitterRenderData : register(t2);

cbuffer ParticleProxyCB : register(b9)
{
	row_major float4x4 GPUParticles_VsProxyView;
	row_major float4x4 GPUParticles_VsProxyProjection;
	float4 GPUParticles_VsProxyCamera;
	float4 GPUParticles_VsProxyDepth;     // x=near, y=far, z=thirdPerson, w=enableLinearLighting
	float4 GPUParticles_VsProxyUvScale;   // xyz=active/alloc, w=lightGamma
	float4 GPUParticles_VsProxyHalfTexel; // xyz=0.5/alloc, w=pointLightMult
	uint4 GPUParticles_VsProxyInfo;       // x=clusteredCount, y=maxGpuClustered, z=ownerCapacity, w=proxyFlags
};
StructuredBuffer<LightLimitFix::Light> GPUParticles_VsLights : register(t16);
StructuredBuffer<GPUParticles_SceneLightOwner> GPUParticles_VsLightOwners : register(t17);
StructuredBuffer<uint> GPUParticles_VsLightTotalCount : register(t18);
#endif // !GPUPARTICLES_TRANSMITTANCE_SURFACE_VS

cbuffer EmitterCB : register(b0)
{
	EmitterData emitter;
};

// Triangle strip corners, in order: (-1,-1), (1,-1), (-1,1), (1,1).
float2 GPUParticles_QuadCorner(uint vertexID)
{
	return float2((vertexID & 1u) ? 1.0 : -1.0, (vertexID & 2u) ? 1.0 : -1.0);
}
float2 GPUParticles_QuadExtent(float2 corner, float size)
{
	return corner * size * 0.5;
}

#ifdef GPUPARTICLES_CROSS_BILLBOARD
float3 GPUParticles_CrossVertexOffset(GPUParticles_CrossEmitterData geometry, GPUParticles_CrossState state,
	uint plane, float size, float2 corner)
{
	float theta = geometry.layoutAngles.x + plane * (geometry.modeParams.w == 0u ? 3.14159265359 / geometry.modeParams.z : geometry.layoutAngles.y);
	return GPUParticles_CrossRotate(state.baseOrientation, GPUParticles_CrossOffset(geometry.axisScale.xyz, size, theta, state.angleRadians, corner));
}

float4 GPUParticles_CrossSurfaceNormal(GPUParticles_CrossEmitterData geometry, GPUParticles_CrossState state, uint plane)
{
	float theta = geometry.layoutAngles.x + plane * (geometry.modeParams.w == 0u ? 3.14159265359 / geometry.modeParams.z : geometry.layoutAngles.y);
	float3 nPre = float3(geometry.axisScale.y * sin(theta), -geometry.axisScale.x * cos(theta), 0.0f);
	float lenSq = dot(nPre, nPre);
	if (!all(isfinite(nPre)) || lenSq <= 1e-12f)
		return float4(0.0f, 0.0f, 0.0f, -1.0f);
	nPre *= rsqrt(lenSq);
	float s = 0.0f, c = 1.0f;
	sincos(state.angleRadians, s, c);
	float3 nPhased = float3(nPre.x * c - nPre.y * s, nPre.x * s + nPre.y * c, nPre.z);
	float3 nWorld = GPUParticles_CrossRotate(state.baseOrientation, nPhased);
	return all(isfinite(nWorld)) ? float4(nWorld, 1.0f) : float4(0.0f, 0.0f, 0.0f, -1.0f);
}
#endif

#ifndef GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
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
// (RenderPS.hlsl reads it), bits 1-4 are the projection probe this file switches on, and bit 5
// selects the engine's single pre-multiplied view-projection over the cameraView / cameraProj
// pair; the two compute shaders declare the word but read none of it.
#define GPUPARTICLES_FLAG_TERRAIN_VIEWPROJ (1u << 5)
static const uint GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE = 1u << 29;
cbuffer PerFrameCB : register(b1)
{
	float2 GPUParticles_DeltaTimeAndTime;
	uint GPUParticles_FrameIndex;
	uint GPUParticles_Flags;
	float4 GPUParticles_CameraPosAdjust;
	// Position the projection probe injects, uploaded by GPUParticles::Draw() after the
	// simulation ran. Zero while the probe is off, which is every shipping frame.
	float4 GPUParticles_DebugParticlePos;
	// The matrices this draw projects with, copied verbatim out of the engine's per frame buffer by
	// GPUParticles::Draw() at draw time - not from a snapshot, and nothing derived from them
	// (docs/issues/camera-space-saga.md section 39.11). GPUParticles.h:PerFrameData mirrors this
	// block and asserts these offsets, so a field inserted here without mirroring it fails to
	// compile there.
	row_major float4x4 GPUParticles_CameraView;    // world to view rotation; input is camera relative
	row_major float4x4 GPUParticles_CameraProj;    // view to clip, in the engine's convention
	// The engine's own pre-multiplied view-projection. When GPUPARTICLES_FLAG_TERRAIN_VIEWPROJ is
	// set in GPUParticles_Flags this one matrix replaces the two above, which is what the terrain
	// geometry draw uses; the diagnostic prints both so the two expressions can be compared.
	row_major float4x4 GPUParticles_CameraViewProj;
	// Inverse of GPUParticles_CameraView, consumed only by the "inverse view first" probe.
	row_major float4x4 GPUParticles_CameraViewInverse;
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
// Probe 11: swap the lateral rows/columns of the view matrix. The measured pixel and depth of a
// single fragment showed the z row is exact while the lateral direction is rotated by a frame
// dependent angle, which a row/column packing disagreement between the CPU writer and this shader
// produces exactly. Doing it here keeps the unswapped path available in the same frame.
static const uint GPUPARTICLES_PROJECTION_TRANSPOSE_LATERAL = 11u;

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
	// View space position, for the clip probe in RenderPS.hlsl only. It is the screenUV trick with the
	// rotation removed: the value the pixel shader writes into the probe is then exactly what THIS
	// shader computed, so the CPU comparison needs no inversion and no assumption about how the engine
	// linearises depth - which is where the earlier rounds kept going wrong.
	float3 viewPos : TEXCOORD4;
	// Which emitter this particle belongs to. The pixel shader needs it to look the
	// sprite's texture slice and the soft particle distances up: the grouped draw has
	// no per emitter constant buffer to read them from. An integer interpolator is
	// never interpolated, and all four vertices of a quad carry the same value.
	nointerpolation uint emitterIndex : TEXCOORD5;
	// The particle's own world position: the centre of the billboard, read out of the
	// per particle buffer. Every vertex of the quad carries the same value, so it
	// arrives at the pixel shader unchanged. The pixel shader needs it because the
	// shadow and the sky's visibility are taken at the particle's centre.
	float3 particleCenterWS : TEXCOORD6;
#ifdef GPUPARTICLES_RIBBON_RENDER
	float3 pointLighting : TEXCOORD7;
	nointerpolation uint ribbonTile : TEXCOORD8;
#else
	nointerpolation float3 pointLighting : TEXCOORD7;
#endif
	float4 surfaceNormalWS : TEXCOORD15;
	float3 motionVelocityWS : TEXCOORD14;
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
// rendered.
//
// With GPUPARTICLES_SORTED_LIST the depth sorted list of this emitter is indexed by
// SV_InstanceID instead, and with GPUPARTICLES_VISIBLE_LIST the compacted list that
// CullCS.hlsl built. Both hold global slots already (the sort writes the pool slot
// it read, CullCS.hlsl writes emitter.slotBase + localSlot), so the lift above must
// NOT be applied a second time - doing so made the culled draw read the wrong
// particles.
void GPUParticles_LoadEmitterLightParams(uint emitterIndex, out float litAmount, out float packedControl)
{
	litAmount = 0.0f;
	packedControl = 0.0f;
	uint erdCount = 0u, erdStride = 0u;
	emitterRenderData.GetDimensions(erdCount, erdStride);
	if (emitterIndex < erdCount) {
		EmitterRenderData erd = emitterRenderData[emitterIndex];
		litAmount = erd.lightParams.x;
		packedControl = erd.lightParams.z;
	}
}

float3 GPUParticles_EvaluateSegCVs(float3 worldPos, uint emitterIndex, uint particleSlot, uint receiverFlags, float packedControl, float litAmount)
{
	if (litAmount <= 0.0f ||
		(GPUParticles_Flags & GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE) != 0u ||
		(GPUParticles_VsProxyInfo.w & 8u) == 0u ||
		!all(isfinite(worldPos)) ||
		!GPUParticles_RouteSegCToVertex(packedControl))
		return 0.0f.xxx;

	GPUParticles_LightReceiverIdentity receiver = (GPUParticles_LightReceiverIdentity)0;
	receiver.emitterIndex = emitterIndex;
	receiver.particleSlot = particleSlot;
	receiver.policy = GPUParticles_DecodeReceiveLights(packedControl);
	receiver.flags = receiverFlags | 4u;
	receiver.receiveChannelMask = GPUParticles_DecodeReceiveChannelMask(packedControl);

	uint lightCount = 0u, lightStride = 0u, ownerCount = 0u, ownerStride = 0u;
	GPUParticles_VsLights.GetDimensions(lightCount, lightStride);
	GPUParticles_VsLightOwners.GetDimensions(ownerCount, ownerStride);
	uint gpuTotal = GPUParticles_EffectiveClusteredLights(GPUParticles_VsProxyInfo.x, GPUParticles_VsProxyInfo.y, GPUParticles_VsLightTotalCount);
	uint segCEnd = min(gpuTotal, lightCount);
	uint ownerCap = min(ownerCount, GPUParticles_VsProxyInfo.z);
	bool islLoaded = (GPUParticles_VsProxyInfo.w & 4u) != 0u;
	bool enableLL = GPUParticles_VsProxyDepth.w > 0.5f;
	float lightGamma = GPUParticles_VsProxyUvScale.w;
	float pointMult = GPUParticles_VsProxyHalfTexel.w;

	float3 accum = 0.0f.xxx;
	[loop] for (uint index = GPUParticles_VsProxyInfo.x; index < segCEnd; ++index) {
		if (index >= ownerCap) continue;
		if (!GPUParticles_AcceptSceneLight(index, receiver, ownerCap, GPUParticles_VsLightOwners)) continue;
		LightLimitFix::Light light = GPUParticles_VsLights[index];
		if ((light.lightFlags & LightLimitFix::LightFlags::Disabled) != 0u ||
			!isfinite(light.radius) || light.radius <= 0.0f ||
			!isfinite(light.fade) || light.fade <= 0.0f ||
			!all(isfinite(light.color)))
			continue;

		float3 toLight = GPUParticles_VsProxyCamera.xyz + light.positionWS.xyz - worldPos;
		float dist = length(toLight);
		if (!isfinite(dist) || dist >= light.radius) continue;

		float attenuation = 0.0f;
		if (islLoaded) {
			float isInvSq = float((light.lightFlags & LightLimitFix::LightFlags::InverseSquare) != 0u);
			float sizeBias = max(isfinite(light.sizeBias) ? light.sizeBias : 0.0f, 1e-4f);
			if (!isfinite(light.fadeZone) || light.fadeZone < 0.0f) continue;
			float invSq = (0.8f * 4900.0f) * rcp(dist * dist + sizeBias);
			float fadeT = saturate((light.radius - dist) * light.fadeZone);
			invSq *= fadeT * fadeT * (3.0f - 2.0f * fadeT);
			float intensityFactor = saturate(dist * rcp(light.radius));
			float reg = 1.0f - intensityFactor * intensityFactor;
			attenuation = lerp(reg, invSq, isInvSq);
		} else {
			attenuation = saturate(1.0f - (dist * dist) / (light.radius * light.radius));
		}

		bool isLinear = (light.lightFlags & LightLimitFix::LightFlags::Linear) != 0u;
		float3 lightCol = enableLL ?
			((isLinear ? light.color : (pow(abs(light.color), lightGamma) * pointMult)) * 0.318309886f) :
			light.color;
		float3 contrib = lightCol * attenuation * light.fade;
		if (all(isfinite(contrib)))
			accum += max(contrib, 0.0f.xxx);
	}
	return accum;
}

#ifdef GPUPARTICLES_RIBBON_RENDER
#include "GPUParticles/RibbonRender.hlsli"
#endif
VSOutput main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
	VSOutput output = (VSOutput)0;
#ifdef GPUPARTICLES_RIBBON_RENDER
	VSOutput ribbonEmpty=(VSOutput)0; ribbonEmpty.positionCS=float4(0,0,0,1);
	if(RibbonDraw.y==0) return ribbonEmpty;
	if(instanceID/RibbonDraw.y>=RibbonDraw.x) return ribbonEmpty;
	uint ribbonEntry=instanceID/RibbonDraw.y, ribbonPlane=instanceID%RibbonDraw.y;
#ifdef GPUPARTICLES_SORTED_LIST
	uint ribbonListCount,ribbonListStride;GPUParticles_ParticleList.GetDimensions(ribbonListCount,ribbonListStride);
	if(ribbonEntry>=ribbonListCount) return ribbonEmpty;
	uint ribbonReference=GPUParticles_ParticleList[ribbonEntry];
	if(ribbonReference==GPUPARTICLES_SORT_INVALID)return ribbonEmpty;
	if((ribbonReference&GPUPARTICLES_SORT_RIBBON_BIT)!=0)return RibbonRender(vertexID,ribbonReference&0x7FFFFFFFu,ribbonPlane);
	uint legacyCount,legacyStride;particles.GetDimensions(legacyCount,legacyStride);
	uint legacySlot=GPUParticles_IsCrossPrimitive(ribbonReference)?GPUParticles_UnpackCrossSlot(ribbonReference):ribbonReference;
	if(legacySlot>=legacyCount)return ribbonEmpty;
	ParticleData legacyParticle=particles[legacySlot];emitterRenderData.GetDimensions(legacyCount,legacyStride);
	if(legacyParticle.emitterIndex>=legacyCount || !all(isfinite(legacyParticle.position)))return ribbonEmpty;
	if(ribbonPlane!=0)return ribbonEmpty;
	instanceID=ribbonEntry;
#else
	uint ribbonConfigCount,ribbonConfigStride;RibbonEmitters.GetDimensions(ribbonConfigCount,ribbonConfigStride);
	uint ribbonDense=RibbonPublication.w>>2;
	if(ribbonDense>=ribbonConfigCount)return ribbonEmpty;
	return RibbonRender(vertexID,RibbonEmitters[ribbonDense].render.y+ribbonEntry,ribbonPlane);
#endif
#endif
#ifdef GPUPARTICLES_CROSS_BILLBOARD
	VSOutput empty = (VSOutput)0;
	empty.positionCS = float4(0,0,0,1);
	if (GPUParticles_DrawGeometry.x == 0u) return empty;
	uint plane = 0u;
#if defined(GPUPARTICLES_SORTED_LIST) && !defined(GPUPARTICLES_RIBBON_RENDER)
	if (GPUParticles_DrawGeometry.x > 1u) {
		plane = instanceID % GPUParticles_DrawGeometry.x;
		instanceID /= GPUParticles_DrawGeometry.x;
	}
#elif !defined(GPUPARTICLES_SORTED_LIST)
	plane = instanceID % GPUParticles_DrawGeometry.x;
	instanceID /= GPUParticles_DrawGeometry.x;
#endif
	if (instanceID >= GPUParticles_DrawGeometry.y) return empty;
#endif
#if defined(GPUPARTICLES_SORTED_LIST) || defined(GPUPARTICLES_VISIBLE_LIST)
#ifdef GPUPARTICLES_CROSS_BILLBOARD
	uint listCount, listStride;
	GPUParticles_ParticleList.GetDimensions(listCount, listStride);
	if (instanceID >= listCount) return empty;
#endif
	uint slotIndex = GPUParticles_ParticleList[instanceID];
	if (slotIndex == GPUPARTICLES_SORT_INVALID) {
#ifdef GPUPARTICLES_CROSS_BILLBOARD
		return empty;
#else
		output.positionCS = float4(0, 0, 0, 1);
		return output;
#endif
	} else {
#ifdef GPUPARTICLES_CROSS_BILLBOARD
	if (GPUParticles_IsCrossPrimitive(slotIndex)) {
		plane = GPUParticles_UnpackCrossPlane(slotIndex);
		slotIndex = GPUParticles_UnpackCrossSlot(slotIndex);
	}
#endif
#elif defined(GPUPARTICLES_BATCHED_SLABS)
	uint2 slabEntry = GPUParticles_ActiveSlabs[instanceID >> 6u];
	uint slotIndex = slabEntry.x + (instanceID & 63u);
#else
	uint slotIndex = emitter.slotBase + instanceID;
#endif

#ifdef GPUPARTICLES_CROSS_BILLBOARD
	uint particleCount, particleStride;
	particles.GetDimensions(particleCount, particleStride);
	if (slotIndex >= particleCount) return empty;
#endif
	ParticleData particle = particles[slotIndex];

	float t = saturate(particle.life / max(particle.maxLife, 1e-5));
#if defined(GPUPARTICLES_SORTED_LIST) || defined(GPUPARTICLES_BATCHED_SLABS)
	// The grouped draw has no per emitter constant buffer: the emitter's curves and
	// its origin come out of the render data, indexed by the particle's emitter.
	EmitterRenderData renderData = emitterRenderData[particle.emitterIndex];
	float size = GPUParticles_SampleCurve4(renderData.sizeKeys, t).x * particle.size;
	float4 color = GPUParticles_SampleCurve4(renderData.colorKeys, t);
	color.rgb *= particle.color;
	const float3 emitterPosition = renderData.position.xyz;
	const uint particleEmitterIndex = particle.emitterIndex;
#else
	float size = GPUParticles_SampleCurve4(emitter.sizeKeys, t).x * particle.size;
	float4 color = GPUParticles_SampleCurve4(emitter.colorKeys, t);
	color.rgb *= particle.color;
	const float3 emitterPosition = emitter.position;
	const uint particleEmitterIndex = emitter.emitterIndex;
#endif

#ifdef GPUPARTICLES_CROSS_BILLBOARD
	if (particle.maxLife <= 0 || !all(isfinite(particle.position))) return empty;
	uint emitterCount, emitterStride;
	GPUParticles_CrossEmitters.GetDimensions(emitterCount, emitterStride);
	if (particle.emitterIndex < emitterCount) {
		GPUParticles_CrossEmitterData geometry = GPUParticles_CrossEmitters[particle.emitterIndex];
		if (geometry.modeParams.x != 0xFFFFFFFFu) {
			if (particle.life >= particle.maxLife) return empty;
			if (plane >= geometry.modeParams.z || geometry.stateParams.w != GPUParticles_DrawGeometry.z || geometry.identityParams.x != particle.emitterIndex) return empty;
			if (slotIndex < geometry.stateParams.z || slotIndex - geometry.stateParams.z >= geometry.stateParams.y) return empty;
			uint auxiliaryIndex = geometry.stateParams.x + (slotIndex - geometry.stateParams.z);
			if (auxiliaryIndex < geometry.stateParams.x) return empty;
			uint stateCount, stateStride;
			GPUParticles_CrossStates.GetDimensions(stateCount, stateStride);
			if (auxiliaryIndex >= stateCount) return empty;
			GPUParticles_CrossState state = GPUParticles_CrossStates[auxiliaryIndex];
			if (state.valid == 0u) return empty;
			float2 crossCorner = GPUParticles_QuadCorner(vertexID);
			float3 offset = GPUParticles_CrossVertexOffset(geometry, state, plane, size, crossCorner);
			float4 crossNormalWS = GPUParticles_CrossSurfaceNormal(geometry, state, plane);
			GPUParticles_InstancePose crossPose;
			float3 crossCenterWS = particle.position;
			float3 crossMotionVelWS = particle.velocity;
			if (GPUParticles_LoadLocalPose(particle.emitterIndex, GPUParticles_InstancePoses, crossPose)) {
				crossCenterWS = GPUParticles_TransformPointToWorld(particle.position, crossPose);
				offset = GPUParticles_TransformVectorToWorld(offset, crossPose);
				if (crossNormalWS.w > 0.5f)
					crossNormalWS.xyz = GPUParticles_TransformVectorToWorld(crossNormalWS.xyz, crossPose);
				crossMotionVelWS = GPUParticles_LocalMotionVelocityWS(particle.position, particle.velocity, crossPose, GPUParticles_DeltaTimeAndTime.x);
			} else {
				crossMotionVelWS += GPUParticles_WorldFollowMotionVelocityWS(particle.life, particle.maxLife, particle.emitterIndex, GPUParticles_InstancePoses);
			}
			float3 absolute = crossCenterWS + offset;
			float3 relative = absolute - GPUParticles_CameraPosAdjust.xyz;
			float3 view = mul(GPUParticles_CameraView, float4(relative,1)).xyz;
			VSOutput crossOutput = (VSOutput)0;
			// Cross deliberately bypasses the legacy projection/terrain probes: normal camera pair only.
			crossOutput.positionCS = mul(GPUParticles_CameraProj,float4(view,1));
			if (!all(isfinite(crossOutput.positionCS)) || !all(isfinite(absolute))) return empty;
			crossOutput.uv = crossCorner*.5+.5;
			crossOutput.color = color;
			crossOutput.screenUV = crossOutput.positionCS.w != 0 ? crossOutput.positionCS.xy/crossOutput.positionCS.w*float2(.5,-.5)+.5 : float2(0,0);
			crossOutput.positionWS = absolute;
			crossOutput.cameraWS = GPUParticles_CameraPosAdjust.xyz;
			crossOutput.viewPos = view;
			crossOutput.emitterIndex = particleEmitterIndex;
			crossOutput.particleCenterWS = crossCenterWS;
			crossOutput.motionVelocityWS = crossMotionVelWS;
			crossOutput.surfaceNormalWS = crossNormalWS;
			uint crossPointCount, crossPointStride;
			GPUParticles_PointResults.GetDimensions(crossPointCount, crossPointStride);
			float crossLit = 0.0f, crossLightCtrl = 0.0f;
			GPUParticles_LoadEmitterLightParams(particleEmitterIndex, crossLit, crossLightCtrl);
			const bool isolateProxyDirect = ((GPUParticles_VsProxyInfo.w >> 8u) & 7u) == 1u;
			crossOutput.pointLighting = (!isolateProxyDirect && slotIndex < crossPointCount ? GPUParticles_PointResults[slotIndex].rgb : 0.0f.xxx) +
				GPUParticles_EvaluateSegCVs(crossCenterWS, particleEmitterIndex, slotIndex, 3u, crossLightCtrl, crossLit);
			return crossOutput;
		}
	}
	if (plane != 0u) return empty;
#endif
	// A slot that has never been simulated reports maxLife == 0; collapse it to a
	// degenerate quad rather than drawing a full size billboard at the origin.
	// CullCS.hlsl already drops dead slots, so this only matters on the fallback
	// path that draws the full slot range.
	if (particle.maxLife <= 0.0)
		size = 0.0;

	float2 corner = GPUParticles_QuadCorner(vertexID);

	// Expanding in view space keeps the quad facing the camera. The view and projection matrices
	// arrive in our own per frame block (register(b1)) rather than being read out of the shared
	// FrameBuffer block (register(b12)): the terrain depth pass is bound a different layout at
	// that register, so a draw whose matrices come from there can end up rotated relative to the
	// terrain (docs/issues/camera-space-saga.md sections 39.4 / 39.9). Both consume a camera
	// relative position: particle.position is absolute world space, so the camera position comes
	// off first. That position is ours too (GPUParticles_CameraPosAdjust, uploaded from the
	// renderer's shadow state eye position) rather than FrameBuffer::CameraPosAdjust, because
	// neither the engine's per frame buffer nor the frameBufferCached snapshot reliably holds the
	// active camera's position when this pass runs.
	//
	// The probes below are that same expression with the parts that could be wrong made
	// individually selectable from the panel (GPUParticles::DebugProjectionMode,
	// docs/particle-emission-pool.md section 17). The injected position arrives in the
	// per frame block, NOT in the particle buffer, so the simulation's own output stays
	// untouched and the panel's ParticlePos readout stays comparable. Mode 0 is the
	// shipping expression, and a frame with flags == 0 is bit for bit the old draw.
	GPUParticles_InstancePose bbPose;
	float3 particleCenterWS = particle.position;
	float3 bbMotionVelWS = particle.velocity;
	if (GPUParticles_LoadLocalPose(particleEmitterIndex, GPUParticles_InstancePoses, bbPose)) {
		particleCenterWS = GPUParticles_TransformPointToWorld(particle.position, bbPose);
		bbMotionVelWS = GPUParticles_LocalMotionVelocityWS(particle.position, particle.velocity, bbPose, GPUParticles_DeltaTimeAndTime.x);
	} else {
		bbMotionVelWS += GPUParticles_WorldFollowMotionVelocityWS(particle.life, particle.maxLife, particleEmitterIndex, GPUParticles_InstancePoses);
	}
	float3 worldPosition = particleCenterWS;
	const uint projectionProbe = (GPUParticles_Flags >> GPUPARTICLES_PROJECTION_SHIFT) & GPUPARTICLES_PROJECTION_MASK;
	if (projectionProbe == GPUPARTICLES_PROJECTION_ABSOLUTE) {
		worldPosition = GPUParticles_DebugParticlePos.xyz;
	} else if (projectionProbe == GPUPARTICLES_PROJECTION_EMITTER_CENTRE) {
		// Probe: every particle of this emitter draws at the emission point itself, the
		// re-published absolute world position EmitCS.hlsl spawns from and the panel shows
		// as "World source". The question becomes "does this known world point project to
		// where it is", which needs no assumption about the simulation at all.
		worldPosition = emitterPosition;
	}

	// Probe 9 expands the quad along the world axes instead of the view axes. That has to
	// happen before the camera transform, so it is applied to the world position here and
	// the view space expansion below is skipped for that mode.
	if (projectionProbe == GPUPARTICLES_PROJECTION_WORLD_BILLBOARD)
		worldPosition += float3(GPUParticles_QuadExtent(corner, size), 0.0);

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
		cameraRelative = mul(GPUParticles_CameraViewInverse, float4(cameraRelative, 1.0)).xyz;

	float3 viewPosition = mul(GPUParticles_CameraView, float4(cameraRelative, 1.0)).xyz;
	// Probes 5 and 6 make the rotation the term under test: dropped entirely, or applied a
	// second time. Neither is a correction - a matrix that carries a translation is not
	// undone by applying it twice - they are the two ways one rotation can be wrong.
	if (projectionProbe == GPUPARTICLES_PROJECTION_NO_VIEW) {
		viewPosition = cameraRelative;
	} else if (projectionProbe == GPUPARTICLES_PROJECTION_VIEW_TWICE) {
		viewPosition = mul(GPUParticles_CameraView, float4(viewPosition, 1.0)).xyz;
	} else if (projectionProbe == GPUPARTICLES_PROJECTION_TRANSPOSE_LATERAL) {
		// Probe: transpose only the 2x2 block that spans rows 0/1 and columns 0/1, leaving row 2 and
		// column 2 (the part the measured depth has already proved correct) untouched. This is the
		// one permutation that turns "depth right, lateral direction rolled" into "either right or
		// rolled the other way", so it settles the row/column question in a single reading.
		const float3 cr = cameraRelative;
		const float m00 = GPUParticles_CameraView._11;
		const float m01 = GPUParticles_CameraView._12;
		const float m10 = GPUParticles_CameraView._21;
		const float m11 = GPUParticles_CameraView._22;
		const float m02 = GPUParticles_CameraView._13;
		const float m12 = GPUParticles_CameraView._23;
		const float m20 = GPUParticles_CameraView._31;
		const float m21 = GPUParticles_CameraView._32;
		const float3 v = mul(GPUParticles_CameraView, float4(cr, 1.0)).xyz;

		// v.x = m00.x + m01.y + m02.z ; the transposed entry replaces m01 with m10, and m02 with m20.
		const float xTransposed = m00 * cr.x + m10 * cr.y + m20 * cr.z;
		// v.y = m10.x + m11.y + m12.z ; the transposed entry replaces m10 with m01, and m12 with m21.
		const float yTransposed = m01 * cr.x + m11 * cr.y + m21 * cr.z;
		viewPosition = float3(xTransposed, yTransposed, v.z);
	}

	// Centre clip position, before the billboard expansion: every vertex of the quad carries the
	// same value, so the pixel shader can publish the quad's exact centre with no ambiguity about
	// which corner a fragment belongs to. screenUV carries it to the pixel shader below.
	const float4 centreClip = mul((GPUParticles_Flags & GPUPARTICLES_FLAG_TERRAIN_VIEWPROJ) != 0u
	                                  ? GPUParticles_CameraViewProj
	                                  : GPUParticles_CameraProj,
		float4((GPUParticles_Flags & GPUPARTICLES_FLAG_TERRAIN_VIEWPROJ) != 0u
		           ? worldPosition - GPUParticles_CameraPosAdjust.xyz
		           : viewPosition,
			1.0));

	// The sprite extent. No billboard keeps the quad and shrinks it to a dot per particle
	// instead of collapsing it, because a zero sized triangle rasterises nothing at all -
	// and "nothing at all" would be indistinguishable from "the cloud is broken", which is
	// the state being investigated. World axis billboard's offset has already been applied
	// to the world position above.
	//
	// The offset is kept: the quad is expanded in VIEW space, so the world space offset
	// of a corner - and with it the pixel's own world position - is this offset turned
	// back into world space.
	float2 viewOffset = float2(0.0f, 0.0f);
	if (projectionProbe == GPUPARTICLES_PROJECTION_NO_BILLBOARD)
		viewOffset = corner * 0.25;
	else if (projectionProbe != GPUPARTICLES_PROJECTION_WORLD_BILLBOARD)
		viewOffset = GPUParticles_QuadExtent(corner, size);
	viewPosition.xy += viewOffset;

	// Two ways to reach clip space from here, and the panel's Matrix Source probe picks between
	// them (docs/issues/camera-space-saga.md section 39.11). The default multiplies the view and
	// projection matrices separately, which is what every shader in the tree does. The terrain
	// variant uses the engine's own pre-multiplied view-projection instead - the matrix the terrain
	// geometry draw projects through - and needs no view space position at all, so the view space
	// probes above do not apply to it.
	const bool terrainViewProj = (GPUParticles_Flags & GPUPARTICLES_FLAG_TERRAIN_VIEWPROJ) != 0u;
	if (terrainViewProj) {
		output.positionCS = mul(GPUParticles_CameraViewProj, float4(worldPosition - GPUParticles_CameraPosAdjust.xyz, 1.0));
	} else {
		output.positionCS = mul(GPUParticles_CameraProj, float4(viewPosition, 1.0));
	}
	output.uv = corner * 0.5 + 0.5;
	output.color = color;
	// The pixel shader looks the emitter's sprite and its soft particle distances up
	// by this index, so it has to travel with the particle.
	output.emitterIndex = particleEmitterIndex;

	// The screen UV is resolved here rather than in the pixel shader, so the per pixel cost is a
	// texture read. It is the alternative the panel's Soft Particle UV probe selects; the
	// particle's own depth is deliberately NOT shipped from here - see the note in RenderPS.hlsl,
	// which resolves it from its own position the way Lighting.hlsl resolves its terrain blending
	// depth. Deriving it here went wrong once: the negated view space Z assumed the wrong view
	// space handedness, the fade came out saturated on every pixel, and nothing about the sprite
	// said so (docs/particle-emission-pool.md section 17).
	output.screenUV = (centreClip.xy / centreClip.w) * float2(0.5, -0.5) + 0.5;  // quad CENTRE, not a corner
	// The pixel's own world position: the particle's centre plus the corner's offset in
	// world space. The quad is expanded in view space, because it has to face the
	// camera, so the world space offset is the view space offset turned back with the
	// inverse of the view rotation - the same matrix the deferred composite uses to
	// turn a view space normal into a world space one
	// (package/Shaders/DeferredCompositeCS.hlsl).
	//
	// The pixel shader needs a per pixel position for the FOG, which is evaluated
	// along the path from the camera to the pixel. The lighting does not use it: it
	// is gathered at the particle's centre, so it does not change with the camera.
	// The terrain variant draws the quad with the engine's own matrix and does not
	// expand it at all, so there is no offset to carry over.
	const float3 worldOffset = terrainViewProj
		? float3(0.0f, 0.0f, 0.0f)
		: mul(GPUParticles_CameraViewInverse, float4(viewOffset, 0.0, 0.0)).xyz;
	output.positionWS = worldPosition + worldOffset;
	// The particle's own position, the centre of the billboard: the point the shadow
	// and the sky's visibility are taken at. It is absolute world space, like every
	// other position the particle path carries (docs/particle-emission-pool.md).
	output.particleCenterWS = particleCenterWS;
	output.motionVelocityWS = bbMotionVelWS;
	// t3 carries T5 bounce centers when enabled; VS exception path evaluates Seg C directly.
	uint pointCount, pointStride;
	GPUParticles_PointResults.GetDimensions(pointCount, pointStride);
	float bbLit = 0.0f, bbLightCtrl = 0.0f;
	GPUParticles_LoadEmitterLightParams(particleEmitterIndex, bbLit, bbLightCtrl);
	const bool isolateProxyDirect = ((GPUParticles_VsProxyInfo.w >> 8u) & 7u) == 1u;
	output.pointLighting = (!isolateProxyDirect && slotIndex < pointCount ? GPUParticles_PointResults[slotIndex].rgb : 0.0f.xxx) +
		GPUParticles_EvaluateSegCVs(particleCenterWS, particleEmitterIndex, slotIndex, 3u, bbLightCtrl, bbLit);
	output.cameraWS = GPUParticles_CameraPosAdjust.xyz;
	// The clip probe payload: exactly the view space position this shader computed, unprojected and
	// uninterpolated in meaning (it is a per vertex value, so the pixel shader receives the
	// perspective corrected interpolation of the four quad corners, i.e. the sprite's own position).
	output.viewPos = viewPosition;
#ifdef GPUPARTICLES_RIBBON_RENDER
	output.ribbonTile = 0u; // Legacy entries in a mixed list retain the s1 clamp material path.
#endif
	return output;
#if defined(GPUPARTICLES_SORTED_LIST) || defined(GPUPARTICLES_VISIBLE_LIST)
	}
#endif
}
#endif // !GPUPARTICLES_TRANSMITTANCE_SURFACE_VS
