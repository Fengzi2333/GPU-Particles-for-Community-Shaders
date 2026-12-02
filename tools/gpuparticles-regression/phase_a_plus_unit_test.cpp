#include "GPUParticlesDynamicAtlas.h"
#include "GPUParticlesBatching.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace GPUParticlesAtlas;
using namespace GPUParticlesBatch;

namespace
{
	void TestDynamicAtlasDelayedRetirementAndOnDemand()
	{
		DynamicAtlasAllocator atlas;
		atlas.Configure(2u, 2u, 2u, 2u);

		// Empty key = on-demand 0 slice consumed.
		uint32_t emptySlice = 99u;
		bool needsUpload = true;
		assert(atlas.Acquire(Channel::Emission, "", 1u, emptySlice, needsUpload));
		assert(emptySlice == kInvalidSlice && !needsUpload);
		assert(atlas.OccupiedCount(Channel::Emission) == 0u);

		// Fill 2 BaseColor slices on frame 10.
		uint32_t s0 = 0, s1 = 0;
		assert(atlas.Acquire(Channel::BaseColor, "texA.dds", 10u, s0, needsUpload) && needsUpload);
		assert(atlas.Acquire(Channel::BaseColor, "texB.dds", 10u, s1, needsUpload) && needsUpload);
		assert(s0 != s1);

		// Release texA on frame 10 -> refCount=0, retiredFrame=10.
		atlas.Release(Channel::BaseColor, s0, 10u);

		// Same-frame reuse MUST be refused (>= 1 frame delayed retirement!).
		uint32_t s2 = 0;
		assert(!atlas.Acquire(Channel::BaseColor, "texC.dds", 10u, s2, needsUpload));

		// Next frame (11 > 10) LRU reuse MUST succeed and reclaim s0.
		assert(atlas.Acquire(Channel::BaseColor, "texC.dds", 11u, s2, needsUpload) && needsUpload);
		assert(s2 == s0);
	}

	void TestLinearToSRGBAndChannelExtraction()
	{
		// Linear 0.5 -> sRGB ~ 0.735357 -> ~188
		const uint8_t srgbMid = LinearToSRGB8(0.5f);
		assert(srgbMid >= 187 && srgbMid <= 189);

		uint8_t src[8] = { 128, 0, 255, 200, 0, 128, 64, 90 };
		uint8_t dstSRGB[8]{};
		ConvertLinearRGBA8ToSRGB8(src, dstSRGB, 2);
		assert(dstSRGB[0] > 180 && dstSRGB[3] == 200);
		assert(dstSRGB[4] == 0 && dstSRGB[7] == 90);

		uint8_t dstR8[2]{};
		ExtractChannelToR8(src, dstR8, 2, 3); // Alpha channel -> .r
		assert(dstR8[0] == 200 && dstR8[1] == 90);

		// Box downsample 2x2 -> 1x1
		uint8_t r8Src[4] = { 10, 20, 30, 40 };
		uint8_t r8Dst[1]{};
		BoxDownsampleR8(r8Src, 2, 2, r8Dst);
		assert(r8Dst[0] == 25);
	}

	void TestBatchFrameBuilderSplitAndChunkExpansion()
	{
		std::vector<InstanceSimData> instances(3);
		// Instance 0: Sphere, 256 slots, spawn 20
		instances[0].slotParams[0] = 0;
		instances[0].slotParams[1] = 256;
		instances[0].slotParams[2] = 0;
		instances[0].shapeParams[0] = 0; // Sphere
		instances[0].shapeParams[2] = 20;
		instances[0].overrides[2] = 1.0f;

		// Instance 1: Mesh (non-Bindless), 64 slots, spawn 10
		instances[1].slotParams[0] = 512;
		instances[1].slotParams[1] = 64;
		instances[1].slotParams[2] = 1;
		instances[1].shapeParams[0] = 5; // Mesh
		instances[1].shapeParams[2] = 10;
		instances[1].overrides[2] = 1.0f;

		// Instance 2: Box, 128 slots (2 chunks), spawn 15
		instances[2].slotParams[0] = 1024;
		instances[2].slotParams[1] = 128;
		instances[2].slotParams[2] = 2;
		instances[2].shapeParams[0] = 1; // Box
		instances[2].shapeParams[2] = 15;
		instances[2].overrides[2] = 1.0f;

		std::vector<EmitPrefixEntry> prefix;
		std::vector<uint32_t> dedicated;
		const uint32_t totalFast = BatchFrameBuilder::BuildEmitPrefixTable(instances, prefix, dedicated);
		assert(totalFast == 35u);
		assert(prefix.size() == 2u);
		assert(prefix[0].prefixStart == 0u && prefix[0].prefixEnd == 20u && prefix[0].instanceSlot == 0u);
		assert(prefix[1].prefixStart == 20u && prefix[1].prefixEnd == 35u && prefix[1].instanceSlot == 2u);
		assert(dedicated.size() == 1u && dedicated[0] == 1u);

		std::vector<ActiveSlabChunk> chunks;
		BatchFrameBuilder::BuildActiveSlabTable(instances, chunks);
		// 256/64 (4) + 64/64 (1) + 128/64 (2) = 7 chunks; unallocated gaps [256..512) and [576..1024) are skipped!
		assert(chunks.size() == 7u);
		assert(chunks[0].chunkBase == 0u && chunks[0].instanceSlot == 0u);
		assert(chunks[3].chunkBase == 192u && chunks[3].instanceSlot == 0u);
		assert(chunks[4].chunkBase == 512u && chunks[4].instanceSlot == 1u);
		assert(chunks[5].chunkBase == 1024u && chunks[5].instanceSlot == 2u);
		assert(chunks[6].chunkBase == 1088u && chunks[6].instanceSlot == 2u);
	}
}

int main()
{
	TestDynamicAtlasDelayedRetirementAndOnDemand();
	TestLinearToSRGBAndChannelExtraction();
	TestBatchFrameBuilderSplitAndChunkExpansion();
	std::printf("PHASE_A_PLUS_UNIT_TESTS=PASS\n");
	return 0;
}
