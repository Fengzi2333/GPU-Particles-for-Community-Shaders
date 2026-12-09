#ifndef GPUPARTICLES_MESH_STATE_INCLUDED
#define GPUPARTICLES_MESH_STATE_INCLUDED

#include "GPUParticles/CrossBillboard.hlsli"

// Mirrors GPUParticlesMesh::{State,EmitterGpu}; the main particle remains 64 bytes.
struct MeshState
{
    float4 baseOrientation;
    float4 rotation;
    float3 angularVelocity;
    uint valid;
};
struct MeshEmitterGpu
{
    uint4 mode;
    uint4 states;
    float4 axisScale;
    float4 orientationOffset;
    float4 frameOrientation;
    float4 initialAngles;
    float4 randomAnglesMin;
    float4 randomAnglesMax;
    float4 angularVelocityMin;
    float4 angularVelocityMax;
    float4 velocity;
    uint4 publication;
    uint4 instanceIdentity; // x = instanceGeneration (low 10 bits mixed into birthToken), yzw = 0
};

bool MeshUnitQuaternion(float4 value, out float4 result)
{
    result = float4(0, 0, 0, 1);
    float maximum = max(max(abs(value.x), abs(value.y)), max(abs(value.z), abs(value.w)));
    if (!(maximum > 1e-20) || !all(isfinite(value))) return false;
    float4 scaled = value / maximum;
    float squaredLength = dot(scaled, scaled);
    if (!(squaredLength > 0) || !isfinite(squaredLength)) return false;
    result = scaled * rsqrt(squaredLength);
    return all(isfinite(result));
}

float4 MeshEulerQuaternion(float3 angles)
{
    angles = float3(GPUParticles_CrossPhase(angles.x), GPUParticles_CrossPhase(angles.y), GPUParticles_CrossPhase(angles.z));
    float3 sine, cosine;
    sincos(angles * .5, sine, cosine);
    float4 x = float4(sine.x, 0, 0, cosine.x);
    float4 y = float4(0, sine.y, 0, cosine.y);
    float4 z = float4(0, 0, sine.z, cosine.z);
    return GPUParticles_CrossMultiply(z, GPUParticles_CrossMultiply(y, x));
}

bool MeshAdvanceRotation(inout MeshState state, float deltaTime, uint rotationSpace)
{
    if (!isfinite(deltaTime) || !all(isfinite(state.angularVelocity)) || rotationSpace > 1) return false;
    float maximum = max(abs(state.angularVelocity.x), max(abs(state.angularVelocity.y), abs(state.angularVelocity.z)));
    if (maximum == 0) return MeshUnitQuaternion(state.rotation, state.rotation);
    float3 scaled = state.angularVelocity / maximum;
    float scaledLength = length(scaled);
    float angle = maximum * scaledLength * deltaTime;
    if (!isfinite(angle) || !(scaledLength > 0)) return false;
    angle = GPUParticles_CrossPhase(angle);
    float sine, cosine;
    sincos(.5 * angle, sine, cosine);
    float4 step = float4(scaled / scaledLength * sine, cosine);
    float4 rotated = rotationSpace == 0 ? GPUParticles_CrossMultiply(state.rotation, step) : GPUParticles_CrossMultiply(step, state.rotation);
    return MeshUnitQuaternion(rotated, state.rotation);
}

bool MeshStateIndex(uint mainSlot, uint stateCount, MeshEmitterGpu config, out uint index)
{
    index = 0;
    if (config.mode.w != 1 || config.mode.x > 2 || config.mode.y > 1 || config.mode.z > 1 ||
        mainSlot < config.states.z || mainSlot - config.states.z >= config.states.y) return false;
    uint local = mainSlot - config.states.z;
    if (config.states.x > stateCount || local >= stateCount - config.states.x) return false;
    index = config.states.x + local;
    return true;
}

