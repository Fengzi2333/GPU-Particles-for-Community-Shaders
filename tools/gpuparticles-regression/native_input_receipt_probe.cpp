// CPU-only: the receipt ledger, mailbox and contact Work all come from production headers.
#include "GPUParticlesContactPipeline.h"
#include "GPUParticlesNativeInputsCore.h"

#include <array>
#include <cstdio>
#include <latch>
#include <limits>
#include <thread>
#include <type_traits>

namespace Contact = GPUParticlesContact;
namespace Native = GPUParticlesNativeInputs;
using Native::detail::Mailbox;
using Native::detail::Notice;
using Native::SourceTicket;

static_assert(std::is_same_v<decltype(Contact::Work::Schedule::nativeSource), SourceTicket>);
static_assert(std::is_trivially_copyable_v<SourceTicket>);

namespace
{
	unsigned checks{};
	unsigned failures{};
	void Check(bool condition, const char* label)
	{
		++checks;
		if (!condition) {
			++failures;
			std::printf("FAIL: %s\n", label);
		}
	}

	SourceTicket SourceFor(const Mailbox::Batch& batch, uint32_t handle)
	{
		return { batch.stamp.identity.scene, batch.stamp.serial, handle };
	}

	void TestLatePublication()
	{
		constexpr Contact::Scene scene{ 7, 41, 0 };
		constexpr SourceTicket source{ scene.epoch, 3, 0x1021 };
		const Contact::Ticket submission{ scene, 2, 5, 100 };
		Native::ContactBursts bursts;
		Contact::Work work(1, 1);
		work.Begin(submission, 0.125f);
		bursts.Observe(source, 3);
		auto& input = work.inputs[0];
		input.active = true;
		input.quota = 1;
		input.config = { .mode = Contact::Mode::Bounce };
		input.schedule.manual = 9;
		input.schedule.nativeSource = source;
		input.schedule.nativeBursts = bursts.Count();
		work.rows[0].particle.maxLife = 1;
		work.rows[0].particle.velocity = { 1, 0, 0 };
		Check(bursts.Count() == 3, "submission snapshots, not consumes");
		Check(work.HasInput(0, 0, 1), "real work accepts active contact row");
		Check(!work.ticket.CanConsume(submission), "no same-frame publication");

		std::latch entered{ 1 };
		std::latch finish{ 1 };
		std::jthread gameTask([&] {
			entered.count_down();
			finish.wait();
			work.usable = Contact::RunRows(work, [] { return true; }, [](Contact::Vec3, Contact::Vec3, uint32_t& rays) {
				++rays;
				return Contact::Query{ Contact::QueryKind::Miss };
			});
			work.complete.store(true, std::memory_order_release);
		});
		entered.wait();
		Check(!work.complete.load(std::memory_order_acquire), "contact work still in flight");
		bursts.Observe(source, 0);
		Check(bursts.Count() == 3, "in-flight zero observations do not drain counts");
		bursts.Observe(source, 4);
		Check(bursts.Count() == 7, "later events accrue while work is blocked");
		finish.count_down();
		gameTask.join();

		Check(work.complete.load(std::memory_order_acquire) && work.usable, "real RunRows completion");
		Check(work.counts.rays == 1 && work.counts.miss == 1, "real RunRows processed contact input");
		Check(work.ticket.CanConsume({ scene, 2, 5, 103 }), "allow later matching publication");
		Check(input.schedule.nativeSource == source && input.schedule.nativeBursts == 3, "receipt retained original provenance and count");
		Check(bursts.Count() == 7, "completion is not publication");
		bursts.Published(input.schedule.nativeSource, input.schedule.nativeBursts);
		Check(bursts.Count() == 4, "publication consumes only snapshot, retains later requests");
		Check(input.schedule.manual == 9, "native publication does not alter ordinary manual receipt");

		work.Begin({ scene, 2, 5, 104 }, 0.125f);
		Check(!work.complete.load(std::memory_order_acquire) && !work.HasInput(0, 0, 1), "recycled Work starts a new request");
		Check(!input.schedule.nativeSource && input.schedule.nativeBursts == 0 && input.schedule.manual == 0,
			"recycled Work clears both independent receipt fields");
		Check(bursts.Count() == 4, "recycling work does not drain pending requests");
	}

	void TestIndependentProvenance()
	{
		constexpr SourceTicket oldSource{ 13, 6, 0x1041 };
		struct Case { SourceTicket now; const char* staleReceipt; };
		constexpr std::array cases{
			Case{ { 13, 6, 0x2042 }, "old handle cannot debit a new handle" },
			Case{ { 13, 7, 0x1041 }, "same handle with new mailbox serial rejects old receipt" },
			Case{ { 14, 6, 0x1041 }, "scene mismatch alone rejects old receipt" },
		};
		for (const auto& entry : cases) {
			Native::ContactBursts bursts;
			Contact::Work::Schedule stale;
			bursts.Observe(oldSource, 5);
			stale.nativeSource = oldSource;
			stale.nativeBursts = bursts.Count();
			bursts.Observe(entry.now, 0);
			Check(bursts.Count() == 0, "binding change discards the former owner's backlog");
			bursts.Observe(entry.now, 7);
			bursts.Published(stale.nativeSource, stale.nativeBursts);
			Check(bursts.Count() == 7, entry.staleReceipt);
			bursts.Published(entry.now, 4);
			Check(bursts.Count() == 3, "valid receipt from the new owner can still debit its backlog");
		}
	}

