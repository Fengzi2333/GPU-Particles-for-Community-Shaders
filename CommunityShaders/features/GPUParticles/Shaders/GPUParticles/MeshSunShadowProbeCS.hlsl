// Diagnostic-only compute audit for native Mesh sun shadow depth writes and Utility consumption.
// Never bound or dispatched unless the user explicitly requests a one-shot capture.
#ifndef GPUPARTICLES_MESH_SUN_PROBE_MODE
#define GPUPARTICLES_MESH_SUN_PROBE_MODE 0
#endif

#include "Common/FrameBuffer.hlsli"

#if GPUPARTICLES_MESH_SUN_PROBE_MODE == 0
#include "GPUParticles/GPUParticles.hlsli"
#include "GPUParticles/MeshShadowGeometry.hlsli"

cbuffer EmitterCB : register(b0) { EmitterData emitter; };
cbuffer MeshSunProjectionCB : register(b1)
{
    column_major float4x4 shadowFromWorld;
    float4 shadowXYToClip;
    float4 shadowDepthToClip;
};
cbuffer MeshSunDrawCB : register(b4)
{
    uint4 meshPublication;
    uint4 meshControl;
};
#elif GPUPARTICLES_MESH_SUN_PROBE_MODE == 1
cbuffer PerTechnique : register(b0)
{
    float4 VPOSOffset : packoffset(c0);
    float4 ShadowSampleParam : packoffset(c1);
    float4 EndSplitDistances : packoffset(c2);
    float4 StartSplitDistances : packoffset(c3);
    float4 FocusShadowFadeParam : packoffset(c4);
};
cbuffer PerGeometry : register(b2)
{
    float4 DebugColor : packoffset(c0);
    float4 PropertyColor : packoffset(c1);
    float4 AlphaTestRef : packoffset(c2);
    float4 ShadowLightParam : packoffset(c3);
    float4x3 FocusShadowMapProj[4] : packoffset(c4);
    float4x3 ShadowMapProj[3] : packoffset(c16);
};
cbuffer MeshSunProjectionCB : register(b1)
{
    column_major float4x4 shadowFromWorld;
    float4 shadowXYToClip;
    float4 shadowDepthToClip;
};
#endif

cbuffer ProbeParamsCB : register(b5)
{
    uint4 probeConfig;   // x = token, y = shadowWidth, z = shadowHeight, w = cascadeIndex
    uint4 probeFlags;    // x = maxInstances, y = anchorEnabled, z = maskWidth, w = maskHeight
    float4 probeAnchor;  // xyz = anchorWorld, w = 1
    float4 probeMisc;    // x = maskValid, y = b12Valid, z = 0, w = 0
};

struct ProbeOutput
{
    uint4 markers;
    uint4 counts0;
    uint4 counts1;
    uint4 counts2;
    uint4 counts3;
    uint4 counts4;
    uint4 pxBounds;
    float4 worldMin;
    float4 worldMax;
    float4 uvzMin;
    float4 uvzMax;
    float4 clipMin;
    float4 clipMax;
    float4 sampleCenterWS;
    float4 sampleDescUVZ;
    float4 sampleB12AbsClip;
    float4 sampleB12RelClip;
    float4 sampleB12Camera;
    uint4 receiverInfo;
    uint4 receiverCascade;
    float4 receiverDepths;
    float4 receiverOfficialLS;
    float4 receiverDescriptorLS;
    float4 receiverMaskEval;
    float4 anchorOfficialLS;
    float4 anchorStored;
    float4 actualMaskSample;
    float4 actualAnchorMask;
};

Texture2DArray<float> SnapshotDepth : register(t1);
Texture2D<float4> UtilitySceneDepth : register(t2);
Texture2D<float4> MaskSnapshot : register(t3);
SamplerState LinearClamp : register(s0);
SamplerComparisonState ShadowCompareSampler : register(s1);
RWStructuredBuffer<ProbeOutput> Output : register(u0);

