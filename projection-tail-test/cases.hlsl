#ifndef CAMERA_SLOT
#define CAMERA_SLOT b12
#endif
#ifndef CAMERA_NAME
#define CAMERA_NAME CameraViewProj
#endif
#ifndef CAMERA_MAJOR
#define CAMERA_MAJOR row_major
#endif

cbuffer Frame : register(CAMERA_SLOT)
{
    CAMERA_MAJOR float4x4 CAMERA_NAME : packoffset(c8);
    row_major float4x4 OtherCamera : packoffset(c12);
#ifdef ORIGIN_MATRIX
    row_major float4x4 NotOrigin : packoffset(c40);
#else
    float4 CameraPosAdjust : packoffset(c40);
#endif
};
cbuffer Skin : register(b10)
{
#ifdef BONE_MATRIX
    row_major float4x4 NotBones;
#else
    float4 BoneRows[16];
#endif
};
cbuffer PreviousSkin : register(b9) { float4 PreviousRows[16]; };
cbuffer CameraAtAnotherSlot : register(b11) { row_major float4x4 PreviousCamera; };

struct Vertex
{
    float4 position : POSITION;
    float4 indices : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
};

float4 Project(float3 q)
{
    return mul(CAMERA_NAME, float4(q, 1.0));
}

float4 Direct(Vertex v) : SV_Position
{
    return Project(v.position.xyz);
}

#if !defined(ORIGIN_MATRIX) && !defined(BONE_MATRIX)
float3 Pose(Vertex v)
{
    precise int index = (int)(v.indices.x * 3.25) + 1;
    precise float4 bone = BoneRows[index];
    precise float phase = frac(bone.y * v.weights.x) - 0.25;
    precise float d2 = dot(v.position.xy, bone.zw);
    precise float d3 = dot(v.position.xyz, bone.xyz);
    precise float x = phase > v.weights.y ? d2 - CameraPosAdjust.x : d3 + CameraPosAdjust.y;
    return float3(x, bone.x + CameraPosAdjust.z, bone.w + v.position.z);
}

float4 Live(Vertex v) : SV_Position { return Project(Pose(v)); }
float4 RelativeOnly(Vertex v) : SV_Position { return Project(v.position.xyz + BoneRows[(uint)v.indices.x].xyz); }
float4 OriginInAddress(Vertex v) : SV_Position { return Project(BoneRows[(uint)(v.indices.x + CameraPosAdjust.x)].xyz); }
float4 ProjectionInAddress(Vertex v) : SV_Position { return Project(BoneRows[(uint)(v.indices.x + CAMERA_NAME[2].x)].xyz); }
float4 FixedB10(Vertex v) : SV_Position { return Project(v.position.xyz + BoneRows[3].xyz); }
float4 OriginOnly(Vertex v) : SV_Position { return Project(v.position.xyz - CameraPosAdjust.xyz); }
float4 OriginW(Vertex v) : SV_Position { return Project(v.position.xyz - CameraPosAdjust.www); }

struct OrdinaryVarying
{
    float4 position : SV_Position;
    float3 pose : TEXCOORD0;
    float3 previous : TEXCOORD1;
};

OrdinaryVarying DeadToPosition(Vertex v)
{
    OrdinaryVarying output;
    output.position = Project(v.position.xyz);
    output.pose = Pose(v);
    output.previous = PreviousRows[(int)v.indices.y].xyz;
    return output;
}

float4 MixedQ(Vertex v) : SV_Position
{
    precise float3 q = Pose(v);
    precise float4 clip = Project(q);
    clip.z = dot(CAMERA_NAME[2], float4(q.x, q.y, q.z + v.weights.w, 1.0));
    return clip;
}
#endif

float4 OtherRelative(Vertex v) : SV_Position { return Project(v.position.xyz + PreviousRows[(uint)v.indices.x].xyz); }
float4 DynamicB12(Vertex v) : SV_Position
{
    uint row = (uint)v.indices.x & 3;
    return Project(v.position.xyz + OtherCamera[row].xyz);
}

float4 WrongRow(Vertex v) : SV_Position { return Project(v.position.xyz).xzyw; }
float4 WrongChannels(Vertex v) : SV_Position
{
    precise float4 q = float4(v.position.xyz, 1.0);
    precise float4 clip = mul(CAMERA_NAME, q);
    clip.z = dot(CAMERA_NAME[2].yxzw, q);
    return clip;
}
float4 WrongQChannels(Vertex v) : SV_Position
{
    precise float4 q = float4(v.position.xyz, 1.0);
    precise float4 clip = mul(CAMERA_NAME, q);
    clip.z = dot(CAMERA_NAME[2], q.yxzw);
    return clip;
}
float4 WrongW(Vertex v) : SV_Position { return mul(CAMERA_NAME, float4(v.position.xyz, asfloat(0x3f800001))); }
float4 InputW(Vertex v) : SV_Position { return mul(CAMERA_NAME, v.position); }
float4 ClampClip(Vertex v) : SV_Position
{
    precise float4 clip = Project(v.position.xyz);
    clip.z = max(0, clip.z);
    return clip;
}
float4 OffsetClip(Vertex v) : SV_Position
{
    precise float4 clip = Project(v.position.xyz);
    clip.z += 10;
    return clip;
}
float4 ReprojectClip(Vertex v) : SV_Position
{
    precise float4 clip = Project(v.position.xyz);
    return Project(clip.xyz);
}
float4 ProjectionInQ(Vertex v) : SV_Position
{
    precise float x = CAMERA_NAME[2].x > v.weights.x ? v.position.x : v.position.y;
    return Project(float3(x, v.position.yz));
}
float4 OtherB12(Vertex v) : SV_Position { return Project(v.position.xyz + OtherCamera[2].xyz); }
float4 OtherCameraSlot(Vertex v) : SV_Position { return Project(v.position.xyz + PreviousCamera[2].xyz); }

#ifdef ORIGIN_MATRIX
float4 MatrixAtOrigin(Vertex v) : SV_Position { return Project(v.position.xyz + NotOrigin[0].xyz); }
#endif
#ifdef BONE_MATRIX
float4 MatrixAtB10(Vertex v) : SV_Position { return Project(v.position.xyz + NotBones[(uint)v.indices.x & 3].xyz); }
#endif

float4 Branch(Vertex v) : SV_Position
{
    [branch] if (v.weights.x > 0.0) return Project(v.position.xyz);
    return Project(v.position.yzx + v.weights.yzw);
}

struct ClipDistanceOutput
{
    float4 position : SV_Position;
    float distance : SV_ClipDistance;
};
ClipDistanceOutput SideOutput(Vertex v)
{
    ClipDistanceOutput output;
    output.position = Project(v.position.xyz);
    output.distance = v.weights.x;
    return output;
}

float4 MaybeUndefined(Vertex v) : SV_Position
{
    float3 q;
    q.xy = v.position.xy;
    return Project(q);
}