	void TestPauseAndSceneTransitions()
	{
		constexpr uint32_t actor = 0x1061;
		Mailbox mailbox;
		Native::ContactBursts bursts;
		Native::Identity identity{ 11, Contact::sceneEpoch.load(std::memory_order_acquire), 43, 58 };
		const auto observeOne = [&] {
			Check(mailbox.Submit(mailbox.Capture(), { Notice::Kind::SpellCast, actor, 0 }), "native notice submitted under live gate");
			const auto batch = mailbox.BeginUpdate(identity, true);
			const auto source = SourceFor(batch, actor);
			bursts.Observe(source, batch.Count(Native::TriggerEvent::SpellCast, actor));
			return source;
		};
		(void)mailbox.BeginUpdate(identity, true);
		const auto beforePause = observeOne();
		const auto capturedBeforePause = mailbox.Capture();
		const Contact::Work::Schedule pausedReceipt{ .nativeBursts = bursts.Count(), .nativeSource = beforePause };
		mailbox.Invalidate();
		bursts.Observe({}, 0);
		Check(!mailbox.MatchesSerial(beforePause.mailboxSerial) && bursts.Count() == 0, "pause invalidates mailbox and null owner clears pending");
		Check(!mailbox.Submit(capturedBeforePause, { Notice::Kind::SpellCast, actor, 0 }), "paused gate rejects pre-pause callback");
		Check(mailbox.BeginUpdate({}, false).size == 0, "paused drain is empty");
		Check(mailbox.BeginUpdate(identity, true).size == 0, "resume has no pre-pause backlog");
		const auto afterPause = observeOne();
		Check(afterPause.scene == beforePause.scene && afterPause.handle == beforePause.handle &&
			afterPause.mailboxSerial != beforePause.mailboxSerial, "resume keeps scene/ref, changes publication identity");
		bursts.Published(pausedReceipt.nativeSource, pausedReceipt.nativeBursts);
		Check(bursts.Count() == 1, "old pause receipt cannot consume new event");

		const Contact::Work::Schedule otherSceneReceipt{ .nativeBursts = bursts.Count(), .nativeSource = afterPause };
		const Contact::Ticket previousScene{ { identity.scene, identity.cell, identity.worldspace }, 2, 6, 11 };
		Check(mailbox.Submit(mailbox.Capture(), { Notice::Kind::SpellCast, actor, 0 }), "undrained scene notice queued");
		Contact::RevokeScene();
		identity.scene = Contact::sceneEpoch.load(std::memory_order_acquire);
		Check(mailbox.BeginUpdate(identity, true).size == 0 && !mailbox.MatchesSerial(afterPause.mailboxSerial),
			"real scene revocation drops old mailbox notices");
		Check(!previousScene.CanConsume({ { identity.scene, identity.cell, identity.worldspace }, 2, 6, 12 }), "work rejects revoked scene");
		const auto inNewScene = observeOne();
		Check(inNewScene.scene != afterPause.scene && inNewScene.handle == actor, "same actor key in new scene has different provenance");
		bursts.Published(otherSceneReceipt.nativeSource, otherSceneReceipt.nativeBursts);
		Check(bursts.Count() == 1, "old-scene receipt does not consume the new scene event");
	}

	void TestBoundAndManualIndependence()
	{
		constexpr SourceTicket source{ 3, 2, 111 };
		constexpr uint32_t huge = (std::numeric_limits<uint32_t>::max)();
		Native::ContactBursts bursts;
		bursts.Observe({}, huge);
		Check(bursts.Count() == 0, "null source never accrues requests");
		bursts.Observe(source, 127);
		bursts.Observe(source, huge);
		Check(bursts.Count() == 128, "in-flight ledger saturates exactly at 128 without wrap");
		bursts.Observe(source, 1);
		const Contact::Work::Schedule manualOnly{ .manual = huge };
		bursts.Published(manualOnly.nativeSource, manualOnly.nativeBursts);
		Check(bursts.Count() == 128 && manualOnly.manual == huge, "ordinary manual receipt has no native debit");
		const Contact::Work::Schedule nativeOnly{ .nativeBursts = bursts.Count(), .nativeSource = source };
		bursts.Published(nativeOnly.nativeSource, nativeOnly.nativeBursts);
		Check(bursts.Count() == 0 && nativeOnly.manual == 0, "native receipt does not create manual debt or retain dropped overflow");
		bursts.Observe(source, 2);
		bursts.Published(source, huge);
		Check(bursts.Count() == 0, "publication cannot underflow");
		bursts.Observe(source, 1);
		Check(bursts.Count() == 1, "ledger recovers after reaching cap and draining");
	}
}

int main()
{
	TestLatePublication();
	TestIndependentProvenance();
	TestPauseAndSceneTransitions();
	TestBoundAndManualIndependence();
	std::printf("native_input_receipt_probe checks=%u failed=%u\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
