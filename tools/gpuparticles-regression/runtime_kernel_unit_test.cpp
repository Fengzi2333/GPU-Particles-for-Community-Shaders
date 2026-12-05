#include "GPUParticlesRuntimeKernel.h"

#include <cassert>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using namespace GPUParticlesKernel;

namespace
{
	std::shared_ptr<const ArchetypeRegistry> MakeSampleRegistry()
	{
		std::vector<ArchetypeSummary> items;
		items.push_back(ArchetypeSummary{
			.name = "spark_small",
			.requestedQuota = 40,
			.quantizedQuota = 64,
			.lifeMax = 1.5f,
			.ribbonLifetime = 0.0f,
			.needsAsyncAsset = false,
			.subpoolDemand = {}
		});
		items.push_back(ArchetypeSummary{
			.name = "spell_big",
			.requestedQuota = 3000,
			.quantizedQuota = 4096,
			.lifeMax = 2.0f,
			.ribbonLifetime = 0.0f,
			.needsAsyncAsset = false,
			.subpoolDemand = { .sceneLights = 1u }
		});
		items.push_back(ArchetypeSummary{
			.name = "ribbon_trail",
			.requestedQuota = 128,
			.quantizedQuota = 256,
			.lifeMax = 0.5f,
			.ribbonLifetime = 1.25f,
			.needsAsyncAsset = false,
			.subpoolDemand = { .ribbonStreams = 1u }
		});
		items.push_back(ArchetypeSummary{
			.name = "mesh_heavy",
			.requestedQuota = 500,
			.quantizedQuota = 1024,
			.lifeMax = 2.0f,
			.ribbonLifetime = 0.0f,
			.needsAsyncAsset = true,
			.subpoolDemand = { .meshInstances = 1u, .sceneMeshCaptureTargets = 1u }
		});
		return std::make_shared<const ArchetypeRegistry>(std::move(items));
	}

	void TestSlabAllocatorZeroExternalFragmentation()
	{
		TwoLevelSlabAllocator alloc;
		alloc.Configure(1000u, 4u); // 4 * 4096 = 16384 slots

		assert(TwoLevelSlabAllocator::QuantizeQuota(0) == 0);
		assert(TwoLevelSlabAllocator::QuantizeQuota(1) == 64);
		assert(TwoLevelSlabAllocator::QuantizeQuota(64) == 64);
		assert(TwoLevelSlabAllocator::QuantizeQuota(65) == 256);
		assert(TwoLevelSlabAllocator::QuantizeQuota(1024) == 1024);
		assert(TwoLevelSlabAllocator::QuantizeQuota(1025) == 4096);
		assert(TwoLevelSlabAllocator::QuantizeQuota(4097) == 4096);
		assert(TwoLevelSlabAllocator::QuantizeQuota(4097, true) == 8192);
		assert(TwoLevelSlabAllocator::QuantizeQuota(10000, true) == 12288);

		// Allocate 64 small slabs (fills 1 full Superblock) + 3 big 4096 slabs.
		std::vector<SlabAllocation> smalls(64);
		for (size_t i = 0; i < 64; ++i) {
			assert(alloc.Allocate(40, smalls[i]));
			assert(smalls[i].quota == 64);
		}
		assert(alloc.FreeSuperblockCount() == 3);

		std::vector<SlabAllocation> bigs(3);
		for (size_t i = 0; i < 3; ++i) {
			assert(alloc.Allocate(4096, bigs[i]));
			assert(bigs[i].quota == 4096);
		}
		assert(alloc.FreeSuperblockCount() == 0);

		// Free all 64 small slabs -> Superblock returns to global pool -> can allocate a 4th 4096 slab!
		for (auto& s : smalls)
			alloc.Free(s);
		assert(alloc.FreeSuperblockCount() == 1);

		SlabAllocation fourthBig{};
		assert(alloc.Allocate(3000, fourthBig));
		assert(fourthBig.quota == 4096);
		assert(fourthBig.slotBase >= 1000u && fourthBig.slotBase + fourthBig.quota <= 1000u + 16384u);
		assert(alloc.FreeSuperblockCount() == 0);

		alloc.Free(fourthBig);
		for (auto& b : bigs)
			alloc.Free(b);
		assert(alloc.FreeSuperblockCount() == 4);

		// Default (allowMultiSuperblock = false): >4096 auto-clamps to 4096 (1 Superblock).
		SlabAllocation clamped{};
		assert(alloc.Allocate(10000, clamped));
		assert(clamped.quota == 4096u && clamped.superblockCount == 1u);
		assert(alloc.FreeSuperblockCount() == 3);
		alloc.Free(clamped);
		assert(alloc.FreeSuperblockCount() == 4);

		// Opt-in (allowMultiSuperblock = true): 10000 allocates 3 contiguous Superblocks (12288 slots).
		SlabAllocation huge{};
		assert(alloc.Allocate(10000, huge, true));
		assert(huge.quota == 12288u && huge.superblockCount == 3u);
		assert(alloc.FreeSuperblockCount() == 1);

		// Remaining 1 Superblock still allocates small slabs without overlapping huge's slot range.
		SlabAllocation tiny{};
		assert(alloc.Allocate(64, tiny));
		assert(tiny.quota == 64u && tiny.superblockCount == 1u);
		assert(tiny.slotBase + tiny.quota <= huge.slotBase || tiny.slotBase >= huge.slotBase + huge.quota);

		// Requesting more than total pool (4 * 4096 = 16384) fails cleanly.
		SlabAllocation tooHuge{};
		assert(!alloc.Allocate(20000, tooHuge, true));

		alloc.Free(huge);
		alloc.Free(tiny);
		assert(alloc.FreeSuperblockCount() == 4);
	}

