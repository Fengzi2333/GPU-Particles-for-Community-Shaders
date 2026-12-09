#ifndef GPUPARTICLES_CROSS_INCLUDED
#define GPUPARTICLES_CROSS_INCLUDED
struct GPUParticles_CrossState
{
	float4 baseOrientation;
	float angleRadians;
	float angularVelocityRadians;
	uint valid;
	uint reserved;
};
struct GPUParticles_CrossEmitterData
{
	uint4 modeParams;
	uint4 stateParams;
	float4 axisScale;
	float4 layoutAngles;
	float4 baseOrientation;
	float4 rotationRanges;
	float4 velocityParams;
	uint4 identityParams;
};
float4 GPUParticles_CrossMultiply(float4 a, float4 b)
{
	return float4(a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz), a.w * b.w - dot(a.xyz, b.xyz));
}
float3 GPUParticles_CrossRotate(float4 q, float3 v)
{
	return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}
float GPUParticles_CrossPhase(float angle)
{
	float reduced = fmod(angle, 6.28318530718);
	return reduced > 3.14159265359  ? reduced - 6.28318530718 :
	       reduced < -3.14159265359 ? reduced + 6.28318530718 :
	                                  reduced;
}
float3 GPUParticles_CrossNormalize(float3 v)
{
	float m = max(abs(v.x), max(abs(v.y), abs(v.z)));
	return m > 0 && all(isfinite(v)) ? normalize(v / m) : float3(0, 0, 0);
}
float4 GPUParticles_CrossBasis(float3 x, float3 z)
{
	x = normalize(x - z * dot(x, z));
	float3 y = cross(z, x);
	float trace = x.x + y.y + z.z;
	float4 q;
	if (trace > 0) {
		float s = 2 * sqrt(trace + 1);
		q = float4((y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, s * .25);
	} else if (x.x > y.y && x.x > z.z) {
		float s = 2 * sqrt(1 + x.x - y.y - z.z);
		q = float4(s * .25, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s);
	} else if (y.y > z.z) {
		float s = 2 * sqrt(1 + y.y - x.x - z.z);
		q = float4((y.x + x.y) / s, s * .25, (z.y + y.z) / s, (z.x - x.z) / s);
	} else {
		float s = 2 * sqrt(1 + z.z - x.x - y.y);
		q = float4((z.x + x.z) / s, (z.y + y.z) / s, s * .25, (x.y - y.x) / s);
	}
	return normalize(q);
}
float4 GPUParticles_CrossVelocityOrientation(float3 velocity, float4 previous, float4 offset, float threshold,
	bool history)
{
	float m = max(abs(velocity.x), max(abs(velocity.y), abs(velocity.z)));
	if (!all(isfinite(velocity)) || m == 0 || m < threshold / length(velocity / max(m, 1e-30)))
		return offset;
	float3 z = GPUParticles_CrossNormalize(velocity);
	if (history) {
		float3 oldZ = GPUParticles_CrossRotate(previous, float3(0, 0, 1));
		float d = clamp(dot(oldZ, z), -1, 1);
		float4 arc;
		if (d < -.999999) {
			// Keep the antipodal roll deterministic, then retain the real target's small lateral component.
			float4 flip = float4(GPUParticles_CrossRotate(previous, float3(1, 0, 0)), 0);
			float4 correction = normalize(float4(cross(-oldZ, z), 1 + dot(-oldZ, z)));
			arc = normalize(GPUParticles_CrossMultiply(correction, flip));
		} else {
			arc = normalize(float4(cross(oldZ, z), 1 + d));
		}
		return normalize(GPUParticles_CrossMultiply(arc, previous));
	}
	float3 x = GPUParticles_CrossRotate(offset, float3(1, 0, 0));
	x -= z * dot(x, z);
	if (dot(x, x) < 1e-10) {
		float3 a = abs(z);
		x = a.x <= a.y && a.x <= a.z ? float3(1, 0, 0) : a.y <= a.z ? float3(0, 1, 0) : float3(0, 0, 1);
	}
	return GPUParticles_CrossBasis(x, z);
}
float3 GPUParticles_CrossOffset(float3 scale, float size, float theta, float phase, float2 corner)
{
	float3 p = float3(corner.x * scale.x * cos(theta), corner.x * scale.y * sin(theta), corner.y * scale.z) * size * .5;
	float s, c;
	sincos(phase, s, c);
	return float3(p.x * c - p.y * s, p.x * s + p.y * c, p.z);
}
bool GPUParticles_CrossStateIndex(GPUParticles_CrossEmitterData ce, uint slot, uint stateCount, out uint index)
{
	index = 0u;
	if (ce.modeParams.x == 0xFFFFFFFFu || ce.modeParams.z == 0u ||
		slot < ce.stateParams.z || slot - ce.stateParams.z >= ce.stateParams.y)
		return false;
	index = ce.stateParams.x + (slot - ce.stateParams.z);
	return index >= ce.stateParams.x && index < stateCount;
}
#ifdef __GPUPARTICLES_HLSLI__
GPUParticles_CrossState GPUParticles_CrossBirthState(GPUParticles_CrossEmitterData ce, float3 velocity, uint seed, float preSimulationTime)
{
	GPUParticles_CrossState state = (GPUParticles_CrossState)0;
	state.baseOrientation = ce.baseOrientation;
	if (ce.modeParams.x == 2u) {
		state.baseOrientation = GPUParticles_CrossVelocityOrientation(
			velocity, state.baseOrientation, state.baseOrientation, ce.velocityParams.x, false);
	}
	uint crossSeed = seed ^ 0xB5297A4Du;
	state.angleRadians = ce.layoutAngles.z + lerp(ce.rotationRanges.x, ce.rotationRanges.y, GPUParticles_Rand(crossSeed));
	state.angularVelocityRadians = lerp(ce.rotationRanges.z, ce.rotationRanges.w, GPUParticles_Rand(crossSeed));
	float safePreTime = isfinite(preSimulationTime) ? preSimulationTime : 0.0;
	state.angleRadians += state.angularVelocityRadians * safePreTime;
	state.valid = all(isfinite(state.baseOrientation)) && isfinite(state.angleRadians) && isfinite(state.angularVelocityRadians);
	if (state.valid != 0u) {
		state.angleRadians = GPUParticles_CrossPhase(state.angleRadians);
		state.valid = isfinite(state.angleRadians) && abs(state.angleRadians) <= 3.141593;
	}
	if (state.valid == 0u)
		state = (GPUParticles_CrossState)0;
	return state;
}
void GPUParticles_CrossSimulateState(inout GPUParticles_CrossState state, GPUParticles_CrossEmitterData ce, float3 velocity, float deltaTime)
{
	if (state.valid == 0u)
		return;
	if (ce.modeParams.y == 0u) {
		state.baseOrientation = ce.modeParams.x == 2u
			? GPUParticles_CrossVelocityOrientation(velocity, state.baseOrientation, ce.baseOrientation, ce.velocityParams.x, true)
			: ce.baseOrientation;
	}
	state.angleRadians += state.angularVelocityRadians * deltaTime;
	state.valid = all(isfinite(state.baseOrientation)) && isfinite(state.angleRadians);
	if (state.valid != 0u) {
		state.angleRadians = GPUParticles_CrossPhase(state.angleRadians);
		state.valid = isfinite(state.angleRadians) && abs(state.angleRadians) <= 3.141593;
	}
	if (state.valid == 0u)
		state = (GPUParticles_CrossState)0;
}
#endif
#ifdef GPUPARTICLES_CROSS_UPDATE
RWStructuredBuffer<GPUParticles_CrossState> GPUParticles_CrossStates : register(u3);
cbuffer CrossEmitterCB : register(b2)
{
	GPUParticles_CrossEmitterData GPUParticles_CrossEmitter;
};
bool GPUParticles_CrossIndex(uint slot, out uint index)
{
	uint count, stride;
	GPUParticles_CrossStates.GetDimensions(count, stride);
	return GPUParticles_CrossStateIndex(GPUParticles_CrossEmitter, slot, count, index);
}
#endif
#endif
