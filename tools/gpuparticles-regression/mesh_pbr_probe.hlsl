#define CSHADER
#include "Common/SurfaceMetallicRoughness.hlsli"

struct Fixture
{
	float4 N, V, L0, L1;
	float4 baseMetal; // xyz reflectance, w metallic
	float4 parameters; // roughness, AO, sun visibility (native*T), local visibility
	float4 dielectricF0;
	float4 light0, light1, diffuseIBL, specularIBL, emission;
};
struct Result
{
	float4 sunDiffuse, sunSpecular, localDiffuse, localSpecular;
	float4 indirectDiffuse, indirectSpecular, unlit, preparedLight, F0, diffuseColor;
};
StructuredBuffer<Fixture> fixtures : register(t0);
RWStructuredBuffer<Result> results : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	Fixture f = fixtures[id.x];
	SurfaceMetallicRoughness::Material m = SurfaceMetallicRoughness::CreateMaterial(
		f.baseMetal.xyz, f.baseMetal.w, f.parameters.x, f.parameters.y, f.dielectricF0.xyz);
	float3 light0 = SurfaceMetallicRoughness::FromTraditionalLight(f.light0.xyz);
	float3 light1 = SurfaceMetallicRoughness::FromTraditionalLight(f.light1.xyz);
	SurfaceMetallicRoughness::Lobes sun = SurfaceMetallicRoughness::EvaluateDirect(
		m, f.N.xyz, f.V.xyz, f.L0.xyz, light0, f.parameters.z);
	SurfaceMetallicRoughness::Lobes local = SurfaceMetallicRoughness::EvaluateDirect(
		m, f.N.xyz, f.V.xyz, f.L1.xyz, light1, f.parameters.w);
	SurfaceMetallicRoughness::Lobes indirect = SurfaceMetallicRoughness::EvaluateIndirect(
		SurfaceMetallicRoughness::GetIndirectLobeWeights(m, f.N.xyz, f.V.xyz),
		f.diffuseIBL.xyz, f.specularIBL.xyz);
	Result r;
	r.sunDiffuse = float4(sun.diffuse, 0);
	r.sunSpecular = float4(sun.specular, 0);
	r.localDiffuse = float4(local.diffuse, 0);
	r.localSpecular = float4(local.specular, 0);
	r.indirectDiffuse = float4(indirect.diffuse, 0);
	r.indirectSpecular = float4(indirect.specular, 0);
	r.unlit = float4(SurfaceMetallicRoughness::EvaluateUnlit(f.baseMetal.xyz, f.emission.xyz), 0);
	r.preparedLight = float4(light0, 0);
	r.F0 = float4(m.F0, m.roughness);
	r.diffuseColor = float4(m.diffuseColor, m.ambientOcclusion);
	results[id.x] = r;
}