	void TestSubpoolAtomicRollback()
	{
		SubpoolArena arena;
		arena.Configure({ .crossSlots = 128, .ribbonStreams = 1, .meshInstances = 1, .surfaceBounceSlots = 64, .sceneMeshCaptureTargets = 1, .sceneLights = 1 });

		SubpoolReservation r1{};
		assert(arena.TryReserve({ .meshInstances = 1, .sceneMeshCaptureTargets = 1, .sceneLights = 1 }, r1));

		// Request needs sceneLights=1 which is already exhausted; even though ribbonStreams=1 is available, rollback must keep used.ribbonStreams == 0!
		SubpoolReservation r2{};
		assert(!arena.TryReserve({ .ribbonStreams = 1, .sceneLights = 1 }, r2));
		assert(!r2.active);
		assert(arena.Used().ribbonStreams == 0);

		arena.Release(r1);
		assert(arena.Used().sceneLights == 0);
	}

	void TestSameFrameOrderingDrainingPauseAndAntiABA()
	{
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(4096u, 4u, 10u, { .crossSlots = 256, .ribbonStreams = 4, .meshInstances = 4, .surfaceBounceSlots = 256, .sceneMeshCaptureTargets = 2, .sceneLights = 2 });
		kernel.Archetypes().Replace(MakeSampleRegistry());

		SpawnRequest req{};
		req.presetName = "ribbon_trail";
		req.hostKind = HostKind::ObjectRefHandle;
		req.targetHandle = 0x1234u;
		const InstanceToken t1 = kernel.SpawnInstanceSync(req);
		assert(t1 != kInvalidToken);

		DynamicOverrides ov{};
		ov.rateScale = 2.5f;
		ov.emissiveScale = 3.0f;
		assert(kernel.EnqueueOverrides(t1, ov));
		assert(kernel.EnqueueBurst(t1, 32));

		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(!fullWipe);
		assert(clears.size() == 1); // Initial clear for reused slab.
		assert(clears[0].quota == 256);

		const auto* rec = kernel.GetRecord(t1);
		assert(rec != nullptr);
		assert(rec->state == InstanceState::Active);
		assert(rec->overrides.rateScale == 2.5f);
		assert(rec->pendingBurstCount == 32);

		// Stop with drain=true -> Draining remaining = max(0.5, 1.25) = 1.25s.
		assert(kernel.EnqueueBurst(t1, 0)); // no-op burst
		assert(kernel.EnqueueStop(t1, true));
		kernel.ConsumeAndAdvance(0.5f, true, clears, fullWipe); // PAUSED: drain must NOT advance!
		rec = kernel.GetRecord(t1);
		assert(rec != nullptr && rec->state == InstanceState::Draining);
		assert(rec->drainRemaining == 1.25f);

		kernel.ConsumeAndAdvance(1.0f, false, clears, fullWipe);
		rec = kernel.GetRecord(t1);
		assert(rec != nullptr && rec->state == InstanceState::Draining);

		kernel.ConsumeAndAdvance(0.30f, false, clears, fullWipe); // 1.0 + 0.30 > 1.25 -> reaped!
		assert(kernel.GetRecord(t1) == nullptr);
		assert(clears.size() == 1); // Reap emits GPU slab clear before reuse.

		// Old token must fail anti-ABA check and reject operations even after slot reuse.
		assert(!kernel.EnqueueBurst(t1, 10));
		const InstanceToken t2 = kernel.SpawnInstanceSync(req);
		assert(t2 != kInvalidToken && TokenSlot(t2) == TokenSlot(t1) && TokenGeneration(t2) != TokenGeneration(t1));
		assert(!kernel.EnqueueBurst(t1, 10));
	}

