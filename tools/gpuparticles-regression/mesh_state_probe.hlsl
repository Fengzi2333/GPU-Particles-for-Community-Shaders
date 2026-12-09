#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/MeshState.hlsli"
struct Fixture
{
    MeshEmitterGpu birthConfig;
    MeshEmitterGpu nextConfig;
    MeshState stale;
    float4 birthVelocity;
    float4 nextVelocity;
    float4 timing; // preSimulationTime (negative birth offset), simulation dt
    uint4 control; // main slot, seed, state capacity, alive
    uint4 expectedBirthPublication; // independent input, never read back from config
    uint4 expectedNextPublication;
};
struct Result
{
    MeshState birth;
    MeshState simulated;
    MeshState reborn;
    MeshState dead;
    float4 finalOrientation;
    uint4 indexStatus;
    uint4 publicationStatus;
    uint4 emitterEcho[13];
    uint4 stateEcho[3];
};
StructuredBuffer<Fixture> fixtures : register(t0);
RWStructuredBuffer<Result> results : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    Fixture f = fixtures[id.x];
    Result r = (Result)0;
    // Fixed output positions name each field independently. A typed struct-to-
    // same-struct copy would not detect accidentally reordered HLSL field names.
    r.emitterEcho[0] = f.birthConfig.mode;
    r.emitterEcho[1] = f.birthConfig.states;
    r.emitterEcho[2] = asuint(f.birthConfig.axisScale);
    r.emitterEcho[3] = asuint(f.birthConfig.orientationOffset);
    r.emitterEcho[4] = asuint(f.birthConfig.frameOrientation);
    r.emitterEcho[5] = asuint(f.birthConfig.initialAngles);
    r.emitterEcho[6] = asuint(f.birthConfig.randomAnglesMin);
    r.emitterEcho[7] = asuint(f.birthConfig.randomAnglesMax);
    r.emitterEcho[8] = asuint(f.birthConfig.angularVelocityMin);
    r.emitterEcho[9] = asuint(f.birthConfig.angularVelocityMax);
    r.emitterEcho[10] = asuint(f.birthConfig.velocity);
    r.emitterEcho[11] = f.birthConfig.publication;
    r.emitterEcho[12] = f.birthConfig.instanceIdentity;
    r.stateEcho[0] = asuint(f.stale.baseOrientation);
    r.stateEcho[1] = asuint(f.stale.rotation);
    r.stateEcho[2] = uint4(asuint(f.stale.angularVelocity), f.stale.valid);
    uint index;
    bool admitted = MeshStateIndex(f.control.x, f.control.z, f.birthConfig, index);
    r.indexStatus = uint4(admitted, index, f.control.y, f.birthConfig.publication.w);
    r.publicationStatus = uint4(MeshPublicationValid(f.birthConfig, f.expectedBirthPublication),
        MeshPublicationValid(f.nextConfig, f.expectedNextPublication),
        f.expectedBirthPublication.x, f.expectedNextPublication.y);
    if (admitted) {
        // Model a stale auxiliary slot being explicitly overwritten at birth.
        MeshState state = f.stale;
        state = MeshBirthState(f.birthConfig, f.birthVelocity.xyz, f.control.y, f.timing.x, f.expectedBirthPublication);
        r.birth = state;
        MeshSimulateState(state, f.nextConfig, f.nextVelocity.xyz, f.timing.y, f.control.w != 0, f.expectedNextPublication);
        r.simulated = state;
        r.finalOrientation = MeshFinalOrientation(state, f.nextConfig);
        MeshSimulateState(state, f.nextConfig, f.nextVelocity.xyz, f.timing.y, false, f.expectedNextPublication);
        r.dead = state;
        // A subsequent birth must not inherit the preceding occupant's state.
        state = MeshBirthState(f.birthConfig, f.birthVelocity.xyz, f.control.y + 1u, 0, f.expectedBirthPublication);
        r.reborn = state;
    }
    results[id.x] = r;
}
