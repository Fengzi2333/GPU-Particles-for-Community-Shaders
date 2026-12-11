#include "GPUParticlesRuntimeKernel.h"
#include "GPUParticlesBinderCore.h"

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

	void TestBurstByTagThroughQueue()
	{
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 2u, 0u, { .meshInstances = 1, .sceneMeshCaptureTargets = 1, .sceneLights = 4 });
		kernel.Archetypes().Replace(MakeSampleRegistry());

		SpawnRequest req{};
		req.presetName = "spark_small";
		req.hostKind = HostKind::ObjectRefNode;
		req.targetHandle = 0x77u;
		req.hasTag = true;
		req.tagKey = { 0x77u, HashTag("aura") };
		const InstanceToken t = kernel.SpawnInstanceSync(req);
		assert(t != kInvalidToken);

		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);

		kernel.EnqueueBurstByTag({ 0x77u, HashTag("aura") }, 12u, false);
		kernel.EnqueueBurstByTag({ 0x77u, HashTag("other") }, 99u, false);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		const auto* rec = kernel.GetRecord(t);
		assert(rec != nullptr && rec->pendingBurstCount == 12u);

		std::thread producer([&] {
			for (int i = 0; i < 2000; ++i)
				kernel.EnqueueBurstByTag({ 0x77u, HashTag("aura") }, 1u, false);
		});
		for (int i = 0; i < 200; ++i)
			kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		producer.join();
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		rec = kernel.GetRecord(t);
		assert(rec != nullptr && rec->pendingBurstCount == 12u + 2000u);

		kernel.EnqueueBurstByTag({ 0x77u, HashTag("aura") }, UINT32_MAX, false);
		kernel.EnqueueBurstByTag({ 0x77u, HashTag("aura") }, UINT32_MAX, false);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		rec = kernel.GetRecord(t);
		assert(rec != nullptr && rec->pendingBurstCount == UINT32_MAX);

		// Attach then burst in one frame, on an archetype still waiting for its asset.
		SpawnRequest pending{};
		pending.presetName = "mesh_heavy";
		pending.hostKind = HostKind::ObjectRefNode;
		pending.targetHandle = 0x78u;
		pending.hasTag = true;
		pending.tagKey = { 0x78u, HashTag("shell") };
		const InstanceToken p = kernel.SpawnInstanceSync(pending);
		assert(p != kInvalidToken);
		kernel.EnqueueBurstByTag({ 0x78u, HashTag("shell") }, 5u, false);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		rec = kernel.GetRecord(p);
		assert(rec != nullptr && rec->state == InstanceState::PendingAsset && rec->pendingBurstCount == 5u);
	}

	void TestBurstByTagKeepsStopOrder()
	{
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		for (const bool byOwner : { false, true }) {
			RuntimeKernel kernel(16);
			kernel.ConfigurePool(0u, 2u, 0u, { .sceneLights = 4 });
			kernel.Archetypes().Replace(MakeSampleRegistry());
			SpawnRequest req{};
			req.presetName = "spark_small";
			req.hostKind = HostKind::ActiveEffectTriple;
			req.targetHandle = 0x77u;
			req.effectKey = { 0x77u, 5u, 0x1234u };
			req.hasTag = true;
			req.tagKey = { 0x77u, HashTag("aura") };
			const InstanceToken t = kernel.SpawnInstanceSync(req);
			assert(t != kInvalidToken);
			kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);

			// Same frame: burst, stop, burst. Only the burst before the stop counts.
			kernel.EnqueueBurstByTag(req.tagKey, 3u, false);
			if (byOwner)
				kernel.EnqueueStopByOwnerKey(req.effectKey);
			else
				assert(kernel.EnqueueStop(t));
			kernel.EnqueueBurstByTag(req.tagKey, 5u, false);
			kernel.ConsumeAndAdvance(0.0f, false, clears, fullWipe);
			const auto* rec = kernel.GetRecord(t);
			assert(rec != nullptr && rec->state == InstanceState::Draining && rec->pendingBurstCount == 3u);
		}
	}

	void TestBurstByTagSkipsPreemptedInstance()
	{
		RuntimeKernel kernel(16u);
		kernel.ConfigurePool(0u, 2u, 0u, { 128u, 4u, 4u, 0u, 8u, 64u });
		kernel.ConfigureContactPool(64u, CollisionOverflowPolicy::PreemptThenReject);
		ArchetypeSummary contact{};
		contact.name = "contact_spark_64";
		contact.requestedQuota = 64u;
		contact.quantizedQuota = 64u;
		contact.lifeMax = 1.0f;
		contact.subpoolDemand.surfaceBounceSlots = 64u;
		contact.desc = { SidecarKind::None, 0u, 1u, false, true, SimBackend::CpuNativePick };
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::vector<ArchetypeSummary>{ contact }));

		SpawnRequest low{};
		low.presetName = "contact_spark_64";
		low.priority = 0u;
		low.hasTag = true;
		low.tagKey = { 0x77u, HashTag("aura") };
		const InstanceToken lowTok = kernel.SpawnInstanceSync(low);
		SpawnRequest high{};
		high.presetName = "contact_spark_64";
		high.priority = 3u;
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(kernel.SpawnInstanceSync(high) != kInvalidToken);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		const auto* rec = kernel.GetRecord(lowTok);
		assert(rec != nullptr && rec->state == InstanceState::Draining);

		kernel.EnqueueBurstByTag(low.tagKey, 12u, false);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		rec = kernel.GetRecord(lowTok);
		assert(rec != nullptr && rec->pendingBurstCount == 0u);
	}

	void TestDefaultBurstUsesArchetypeCount()
	{
		static_assert(ComputeDefaultBurstCount(0u, 4096u) == 32u);
		static_assert(ComputeDefaultBurstCount(0u, 10u) == 10u);
		static_assert(ComputeDefaultBurstCount(500u, 300u) == 300u);
		static_assert(ComputeDefaultBurstCount(10u, 4096u) == 10u);

		std::vector<ArchetypeSummary> items;
		items.push_back(ArchetypeSummary{ .name = "embers", .requestedQuota = 300, .quantizedQuota = 1024, .lifeMax = 1.0f, .defaultBurstCount = 200u });
		RuntimeKernel kernel(16);
		kernel.ConfigurePool(0u, 2u, 0u, {});
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		SpawnRequest req{};
		req.presetName = "embers";
		req.hostKind = HostKind::ObjectRefNode;
		req.targetHandle = 0x55u;
		req.hasTag = true;
		req.tagKey = { 0x55u, HashTag("hands") };
		const InstanceToken t = kernel.SpawnInstanceSync(req);
		assert(t != kInvalidToken);
		kernel.EnqueueBurstByTag(req.tagKey, 0u, true);
		kernel.EnqueueBurstByTag(req.tagKey, 0u, true);
		kernel.EnqueueBurstByTag(req.tagKey, 7u, false);

		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		const auto* rec = kernel.GetRecord(t);
		assert(rec != nullptr && rec->pendingBurstCount == 407u);

		// Burst, re-attach under the same tag, burst: the second burst belongs to the new instance.
		kernel.EnqueueBurstByTag(req.tagKey, 3u, false);
		const InstanceToken t2 = kernel.SpawnInstanceSync(req);
		assert(t2 != kInvalidToken);
		kernel.EnqueueBurstByTag(req.tagKey, 0u, true);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe);
		assert(kernel.GetRecord(t) == nullptr);
		rec = kernel.GetRecord(t2);
		assert(rec != nullptr && rec->pendingBurstCount == 200u);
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

	void TestTier1ContactArenaPreemptionAndDowngrade()
	{
		RuntimeKernel kernel(16u);
		kernel.ConfigurePool(0u, 2u, 0u, { 128u, 4u, 4u, 0u, 8u, 64u });
		kernel.ConfigureSidecarPool(SidecarKind::MeshState, 0u, 1u, 48u);
		kernel.ConfigureContactPool(128u, CollisionOverflowPolicy::PreemptThenReject);

		std::vector<ArchetypeSummary> items;
		{
			ArchetypeSummary s{};
			s.name = "contact_spark_64";
			s.requestedQuota = 64u;
			s.quantizedQuota = 64u;
			s.lifeMax = 1.0f;
			s.subpoolDemand.surfaceBounceSlots = 64u;
			s.desc = { SidecarKind::None, 0u, 1u, false, true, SimBackend::CpuNativePick };
			items.push_back(s);
		}
		{
			ArchetypeSummary s{};
			s.name = "contact_mesh_64";
			s.requestedQuota = 64u;
			s.quantizedQuota = 64u;
			s.lifeMax = 1.0f;
			s.needsAsyncAsset = true;
			s.subpoolDemand.meshInstances = 1u;
			s.subpoolDemand.surfaceBounceSlots = 64u;
			s.desc = { SidecarKind::MeshState, 48u, 1u, true, true, SimBackend::CpuNativePick };
			items.push_back(s);
		}
		{
			ArchetypeSummary s{};
			s.name = "future_sdf";
			s.requestedQuota = 64u;
			s.quantizedQuota = 64u;
			s.lifeMax = 1.0f;
			s.desc = { SidecarKind::None, 0u, 1u, false, true, SimBackend::GpuDistanceField };
			items.push_back(s);
		}
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		auto step = [&](float dt = 0.016f) {
			std::vector<PendingSlabClear> clears;
			bool fullWipe = false;
			kernel.ConsumeAndAdvance(dt, false, clears, fullWipe);
		};

		// Admission of two 64-slot Tier-1 contact instances saturating 128 budget
		SpawnRequest low1{};
		low1.presetName = "contact_spark_64";
		low1.priority = 0u;
		const InstanceToken low1Tok = kernel.SpawnInstanceSync(low1);
		SpawnRequest low2{};
		low2.presetName = "contact_spark_64";
		low2.priority = 1u;
		const InstanceToken low2Tok = kernel.SpawnInstanceSync(low2);
		step();

		const auto* rLow1 = kernel.GetRecord(low1Tok);
		const auto* rLow2 = kernel.GetRecord(low2Tok);
		assert(rLow1 && rLow1->simBackend == SimBackend::CpuNativePick && rLow1->contactSlab.valid && rLow1->contactSlab.offset == 0u);
		assert(rLow2 && rLow2->simBackend == SimBackend::CpuNativePick && rLow2->contactSlab.valid && rLow2->contactSlab.offset == 64u);
		assert(kernel.Subpools().Used().surfaceBounceSlots == 128u);
		assert(kernel.ContactArena().FreeSlots() == 0u);

		// RejectSpawn policy cleanly declines overflow without disturbing existing Tier-1 owners
		SpawnRequest rej{};
		rej.presetName = "contact_spark_64";
		rej.priority = 3u;
		rej.hasCollisionOverflowOverride = true;
		rej.collisionOverflowOverride = CollisionOverflowPolicy::RejectSpawn;
		const InstanceToken rejTok = kernel.SpawnInstanceSync(rej);
		step();
		assert(kernel.GetRecord(rejTok) == nullptr);
		assert(kernel.ConsumeContactRejection(rejTok));
		assert(!kernel.ConsumeContactRejection(rejTok));
		assert(kernel.Subpools().Used().surfaceBounceSlots == 128u);

		// DowngradeToGpu falls back cleanly to GpuBatched with 0 bounce slots consumed
		SpawnRequest dg{};
		dg.presetName = "contact_spark_64";
		dg.priority = 3u;
		dg.hasCollisionOverflowOverride = true;
		dg.collisionOverflowOverride = CollisionOverflowPolicy::DowngradeToGpu;
		const InstanceToken dgTok = kernel.SpawnInstanceSync(dg);
		step();
		const auto* rDg = kernel.GetRecord(dgTok);
		assert(rDg && rDg->state == InstanceState::Active && rDg->desiredSimBackend == SimBackend::CpuNativePick &&
			rDg->simBackend == SimBackend::GpuBatched && !rDg->contactSlab.valid);
		assert(kernel.Subpools().Used().surfaceBounceSlots == 128u);

		// PreemptThenReject evicts strictly lowest priority (low1 prio 0 < low2 prio 1),
		// moves victim immediately to DrainOnly + Draining, and frees its [0..64) Tier-1 slab for high1
		SpawnRequest high1{};
		high1.presetName = "contact_mesh_64";
		high1.priority = 3u;
		const InstanceToken high1Tok = kernel.SpawnInstanceSync(high1);
		step();
		rLow1 = kernel.GetRecord(low1Tok);
		rLow2 = kernel.GetRecord(low2Tok);
		const auto* rHigh1 = kernel.GetRecord(high1Tok);
		assert(rLow1 && rLow1->state == InstanceState::Draining && rLow1->simBackend == SimBackend::DrainOnly && !rLow1->contactSlab.valid);
		assert(rLow2 && rLow2->state == InstanceState::Active && rLow2->simBackend == SimBackend::CpuNativePick);
		assert(rHigh1 && rHigh1->simBackend == SimBackend::CpuNativePick && rHigh1->contactSlab.valid && rHigh1->contactSlab.offset == 0u);
		assert(kernel.Subpools().Used().surfaceBounceSlots == 128u);

		// Reaping DrainOnly victim must NOT double-release surfaceBounceSlots
		step(1.5f);
		assert(kernel.GetRecord(low1Tok) == nullptr);
		assert(kernel.Subpools().Used().surfaceBounceSlots == 128u);

		// Preempt low2 (prio 1) with high2 (prio 3)
		SpawnRequest high2{};
		high2.presetName = "contact_spark_64";
		high2.priority = 3u;
		const InstanceToken high2Tok = kernel.SpawnInstanceSync(high2);
		step();
		assert(kernel.GetRecord(high2Tok) && kernel.GetRecord(high2Tok)->simBackend == SimBackend::CpuNativePick);
		assert(kernel.GetRecord(low2Tok)->simBackend == SimBackend::DrainOnly);

		// Under PreemptThenReject, equal-priority saturation MUST reject honestly (no silent downgrade)
		SpawnRequest high3{};
		high3.presetName = "contact_spark_64";
		high3.priority = 3u;
		const InstanceToken high3Tok = kernel.SpawnInstanceSync(high3);
		step();
		assert(kernel.GetRecord(high3Tok) == nullptr);
		assert(kernel.ConsumeContactRejection(high3Tok));

		// Under PreemptThenDowngrade, equal-priority saturation explicitly downgrades to GpuBatched with telemetry
		SpawnRequest high4{};
		high4.presetName = "contact_spark_64";
		high4.priority = 3u;
		high4.hasCollisionOverflowOverride = true;
		high4.collisionOverflowOverride = CollisionOverflowPolicy::PreemptThenDowngrade;
		const InstanceToken high4Tok = kernel.SpawnInstanceSync(high4);
		step();
		const auto* rHigh4 = kernel.GetRecord(high4Tok);
		assert(rHigh4 && rHigh4->desiredSimBackend == SimBackend::CpuNativePick && rHigh4->simBackend == SimBackend::GpuBatched && !rHigh4->contactSlab.valid);

		// Reserved GpuDistanceField socket degrades cleanly to GpuBatched
		SpawnRequest sdfReq{};
		sdfReq.presetName = "future_sdf";
		const InstanceToken sdfTok = kernel.SpawnInstanceSync(sdfReq);
		step();
		assert(kernel.GetRecord(sdfTok) && kernel.GetRecord(sdfTok)->simBackend == SimBackend::GpuBatched);
	}

	void TestSpatialPreemptionHysteresis()
	{
		RuntimeKernel kernel(16u);
		kernel.ConfigurePool(0u, 4u, 0u);
		kernel.ConfigureContactPool(256u, CollisionOverflowPolicy::PreemptThenReject);

		std::vector<ArchetypeSummary> items;
		items.push_back(ArchetypeSummary{
			.name = "prop_128",
			.requestedQuota = 128u,
			.quantizedQuota = 128u,
			.lifeMax = 1.0f,
			.subpoolDemand = { .surfaceBounceSlots = 128u },
			.desc = { SidecarKind::None, 0u, 1u, false, true, SimBackend::CpuNativePick }
		});
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		const float focus[3] = { 0.0f, 0.0f, 0.0f };
		auto step = [&]() {
			std::vector<PendingSlabClear> clears;
			bool fullWipe = false;
			kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe, focus);
		};

		SpawnRequest farA{};
		farA.presetName = "prop_128";
		farA.priority = 1u;
		farA.worldPos[0] = 1200.0f;
		farA.hasInitialWorldPos = true;
		const InstanceToken farATok = kernel.SpawnInstanceSync(farA);

		SpawnRequest farB{};
		farB.presetName = "prop_128";
		farB.priority = 1u;
		farB.worldPos[0] = 900.0f;
		farB.hasInitialWorldPos = true;
		const InstanceToken farBTok = kernel.SpawnInstanceSync(farB);
		step();
		assert(kernel.GetRecord(farATok)->simBackend == SimBackend::CpuNativePick);
		assert(kernel.GetRecord(farBTok)->simBackend == SimBackend::CpuNativePick);

		// Within 150 hysteresis of farA (1100 + 150 > 1200) -> rejected cleanly
		SpawnRequest hystBlocked{};
		hystBlocked.presetName = "prop_128";
		hystBlocked.priority = 1u;
		hystBlocked.worldPos[0] = 1100.0f;
		hystBlocked.hasInitialWorldPos = true;
		const InstanceToken hystTok = kernel.SpawnInstanceSync(hystBlocked);
		step();
		assert(kernel.GetRecord(hystTok) == nullptr);
		assert(kernel.ConsumeContactRejection(hystTok));

		// Close candidate at distance 100 -> preempts farthest (farA at 1200, NOT farB at 900)
		SpawnRequest nearCand{};
		nearCand.presetName = "prop_128";
		nearCand.priority = 1u;
		nearCand.worldPos[0] = 100.0f;
		nearCand.hasInitialWorldPos = true;
		const InstanceToken nearTok = kernel.SpawnInstanceSync(nearCand);
		step();

		const auto* rFarA = kernel.GetRecord(farATok);
		const auto* rFarB = kernel.GetRecord(farBTok);
		const auto* rNear = kernel.GetRecord(nearTok);
		assert(rFarA && rFarA->simBackend == SimBackend::DrainOnly && rFarA->state == InstanceState::Draining && !rFarA->contactSlab.valid);
		assert(rFarB && rFarB->simBackend == SimBackend::CpuNativePick && rFarB->state == InstanceState::Active);
		assert(rNear && rNear->simBackend == SimBackend::CpuNativePick && rNear->contactSlab.valid);
	}

	void TestOrthogonalOverflowMaxQuotaAndRetryGate()
	{
		RuntimeKernel kernel(16u);
		kernel.ConfigurePool(0u, 4u, 0u);
		kernel.ConfigureContactPool(256u, CollisionOverflowPolicy::PreemptThenReject);

		std::vector<ArchetypeSummary> items;
		items.push_back(ArchetypeSummary{
			.name = "big_contact_512",
			.requestedQuota = 512u,
			.quantizedQuota = 512u,
			.lifeMax = 1.0f,
			.subpoolDemand = { .surfaceBounceSlots = 512u },
			.desc = { SidecarKind::None, 0u, 1u, false, true, SimBackend::CpuNativePick }
		});
		kernel.Archetypes().Replace(std::make_shared<const ArchetypeRegistry>(std::move(items)));

		// Test 1: direct request of 512 against 256 pool rejects & increments infeasibleTotal + rejectedTotal
		SpawnRequest tooBig{};
		tooBig.presetName = "big_contact_512";
		const InstanceToken bigTok = kernel.SpawnInstanceSync(tooBig);
		std::vector<PendingSlabClear> clears;
		bool fullWipe = false;
		const float focus0[3] = { 0.0f, 0.0f, 0.0f };
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe, focus0);
		assert(kernel.GetRecord(bigTok) == nullptr);
		assert(kernel.ContactTelemetry().infeasibleTotal == 1ull);
		assert(kernel.ContactTelemetry().rejectedTotal == 1ull);
		assert(kernel.ConsumeContactRejection(bigTok));

		// Test 2: parse JSON with maxQuota=128 & PreemptThenDowngrade
		const char* jsonText = R"({
			"rules": [
				{
					"id": "rule_too_big",
					"kind": "model",
					"preset": "big_contact_512",
					"priority": "prop",
					"activateDistance": 2000
				},
				{
					"id": "rule_capped_128",
					"kind": "model",
					"preset": "big_contact_512",
					"priority": "prop",
					"maxQuota": 128,
					"collisionOverflow": "preempt",
					"activateDistance": 2000
				},
				{
					"id": "rule_explicit_downgrade",
					"kind": "model",
					"preset": "big_contact_512",
					"priority": "prop",
					"maxQuota": 128,
					"collisionOverflow": "preemptthendowngrade",
					"activateDistance": 2000
				}
			]
		})";
		std::vector<GPUParticlesBinder::BindingRule> rules;
		std::vector<std::string> warnings;
		GPUParticlesBinder::ParseBindingsJson(jsonText, "test.json", rules, warnings);
		assert(warnings.empty() && rules.size() == 3u);
		assert(rules[0].maxQuota == 0u);
		assert(rules[1].maxQuota == 128u && rules[1].collisionOverflowOverride == CollisionOverflowPolicy::PreemptThenReject);
		assert(rules[2].maxQuota == 128u && rules[2].collisionOverflowOverride == CollisionOverflowPolicy::PreemptThenDowngrade);

		// Saturate 256 pool with 2 higher-priority (priority=3) 128-slot instances
		SpawnRequest hi{};
		hi.presetName = "big_contact_512";
		hi.maxQuotaOverride = 128u;
		hi.priority = 3u;
		const InstanceToken hi1 = kernel.SpawnInstanceSync(hi);
		const InstanceToken hi2 = kernel.SpawnInstanceSync(hi);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe, focus0);
		assert(kernel.GetRecord(hi1)->logicalQuota == 128u && kernel.GetRecord(hi1)->simBackend == SimBackend::CpuNativePick);
		assert(kernel.GetRecord(hi2)->logicalQuota == 128u && kernel.GetRecord(hi2)->simBackend == SimBackend::CpuNativePick);

		// Register infeasible rule (512 > 256) + capped rule (128, PreemptThenReject) in BindingScheduler at dist=500
		GPUParticlesBinder::BindingScheduler scheduler;
		{
			GPUParticlesBinder::DormantBinding d0{};
			d0.bindingKey = 1ull;
			d0.preset = rules[0].preset;
			d0.priority = rules[0].priority;
			d0.worldPos[0] = 500.0f;
			scheduler.UpsertDormant(std::move(d0));

			GPUParticlesBinder::DormantBinding d1{};
			d1.bindingKey = 2ull;
			d1.preset = rules[1].preset;
			d1.priority = rules[1].priority;
			d1.maxQuota = rules[1].maxQuota;
			d1.hasCollisionOverflowOverride = true;
			d1.collisionOverflowOverride = rules[1].collisionOverflowOverride;
			d1.worldPos[0] = 500.0f;
			scheduler.UpsertDormant(std::move(d1));
		}

		// Tick 100 frames at pos=0: d0 never even spawns (infeasibleTotal stays 1); d1 rejects ONCE -> rejectedTotal becomes 2 and NEVER climbs across 100 frames!
		for (int frame = 0; frame < 100; ++frame) {
			scheduler.TickSpatialAndAdmission(focus0, 16u, kernel);
			kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe, focus0);
		}
		assert(kernel.ContactTelemetry().infeasibleTotal == 1ull);
		assert(kernel.ContactTelemetry().rejectedTotal == 2ull);

		// Evict one hi instance -> ContactStateEpoch advances -> scheduler retries automatically and admits d1!
		kernel.EnqueueEvict(hi1);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe, focus0);
		scheduler.TickSpatialAndAdmission(focus0, 16u, kernel);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe, focus0);
		assert(scheduler.ActiveCount() == 1u);
		assert(kernel.ContactTelemetry().cpuActiveCount == 2u); // hi2 (128) + d1 (128)

		// Explicit PreemptThenDowngrade at equal/higher distance (600 > d1@500) cannot preempt -> cleanly downgrades and increments downgradedTotal == 1
		SpawnRequest dgExplicit{};
		dgExplicit.presetName = "big_contact_512";
		dgExplicit.maxQuotaOverride = 128u;
		dgExplicit.priority = 1u;
		dgExplicit.worldPos[0] = 600.0f;
		dgExplicit.hasInitialWorldPos = true;
		dgExplicit.hasCollisionOverflowOverride = true;
		dgExplicit.collisionOverflowOverride = CollisionOverflowPolicy::PreemptThenDowngrade;
		const InstanceToken dgTok = kernel.SpawnInstanceSync(dgExplicit);
		kernel.ConsumeAndAdvance(0.016f, false, clears, fullWipe, focus0);
		const auto* rDgExp = kernel.GetRecord(dgTok);
		assert(rDgExp && rDgExp->desiredSimBackend == SimBackend::CpuNativePick && rDgExp->simBackend == SimBackend::GpuBatched);
		assert(kernel.ContactTelemetry().downgradedTotal == 1ull);
	}
}

int main()
{
	TestSlabAllocatorZeroExternalFragmentation();
	TestSubpoolAtomicRollback();
	TestSameFrameOrderingDrainingPauseAndAntiABA();
	TestHardKillTagOverwriteAndTwoStepCleanup();
	TestBurstByTagThroughQueue();
	TestBurstByTagKeepsStopOrder();
	TestBurstByTagSkipsPreemptedInstance();
	TestDefaultBurstUsesArchetypeCount();
	TestConcurrentArchetypeSnapshotVsReload();
	TestSidecarArenaBudgetAndArchetypeDesc();
	TestTier1ContactArenaPreemptionAndDowngrade();
	TestSpatialPreemptionHysteresis();
	TestOrthogonalOverflowMaxQuotaAndRetryGate();
	std::printf("RUNTIME_KERNEL_UNIT_TESTS=PASS\n");
	return 0;
}