	void TestHardKillTagOverwriteAndTwoStepCleanup()
	{
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 2u, 0u, { .sceneLights = 4 });
		kernel.Archetypes().Replace(MakeSampleRegistry());

		SpawnRequest req{};
		req.presetName = "spark_small";
		req.hostKind = HostKind::ObjectRefNode;
		req.targetHandle = 0x99u;
		req.hasTag = true;
		req.tagKey = { 0x99u, 0xCAFEBABEull };

		const InstanceToken a = kernel.SpawnInstanceSync(req);
		const InstanceToken b = kernel.SpawnInstanceSync(req); // same TagKey -> overwrites 'a' on consume!
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(kernel.GetRecord(a) == nullptr);
		assert(kernel.GetRecord(b) != nullptr);
		assert(clears.size() == 3); // init(a) + reap(a) + init(b)

		// MainMenu two-step cleanup
		kernel.OnMainMenuOpened();
		assert(kernel.PendingGpuPoolWipe());
		assert(kernel.GetRecord(b) == nullptr);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(fullWipe);
		assert(!kernel.PendingGpuPoolWipe());
	}

	void TestConcurrentArchetypeSnapshotVsReload()
	{
		RuntimeKernel kernel(32);
		kernel.Archetypes().Replace(MakeSampleRegistry());

		std::atomic<bool> stop{ false };
		std::thread reader([&] {
			for (int i = 0; i < 2000; ++i) {
				auto snap = kernel.Archetypes().Snapshot();
				assert(snap != nullptr);
				(void)snap->Find("spark_small");
			}
			stop.store(true, std::memory_order_release);
		});

		while (!stop.load(std::memory_order_acquire)) {
			kernel.OnReloadEmitters(MakeSampleRegistry());
		}
		reader.join();
	}

	void TestSidecarArenaBudgetAndArchetypeDesc()
	{
		// Byte-budget clamping: 10 superblocks requested * 4096 * 48B = 1.92 MiB, clamped by 256 KiB budget -> 1 superblock (4096 slots).
		SidecarSlabArena arena;
		arena.Configure(0u, 10u, 48u, 256ull * 1024ull);
		assert(arena.ElementStride() == 48u);
		assert(arena.SuperblockCount() == 1u);
		assert(arena.TotalSlots() == 4096u);

		// RuntimeKernel generic SidecarSlabArena + PromotePendingAsset + usesMainPool=false
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 4u, 0u, SubpoolLimits{});
		kernel.ConfigureSidecarPool(SidecarKind::MeshState, 128u, 1u, 48u);
		kernel.ConfigureSidecarPool(SidecarKind::RibbonChain, 0u, 1u, 48u);

		std::vector<ArchetypeSummary> items;
		{
			ArchetypeSummary mesh;
			mesh.name = "dyn_mesh";
			mesh.requestedQuota = 64u;
			mesh.quantizedQuota = 64u;
			mesh.lifeMax = 2.0f;
			mesh.needsAsyncAsset = true;
			mesh.subpoolDemand.meshInstances = 1u;
			mesh.desc = { SidecarKind::MeshState, 48u, 1u, false, true };
			items.push_back(mesh);

			ArchetypeSummary historyRibbon;
			historyRibbon.name = "dyn_history_ribbon";
			historyRibbon.requestedQuota = 0u;
			historyRibbon.quantizedQuota = 0u;
			historyRibbon.ribbonLifetime = 1.5f;
			historyRibbon.desc = { SidecarKind::None, 0u, 4u, false, false };
			items.push_back(historyRibbon);
		}
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		SpawnRequest meshReq{};
		meshReq.presetName = "dyn_mesh";
		meshReq.hostKind = HostKind::WorldPosition;
		const InstanceToken meshTok = kernel.SpawnInstanceSync(meshReq);
		assert(meshTok != kInvalidToken);

		SpawnRequest ribbonReq{};
		ribbonReq.presetName = "dyn_history_ribbon";
		ribbonReq.hostKind = HostKind::WorldPosition;
		const InstanceToken ribbonTok = kernel.SpawnInstanceSync(ribbonReq);
		assert(ribbonTok != kInvalidToken);

		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);

		const auto* meshRec = kernel.GetRecord(meshTok);
		assert(meshRec != nullptr);
		assert(meshRec->state == InstanceState::PendingAsset);
		assert(meshRec->slab.valid && meshRec->slab.quota == 64u);
		assert(meshRec->sidecarKind == SidecarKind::MeshState);
		assert(meshRec->sidecarSlab.valid && meshRec->sidecarSlab.slotBase == 128u && meshRec->sidecarSlab.quota == 64u);
		assert(kernel.SidecarArena(SidecarKind::MeshState).AllocatedSlots() == 64u);
		assert(kernel.SidecarArena(SidecarKind::MeshState).AllocatedBytes() == 64ull * 48ull);
		assert(kernel.PromotePendingAsset(meshTok));
		assert(kernel.GetRecord(meshTok)->state == InstanceState::Active);

		const auto* ribbonRec = kernel.GetRecord(ribbonTok);
		assert(ribbonRec != nullptr);
		assert(ribbonRec->state == InstanceState::Active);
		assert(!ribbonRec->slab.valid);
		assert(!ribbonRec->sidecarSlab.valid);
		assert(clears.size() == 1); // Only meshRec allocated main-pool slab

		// Drain & reap frees both main slab and MeshState sidecar arena
		assert(kernel.EnqueueStop(meshTok, false));
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(kernel.SidecarArena(SidecarKind::MeshState).AllocatedSlots() == 0u);
		assert(kernel.SidecarArena(SidecarKind::MeshState).AllocatedBytes() == 0ull);
	}
}

int main()
{
	TestSlabAllocatorZeroExternalFragmentation();
	TestSubpoolAtomicRollback();
	TestSameFrameOrderingDrainingPauseAndAntiABA();
	TestHardKillTagOverwriteAndTwoStepCleanup();
	TestConcurrentArchetypeSnapshotVsReload();
	TestSidecarArenaBudgetAndArchetypeDesc();
	std::printf("RUNTIME_KERNEL_UNIT_TESTS=PASS\n");
	return 0;
}