// CPU admission also pairs the complete main generation with the complete Mesh resource
// generation. The update token is additional coherence data, never a standalone identity.
bool MeshPublicationValid(MeshEmitterGpu config, uint4 expectedPublication)
{
    return config.mode.w == 1 && any(expectedPublication.xy != 0) && all(config.publication == expectedPublication);
}

uint MeshBirthToken(MeshEmitterGpu config, uint simulationFrame)
{
    return ((config.instanceIdentity.x & 0x3FFu) << 22u) | ((simulationFrame & 0x1FFFFFu) << 1u) | 1u;
}

// Uses a derived local RNG state; it never advances the emission RNG stream.
MeshState MeshBirthState(MeshEmitterGpu config, float3 velocity, uint seed, float preSimulationTime, uint4 expectedPublication)
{
    MeshState state = (MeshState)0;
    if (!MeshPublicationValid(config, expectedPublication)) return state;
    state.baseOrientation = config.frameOrientation;
    if (config.mode.x == 2)
        state.baseOrientation = GPUParticles_CrossVelocityOrientation(velocity, config.orientationOffset, config.orientationOffset, config.velocity.x, false);
    uint rotationSeed = seed ^ 0x68E31DA4u;
    float3 randomAngles;
    randomAngles.x = lerp(config.randomAnglesMin.x, config.randomAnglesMax.x, GPUParticles_Rand(rotationSeed));
    randomAngles.y = lerp(config.randomAnglesMin.y, config.randomAnglesMax.y, GPUParticles_Rand(rotationSeed));
    randomAngles.z = lerp(config.randomAnglesMin.z, config.randomAnglesMax.z, GPUParticles_Rand(rotationSeed));
    state.angularVelocity.x = lerp(config.angularVelocityMin.x, config.angularVelocityMax.x, GPUParticles_Rand(rotationSeed));
    state.angularVelocity.y = lerp(config.angularVelocityMin.y, config.angularVelocityMax.y, GPUParticles_Rand(rotationSeed));
    state.angularVelocity.z = lerp(config.angularVelocityMin.z, config.angularVelocityMax.z, GPUParticles_Rand(rotationSeed));
    state.rotation = MeshEulerQuaternion(config.initialAngles.xyz + randomAngles);
    uint valid = MeshUnitQuaternion(state.baseOrientation, state.baseOrientation) &&
        MeshUnitQuaternion(state.rotation, state.rotation) && MeshAdvanceRotation(state, preSimulationTime, config.mode.z);
    state.valid = valid != 0u ? MeshBirthToken(config, expectedPublication.z) : 0u;
    if (state.valid == 0u) state = (MeshState)0;
    return state;
}

// Called only by the unique, advancing simulation update. Frozen draws never call it.
void MeshSimulateState(inout MeshState state, MeshEmitterGpu config, float3 velocity, float deltaTime, bool alive, uint4 expectedPublication)
{
    uint token = state.valid;
    if (!alive || (token & 1u) == 0u || !MeshPublicationValid(config, expectedPublication) || !isfinite(deltaTime) || deltaTime < 0) { state = (MeshState)0; return; }
    if (config.mode.y == 0 && deltaTime > 0) {
        state.baseOrientation = config.mode.x == 2 ?
            GPUParticles_CrossVelocityOrientation(velocity, state.baseOrientation, config.orientationOffset, config.velocity.x, true) : config.frameOrientation;
    }
    uint valid = MeshUnitQuaternion(state.baseOrientation, state.baseOrientation) &&
        MeshAdvanceRotation(state, deltaTime, config.mode.z);
    state.valid = valid != 0u ? token : 0u;
    if (state.valid == 0u) state = (MeshState)0;
}

float4 MeshFinalOrientation(MeshState state, MeshEmitterGpu config)
{
    return config.mode.z == 0 ? GPUParticles_CrossMultiply(state.baseOrientation, state.rotation) :
        GPUParticles_CrossMultiply(state.rotation, state.baseOrientation);
}
#endif
