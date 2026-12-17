#ifndef GPUPARTICLES_INSTANCE_POSE_HLSLI
#define GPUPARTICLES_INSTANCE_POSE_HLSLI

struct GPUParticles_InstancePose
{
	float4 curPos;   // xyz = world origin, w = 1.0 (Local), 0.0 (Plain World), -1.0 (World + HostFollow)
	float4 curRot;   // unit quaternion (Local), or (hostFollowVelWS.xyz, effectiveWeight) (HostFollow)
	float4 prevPos;  // xyz = previous world origin, w = 1.0 if prev valid else 0.0
	float4 prevRot;  // unit quaternion (Local), or (hostFollowFalloff, followStepDt, 0, 0) (HostFollow)
};

float3 GPUParticles_PoseQuatRotate(float4 q, float3 v)
{
	float3 t = 2.0f * cross(q.xyz, v);
	return v + q.w * t + cross(q.xyz, t);
}

float4 GPUParticles_PoseQuatMul(float4 a, float4 b)
{
	return float4(
		a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
		a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
		a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
		a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z);
}

bool GPUParticles_LoadLocalPose(
	uint instanceIndex,
	StructuredBuffer<GPUParticles_InstancePose> poses,
	out GPUParticles_InstancePose outPose)
{
	outPose = (GPUParticles_InstancePose)0;
	outPose.curRot = float4(0.0f, 0.0f, 0.0f, 1.0f);
	outPose.prevRot = float4(0.0f, 0.0f, 0.0f, 1.0f);
	uint count = 0u, stride = 0u;
	poses.GetDimensions(count, stride);
	if (instanceIndex >= count)
		return false;
	GPUParticles_InstancePose p = poses[instanceIndex];
	if (p.curPos.w <= 0.5f)
		return false;
	outPose = p;
	return true;
}

float3 GPUParticles_TransformPointToWorld(float3 localPos, GPUParticles_InstancePose pose)
{
	return pose.curPos.xyz + GPUParticles_PoseQuatRotate(pose.curRot, localPos);
}

float3 GPUParticles_TransformVectorToWorld(float3 localVec, GPUParticles_InstancePose pose)
{
	return GPUParticles_PoseQuatRotate(pose.curRot, localVec);
}

float3 GPUParticles_LocalMotionVelocityWS(
	float3 localPos,
	float3 localVel,
	GPUParticles_InstancePose pose,
	float dt)
{
	float3 worldVel = GPUParticles_PoseQuatRotate(pose.curRot, localVel);
	if (pose.prevPos.w > 0.5f && dt > 1e-5f) {
		float3 curWorld = pose.curPos.xyz + GPUParticles_PoseQuatRotate(pose.curRot, localPos);
		float3 prevWorld = pose.prevPos.xyz + GPUParticles_PoseQuatRotate(pose.prevRot, localPos);
		worldVel += (curWorld - prevWorld) / dt;
	}
	return worldVel;
}

float3 GPUParticles_WorldFollowMotionVelocityWS(
	float life,
	float maxLife,
	uint instanceIndex,
	StructuredBuffer<GPUParticles_InstancePose> poses)
{
	uint count = 0u, stride = 0u;
	poses.GetDimensions(count, stride);
	if (instanceIndex >= count || maxLife <= 1e-5f)
		return float3(0.0f, 0.0f, 0.0f);
	GPUParticles_InstancePose p = poses[instanceIndex];
	if (p.curPos.w > -0.5f || p.curRot.w <= 0.0f)
		return float3(0.0f, 0.0f, 0.0f);
	float prevLife = max(life - p.prevRot.y, 0.0f);
	float u = saturate(prevLife / maxLife);
	float k = p.prevRot.x;
	float w = (k > 0.0f) ? (p.curRot.w * pow(max(1.0f - u, 0.0f), k)) : p.curRot.w;
	return p.curRot.xyz * w;
}

#endif