#if GPUPARTICLES_MESH_SUN_PROBE_MODE == 0
groupshared uint gsAlive[64];
groupshared uint gsValidPub[64];
groupshared uint gsValidState[64];
groupshared uint gsValidTri[64];
groupshared uint gsClipSurv[64];
groupshared uint gsClipRej[64];
groupshared uint gsRejXY[64];
groupshared uint gsRejNear[64];
groupshared uint gsRejFar[64];
groupshared float3 gsWMin[64];
groupshared float3 gsWMax[64];
groupshared float3 gsUVZMin[64];
groupshared float3 gsUVZMax[64];
groupshared float3 gsCMin[64];
groupshared float3 gsCMax[64];
groupshared float gsWinZMin[64];
groupshared float gsWinZMax[64];
groupshared uint gsAabbVis[64];
groupshared uint gsAabbChg[64];
groupshared uint gsAabbCls[64];
groupshared uint gsAabbBlk[64];
groupshared float gsMinBef[64];
groupshared float gsMinAft[64];
groupshared float gsMaxDrop[64];
groupshared uint2 gsBestXY[64];
groupshared float2 gsBestDepth[64];
groupshared uint gsMapSamp[64];
groupshared uint gsMapChg[64];
groupshared uint gsMapCls[64];

[numthreads(64, 1, 1)]
void main(uint3 gtid : SV_GroupThreadID)
{
    uint tid = gtid.x;
    uint count = 0, stride = 0;

    gsAlive[tid] = 0;
    gsValidPub[tid] = 0;
    gsValidState[tid] = 0;
    gsValidTri[tid] = 0;
    gsClipSurv[tid] = 0;
    gsClipRej[tid] = 0;
    gsRejXY[tid] = 0;
    gsRejNear[tid] = 0;
    gsRejFar[tid] = 0;
    gsWMin[tid] = float3(1e30, 1e30, 1e30);
    gsWMax[tid] = float3(-1e30, -1e30, -1e30);
    gsUVZMin[tid] = float3(1e30, 1e30, 1e30);
    gsUVZMax[tid] = float3(-1e30, -1e30, -1e30);
    gsCMin[tid] = float3(1e30, 1e30, 1e30);
    gsCMax[tid] = float3(-1e30, -1e30, -1e30);
    gsWinZMin[tid] = 1e30;
    gsWinZMax[tid] = -1e30;

    // 1) Inspect particle slots for alive / publication / state health.
    uint quota = emitter.maxParticles;
    uint checkSlots = min(quota, 4096u);
    MeshShadowParticles.GetDimensions(count, stride);
    uint pCount = count;
    MeshShadowEmitters.GetDimensions(count, stride);
    uint eCount = count;
    MeshShadowStates.GetDimensions(count, stride);
    uint sCount = count;

    bool emitterConfigOk = (emitter.emitterIndex < eCount);
    MeshEmitterGpu cfg = (MeshEmitterGpu)0;
    bool pubOk = false;
    if (emitterConfigOk) {
        cfg = MeshShadowEmitters[emitter.emitterIndex];
        pubOk = (cfg.states.w == emitter.emitterIndex && cfg.states.y == emitter.maxParticles &&
                 cfg.states.z == emitter.slotBase && MeshPublicationValid(cfg, meshPublication) &&
                 all(isfinite(cfg.axisScale)));
    }

    for (uint s = tid; s < checkSlots; s += 64) {
        uint slot = emitter.slotBase + s;
        if (slot < pCount) {
            ParticleData p = MeshShadowParticles[slot];
            bool alive = (p.emitterIndex == emitter.emitterIndex && isfinite(p.life) && isfinite(p.maxLife) &&
                          p.life >= 0 && p.maxLife > 0 && p.life < p.maxLife &&
                          all(isfinite(p.position)) && isfinite(p.size));
            if (alive) {
                gsAlive[tid]++;
                if (pubOk) {
                    gsValidPub[tid]++;
                    uint stateIdx = 0;
                    if (MeshStateIndex(slot, sCount, cfg, stateIdx)) {
                        MeshState st = MeshShadowStates[stateIdx];
                        float4 q = 0;
                        if (st.valid == 1 && MeshUnitQuaternion(MeshFinalOrientation(st, cfg), q)) {
                            gsValidState[tid]++;
                        }
                    }
                }
            }
        }
    }

    // 2) Inspect up to probeFlags.x instances (triangles) through exact MeshShadowVertex + projection.
    uint maxInst = min(meshControl.x, probeFlags.x);
    for (uint inst = tid; inst < maxInst; inst += 64) {
        bool triValid = true;
        float3 triClip[3];
        bool triInClip = true;
        [unroll] for (uint v = 0; v < 3; ++v) {
            float3 center = 0, extent = 0;
            float2 uv = 0;
            float age = 0;
            if (!MeshShadowVertex(emitter, meshPublication, meshControl.x, v, inst, center, extent, uv, age)) {
                triValid = false;
                triClip[v] = 0;
            } else {
                float3 wp = center + extent;
                gsWMin[tid] = min(gsWMin[tid], wp);
                gsWMax[tid] = max(gsWMax[tid], wp);
                precise float3 sh = mul(shadowFromWorld, float4(center, 1)).xyz + mul(shadowFromWorld, float4(extent, 0)).xyz;
                float3 clipPos = 0;
                bool projValid = true;
                if (probeMisc.y > 0.5f) {
                    precise float3 centerRel = center - FrameBuffer::CameraPosAdjust.xyz;
                    precise float4 posCS = mul(FrameBuffer::CameraViewProj, float4(centerRel, 1.0f))
                                         + mul(FrameBuffer::CameraViewProj, float4(extent, 0.0f));
                    if (!all(isfinite(posCS)) || !(posCS.w > 0.0f)) {
                        projValid = false;
                    } else {
                        if (shadowDepthToClip.z != 0) posCS.z = max(0.0f, posCS.z);
                        clipPos = posCS.xyz / posCS.w;
                    }
                } else {
                    float2 xy = sh.xy * shadowXYToClip.xy + shadowXYToClip.zw;
                    float z = sh.z * shadowDepthToClip.x + shadowDepthToClip.y;
                    if (shadowDepthToClip.z != 0) z = max(0.0f, z);
                    if (!all(isfinite(float3(xy, z)))) projValid = false;
                    else clipPos = float3(xy, z);
                }
                if (!projValid) {
                    triValid = false;
                    triClip[v] = 0;
                } else {
                    gsUVZMin[tid] = min(gsUVZMin[tid], sh);
                    gsUVZMax[tid] = max(gsUVZMax[tid], sh);
                    triClip[v] = clipPos;
                    gsCMin[tid] = min(gsCMin[tid], triClip[v]);
                    gsCMax[tid] = max(gsCMax[tid], triClip[v]);
                    gsWinZMin[tid] = min(gsWinZMin[tid], clipPos.z);
                    gsWinZMax[tid] = max(gsWinZMax[tid], clipPos.z);
                }
            }
        }
        if (triValid) {
            gsValidTri[tid]++;
            float3 lo = min(triClip[0], min(triClip[1], triClip[2]));
            float3 hi = max(triClip[0], max(triClip[1], triClip[2]));
            bool outXY = (hi.x < -1.0f || lo.x > 1.0f || hi.y < -1.0f || lo.y > 1.0f);
            bool outNear = (hi.z < 0.0f);
            bool outFar = (lo.z > 1.0f);
            if (outXY || outNear || outFar) {
                gsClipRej[tid]++;
                if (outXY) gsRejXY[tid]++;
                if (outNear) gsRejNear[tid]++;
                if (outFar) gsRejFar[tid]++;
                triInClip = false;
            }
            if (triInClip) {
                gsClipSurv[tid]++;
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (tid == 0) {
        ProbeOutput res = (ProbeOutput)0;
        res.markers = uint4(0x4D535030u, 0, 0, probeConfig.x);
        float3 wMin = float3(1e30, 1e30, 1e30), wMax = float3(-1e30, -1e30, -1e30);
        float3 uMin = float3(1e30, 1e30, 1e30), uMax = float3(-1e30, -1e30, -1e30);
        float3 cMin = float3(1e30, 1e30, 1e30), cMax = float3(-1e30, -1e30, -1e30);
        float wzMin = 1e30, wzMax = -1e30;
        for (uint i = 0; i < 64; ++i) {
            res.counts0.x += gsAlive[i];
            res.counts0.y += gsValidPub[i];
            res.counts0.z += gsValidState[i];
            res.counts0.w += gsValidTri[i];
            res.counts1.x += gsClipSurv[i];
            res.counts1.y += gsClipRej[i];
            res.counts1.z += gsRejXY[i];
            res.counts1.w += gsRejNear[i];
            res.counts2.x += gsRejFar[i];
            wMin = min(wMin, gsWMin[i]);
            wMax = max(wMax, gsWMax[i]);
            uMin = min(uMin, gsUVZMin[i]);
            uMax = max(uMax, gsUVZMax[i]);
            cMin = min(cMin, gsCMin[i]);
            cMax = max(cMax, gsCMax[i]);
            wzMin = min(wzMin, gsWinZMin[i]);
            wzMax = max(wzMax, gsWinZMax[i]);
        }
        res.counts2.y = (meshControl.x > probeFlags.x) ? 1u : 0u;
        res.worldMin = float4(wMin, wzMin);
        res.worldMax = float4(wMax, wzMax);
        res.uvzMin = float4(uMin, 1.0f);
        res.uvzMax = float4(uMax, 1.0f);
        res.clipMin = float4(cMin, 0.0f);
        res.clipMax = float4(cMax, 0.0f);

        // Compute pixel bounds from clipMin/clipMax (or center fallback).
        uint W = max(1u, probeConfig.y);
        uint H = max(1u, probeConfig.z);
        if (res.counts0.w > 0) {
            float u0 = saturate(cMin.x * 0.5f + 0.5f);
            float u1 = saturate(cMax.x * 0.5f + 0.5f);
            float v0 = saturate(0.5f - cMax.y * 0.5f);
            float v1 = saturate(0.5f - cMin.y * 0.5f);
            uint x0 = (uint)clamp((int)floor(u0 * W) - 2, 0, (int)W - 1);
            uint y0 = (uint)clamp((int)floor(v0 * H) - 2, 0, (int)H - 1);
            uint x1 = (uint)clamp((int)ceil(u1 * W) + 2, 0, (int)W - 1);
            uint y1 = (uint)clamp((int)ceil(v1 * H) + 2, 0, (int)H - 1);
            if (x1 - x0 > 255u) { uint cx = (x0 + x1) / 2; x0 = cx > 127u ? cx - 127u : 0u; x1 = min(W - 1, x0 + 255u); }
            if (y1 - y0 > 255u) { uint cy = (y0 + y1) / 2; y0 = cy > 127u ? cy - 127u : 0u; y1 = min(H - 1, y0 + 255u); }
            res.pxBounds = uint4(x0, y0, x1, y1);
        } else {
            res.pxBounds = uint4(0, 0, min(W - 1, 63u), min(H - 1, 63u));
        }

        // Project first live particle centerWS with both descriptor shadowFromWorld and captured VS b12.
        float3 sampleCenter = 0;
        bool foundCenter = false;
        for (uint s = 0; s < checkSlots; ++s) {
            uint slot = emitter.slotBase + s;
            if (slot < pCount) {
                ParticleData p = MeshShadowParticles[slot];
                if (p.emitterIndex == emitter.emitterIndex && isfinite(p.life) && isfinite(p.maxLife) &&
                    p.life >= 0 && p.maxLife > 0 && p.life < p.maxLife && all(isfinite(p.position))) {
                    sampleCenter = p.position;
                    foundCenter = true;
                    break;
                }
            }
        }
        res.sampleCenterWS = float4(sampleCenter, 0.0f);
        if (foundCenter) {
            float3 d = mul(shadowFromWorld, float4(sampleCenter, 1.0f)).xyz;
            res.sampleDescUVZ = float4(d, 1.0f);
            if (probeMisc.y > 0.5f) {
                res.sampleB12AbsClip = mul(FrameBuffer::CameraViewProj, float4(sampleCenter, 1.0f));
                res.sampleB12RelClip = mul(FrameBuffer::CameraViewProj, float4(sampleCenter - FrameBuffer::CameraPosAdjust.xyz, 1.0f));
                res.sampleB12Camera = FrameBuffer::CameraPosAdjust;
            }
        }
        Output[0] = res;
    }

    GroupMemoryBarrierWithGroupSync();

    // 3) Scan SnapshotDepth slice 0 (before) vs slice 1 (after) over pxBounds and strided full map.
    ProbeOutput sharedOut = Output[0];
    uint W = max(1u, probeConfig.y);
    uint H = max(1u, probeConfig.z);
    uint4 b = sharedOut.pxBounds;
    uint bw = (b.z >= b.x) ? (b.z - b.x + 1u) : 1u;
    uint bh = (b.w >= b.y) ? (b.w - b.y + 1u) : 1u;
    uint totalAabb = bw * bh;

    gsAabbVis[tid] = 0;
    gsAabbChg[tid] = 0;
    gsAabbCls[tid] = 0;
    gsAabbBlk[tid] = 0;
    gsMinBef[tid] = 1e30;
    gsMinAft[tid] = 1e30;
    gsMaxDrop[tid] = 0.0f;
    gsBestXY[tid] = uint2(b.x, b.y);
    gsBestDepth[tid] = float2(1.0f, 1.0f);
    gsMapSamp[tid] = 0;
    gsMapChg[tid] = 0;
    gsMapCls[tid] = 0;

    float minWinZ = sharedOut.worldMin.w;
    for (uint idx = tid; idx < totalAabb; idx += 64) {
        uint x = b.x + (idx % bw);
        uint y = b.y + (idx / bw);
        float bef = SnapshotDepth.Load(int4(x, y, 0, 0));
        float aft = SnapshotDepth.Load(int4(x, y, 1, 0));
        gsAabbVis[tid]++;
        gsMinBef[tid] = min(gsMinBef[tid], bef);
        gsMinAft[tid] = min(gsMinAft[tid], aft);
        if (abs(aft - bef) > 1e-7f) gsAabbChg[tid]++;
        if (aft < bef - 1e-7f) {
            gsAabbCls[tid]++;
            float drop = bef - aft;
            if (drop > gsMaxDrop[tid]) {
                gsMaxDrop[tid] = drop;
                gsBestXY[tid] = uint2(x, y);
                gsBestDepth[tid] = float2(bef, aft);
            }
        }
        if (sharedOut.counts0.w > 0 && bef <= minWinZ) {
            gsAabbBlk[tid]++;
        }
    }

    uint stepX = max(1u, W / 128u);
    uint stepY = max(1u, H / 128u);
    uint gw = (W + stepX - 1u) / stepX;
    uint gh = (H + stepY - 1u) / stepY;
    uint totalMap = gw * gh;
    for (uint idx2 = tid; idx2 < totalMap; idx2 += 64) {
        uint x = (idx2 % gw) * stepX;
        uint y = (idx2 / gw) * stepY;
        float bef = SnapshotDepth.Load(int4(x, y, 0, 0));
        float aft = SnapshotDepth.Load(int4(x, y, 1, 0));
        gsMapSamp[tid]++;
        if (abs(aft - bef) > 1e-7f) gsMapChg[tid]++;
        if (aft < bef - 1e-7f) gsMapCls[tid]++;
    }

    GroupMemoryBarrierWithGroupSync();

    if (tid == 0) {
        ProbeOutput res = Output[0];
        float mBef = 1e30, mAft = 1e30, mDrop = 0.0f;
        uint2 bestXY = res.pxBounds.xy;
        float2 bestD = float2(1.0f, 1.0f);
        for (uint i = 0; i < 64; ++i) {
            res.counts2.z += gsAabbVis[i];
            res.counts2.w += gsAabbChg[i];
            res.counts3.x += gsAabbCls[i];
            res.counts3.y += gsAabbBlk[i];
            res.counts3.z += gsMapSamp[i];
            res.counts3.w += gsMapChg[i];
            res.counts4.x += gsMapCls[i];
            mBef = min(mBef, gsMinBef[i]);
            mAft = min(mAft, gsMinAft[i]);
            if (gsMaxDrop[i] > mDrop) {
                mDrop = gsMaxDrop[i];
                bestXY = gsBestXY[i];
                bestD = gsBestDepth[i];
            }
        }
        res.counts4.y = bestXY.x;
        res.counts4.z = bestXY.y;
        res.uvzMin.w = mBef;
        res.uvzMax.w = mAft;
        res.clipMin.w = mDrop;
        res.clipMax.w = bestD.x;
        res.sampleCenterWS.w = bestD.y;
        Output[0] = res;
    }
}
#elif GPUPARTICLES_MESH_SUN_PROBE_MODE == 1
groupshared uint gsOverwritten[64];
groupshared uint gsFoundHit[64];
groupshared uint gsFoundInFootprint[64];
groupshared float gsBestScore[64];
groupshared uint2 gsBestScreenXY[64];
groupshared float gsBestSceneDepth[64];
groupshared float3 gsBestPosMS[64];
groupshared uint gsBestCascade[64];
groupshared float3 gsBestOfficialLS[64];
groupshared float3 gsBestDescLS[64];
groupshared float gsBestBias[64];
groupshared float gsBestCmp[64];
groupshared float3 gsBestStored[64];
groupshared float gsBestVis[64];
groupshared float gsBestFade[64];

[numthreads(64, 1, 1)]
void main(uint3 gtid : SV_GroupThreadID)
{
    uint tid = gtid.x;
    ProbeOutput sharedOut = Output[0];

    // 1) Check whether snapshot slice 1 (afterDraw) was overwritten before Utility bind (slice 2).
    uint4 b = sharedOut.pxBounds;
    uint bw = (b.z >= b.x) ? (b.z - b.x + 1u) : 1u;
    uint bh = (b.w >= b.y) ? (b.w - b.y + 1u) : 1u;
    uint totalAabb = bw * bh;
    gsOverwritten[tid] = 0;
    for (uint idx = tid; idx < totalAabb; idx += 64) {
        uint x = b.x + (idx % bw);
        uint y = b.y + (idx / bw);
        float aft = SnapshotDepth.Load(int4(x, y, 1, 0));
        float utl = SnapshotDepth.Load(int4(x, y, 2, 0));
        if (abs(utl - aft) > 1e-7f) gsOverwritten[tid]++;
    }

    // 2) Automatic screen ground receiver search: 64x64 grid (4096 pixels, 64 per thread).
    gsFoundHit[tid] = 0;
    gsFoundInFootprint[tid] = 0;
    gsBestScore[tid] = 1e30;
    gsBestScreenXY[tid] = uint2(0, 0);
    gsBestSceneDepth[tid] = 0.0f;
    gsBestPosMS[tid] = 0;
    gsBestCascade[tid] = 0;
    gsBestOfficialLS[tid] = 0;
    gsBestDescLS[tid] = 0;
    gsBestBias[tid] = 0.0f;
    gsBestCmp[tid] = 0.0f;
    gsBestStored[tid] = 1.0f;
    gsBestVis[tid] = 1.0f;
    gsBestFade[tid] = 0.0f;

    uint W = max(1u, probeConfig.y);
    uint H = max(1u, probeConfig.z);
    uint mW = max(1u, probeFlags.z);
    uint mH = max(1u, probeFlags.w);
    float2 witnessUV = (float2(sharedOut.counts4.yz) + 0.5f) / float2(W, H);
    bool hasWitness = (sharedOut.counts3.x > 0);

    uint row = tid;
    if (row < 64u) {
        for (uint col = 0; col < 64u; ++col) {
            float2 screenUV = (float2(col, row) + 0.5f) / 64.0f;
            float2 depthUv = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(screenUV);
            float depth = UtilitySceneDepth.SampleLevel(LinearClamp, depthUv, 0).x;
            if (depth <= 1e-5f || depth >= 0.9999f) continue;

            float4 positionCS = float4(2.0f * float2(screenUV.x, 1.0f - screenUV.y) - 1.0f, depth, 1.0f);
            float4 positionMS = mul(FrameBuffer::CameraViewProjInverse, positionCS);
            if (abs(positionMS.w) < 1e-6f) continue;
            positionMS.xyz /= positionMS.w;

            float shadowMapDepth = positionCS.z;
            if (EndSplitDistances.z < shadowMapDepth) continue;

            uint cascade = 0;
            float4x3 projMat = ShadowMapProj[0];
            float bias = AlphaTestRef.y;
            if (2.5f < EndSplitDistances.w && EndSplitDistances.y < shadowMapDepth) {
                projMat = ShadowMapProj[2];
                bias = AlphaTestRef.z;
                cascade = 2;
            } else if (EndSplitDistances.x < shadowMapDepth) {
                projMat = ShadowMapProj[1];
                bias = AlphaTestRef.z;
                cascade = 1;
            }
            if (cascade != probeConfig.w) continue;

            float3 officialLS = mul(transpose(projMat), float4(positionMS.xyz, 1.0f)).xyz;
            if (any(officialLS.xy < 0.0f) || any(officialLS.xy > 1.0f)) continue;

            int tx = clamp((int)floor(officialLS.x * W), 0, (int)W - 1);
            int ty = clamp((int)floor(officialLS.y * H), 0, (int)H - 1);
            float bef = SnapshotDepth.Load(int4(tx, ty, 0, 0));
            float aft = SnapshotDepth.Load(int4(tx, ty, 1, 0));
            float utl = SnapshotDepth.Load(int4(tx, ty, 2, 0));
            bool inDelta = (aft < bef - 1e-7f);

            float2 dUV = officialLS.xy - witnessUV;
            float score = dot(dUV, dUV);
            if (hasWitness && inDelta && gsFoundInFootprint[tid] == 0) {
                score = -1.0f;
            } else if (hasWitness && gsFoundInFootprint[tid] == 1 && !inDelta) {
                continue;
            }

            if (gsFoundHit[tid] == 0 || score < gsBestScore[tid]) {
                gsFoundHit[tid] = 1;
                if (inDelta) gsFoundInFootprint[tid] = 1;
                gsBestScore[tid] = score;
                gsBestScreenXY[tid] = uint2((uint)clamp(screenUV.x * mW, 0.0f, float(mW - 1u)),
                                            (uint)clamp(screenUV.y * mH, 0.0f, float(mH - 1u)));
                gsBestSceneDepth[tid] = depth;
                gsBestPosMS[tid] = positionMS.xyz;
                gsBestCascade[tid] = cascade;
                gsBestOfficialLS[tid] = officialLS;
                float3 absWorld = positionMS.xyz + FrameBuffer::CameraPosAdjust.xyz;
                gsBestDescLS[tid] = mul(shadowFromWorld, float4(absWorld, 1.0f)).xyz;
                gsBestBias[tid] = bias;
                float cmpVal = officialLS.z - bias;
                gsBestCmp[tid] = cmpVal;
                gsBestStored[tid] = float3(bef, aft, utl);
                gsBestVis[tid] = (utl >= cmpVal) ? 1.0f : 0.0f;
                gsBestFade[tid] = 1.0f - pow(saturate(dot(positionMS.xyz, positionMS.xyz) / max(ShadowLightParam.z, 1e-6f)), 8.0f);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (tid == 0) {
        ProbeOutput res = Output[0];
        res.markers.y = 0x4D535031u;
        uint ow = 0;
        for (uint i = 0; i < 64; ++i) ow += gsOverwritten[i];
        res.counts4.w = ow;
        if (res.counts3.x > 0) {
            res.receiverMaskEval.w = SnapshotDepth.Load(int4(res.counts4.y, res.counts4.z, 2, 0));
        }

        bool found = false, foundFP = false;
        float bestSc = 1e30;
        uint winner = 0;
        for (uint k = 0; k < 64; ++k) {
            if (gsFoundHit[k] == 0) continue;
            bool fp = (gsFoundInFootprint[k] != 0);
            if (!found || (fp && !foundFP) || (fp == foundFP && gsBestScore[k] < bestSc)) {
                found = true;
                foundFP = fp;
                bestSc = gsBestScore[k];
                winner = k;
            }
        }
        if (found) {
            res.receiverInfo = uint4(1u, foundFP ? 1u : 0u, gsBestScreenXY[winner].x, gsBestScreenXY[winner].y);
            res.receiverCascade.x = gsBestCascade[winner];
            res.receiverDepths = float4(gsBestSceneDepth[winner], gsBestStored[winner].x, gsBestStored[winner].y, gsBestStored[winner].z);
            res.receiverOfficialLS = float4(gsBestOfficialLS[winner], gsBestBias[winner]);
            res.receiverDescriptorLS = float4(gsBestDescLS[winner], gsBestCmp[winner]);
            res.receiverMaskEval.xyz = float3(gsBestVis[winner], gsBestFade[winner], lerp(1.0f, gsBestVis[winner], gsBestFade[winner]));
        }

        if (probeFlags.y != 0) {
            float3 rel = probeAnchor.xyz - FrameBuffer::CameraPosAdjust.xyz;
            float3 aLS = mul(transpose(ShadowMapProj[min(probeConfig.w, 2u)]), float4(rel, 1.0f)).xyz;
            res.anchorOfficialLS = float4(aLS, 1.0f);
            if (all(aLS.xy >= 0.0f) && all(aLS.xy <= 1.0f)) {
                int ax = clamp((int)floor(aLS.x * W), 0, (int)W - 1);
                int ay = clamp((int)floor(aLS.y * H), 0, (int)H - 1);
                float ab = SnapshotDepth.Load(int4(ax, ay, 0, 0));
                float aa = SnapshotDepth.Load(int4(ax, ay, 1, 0));
                float au = SnapshotDepth.Load(int4(ax, ay, 2, 0));
                float aBias = (probeConfig.w == 0) ? AlphaTestRef.y : AlphaTestRef.z;
                float aVis = (au >= (aLS.z - aBias)) ? 1.0f : 0.0f;
                float aFade = 1.0f - pow(saturate(dot(rel, rel) / max(ShadowLightParam.z, 1e-6f)), 8.0f);
                res.anchorOfficialLS.w = aVis;
                res.anchorStored = float4(ab, aa, au, lerp(1.0f, aVis, aFade));
            }
            float4 aCS = mul(FrameBuffer::CameraViewProj, float4(rel, 1.0f));
            if (aCS.w > 1e-5f) {
                float2 ndc = aCS.xy / aCS.w;
                float2 suv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
                if (all(suv >= 0.0f) && all(suv <= 1.0f)) {
                    res.receiverCascade.y = 1u;
                    res.receiverCascade.z = (uint)clamp(suv.x * mW, 0.0f, float(mW - 1u));
                    res.receiverCascade.w = (uint)clamp(suv.y * mH, 0.0f, float(mH - 1u));
                }
            }
        }
        Output[0] = res;
    }
}
#else
[numthreads(1, 1, 1)]
void main()
{
    ProbeOutput res = Output[0];
    res.markers.z = 0x4D535032u;
    if (probeMisc.x > 0.5f) {
        if (res.receiverInfo.x != 0) {
            res.actualMaskSample = MaskSnapshot.Load(int3(res.receiverInfo.z, res.receiverInfo.w, 0));
        }
        if (res.receiverCascade.y != 0) {
            res.actualAnchorMask = MaskSnapshot.Load(int3(res.receiverCascade.z, res.receiverCascade.w, 0));
        }
    }
    Output[0] = res;
}
#endif
