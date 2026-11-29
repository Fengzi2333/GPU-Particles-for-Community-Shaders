RWTexture2D<float> BlendedDepthTexture : register(u0);
RWTexture2D<unorm float> BlendedDepthTexture16 : register(u1);

#ifdef PUBLISH_FINAL_SCENE_DEPTH
Texture2D<float> MainDepthTexture : register(t0);
#else
Texture2D<unorm float> MainDepthTexture : register(t0);
#endif
Texture2D<unorm float> TerrainDepthTexture : register(t1);

#ifdef PUBLISH_MESH_OFF_PREPASS
#if defined(PUBLISH_FINAL_SCENE_DEPTH)
#error Early Off coverage and final direct depth are distinct publications.
#endif
Texture2D<float> MeshOffDepthTexture : register(t2);
Texture2D<uint> MeshOffCoverageTexture : register(t3);
#endif

[numthreads(8, 8, 1)] void main(uint3 DTid : SV_DispatchThreadID) {
#ifdef PUBLISH_FINAL_SCENE_DEPTH
	// The final main surface has already been selected, including depth-test-disabled surfaces.
	uint width, height;
	MainDepthTexture.GetDimensions(width, height);
	if (any(DTid.xy >= uint2(width, height)))
		return;
	float mixedDepth = MainDepthTexture[DTid.xy];
#else
	float mixedDepth = min(MainDepthTexture[DTid.xy], TerrainDepthTexture[DTid.xy]);
#ifdef PUBLISH_MESH_OFF_PREPASS
	// Off ignores the scene, not just terrain. Only explicit surviving coverage
	// overrides the native min; uncovered native/terrain depth is unchanged.
	if (MeshOffCoverageTexture.Load(int3(DTid.xy, 0)) == 1u)
		mixedDepth = MeshOffDepthTexture.Load(int3(DTid.xy, 0));
#endif
#endif
	BlendedDepthTexture[DTid.xy] = mixedDepth;
	BlendedDepthTexture16[DTid.xy] = mixedDepth;
}
