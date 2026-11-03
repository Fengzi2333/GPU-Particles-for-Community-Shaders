#include "ParticleShadowProduction.h"
#include <cstdio>
#include <limits>
using namespace ParticleShadowProduction;
static int checks = 0, failures = 0;
static void Expect(bool value, const char* name)
{
	++checks;
	if (!value) { ++failures; std::printf("FAIL %s\n", name); }
}
static void Begin(Tracker& t) { t.Begin(7, 99, 1024, 1024, 2048, true); }
static void Half(Tracker& t, uintptr_t light, uint32_t slice, bool bottom = false)
{
	t.Observe(light, 99, 0, slice, 1, 0, bottom ? 512.0f : 0.0f, 1024, 512, 0, 1, false);
}
static void Clear(Tracker& t, uintptr_t light, uint32_t first, uint32_t count)
{
	// Clear ignores the viewport and depth range entirely.
	t.Observe(light, 99, 0, first, count, 0, 0, 0, 0, 0, 0, true);
}
static bool Valid(const Tracker& t, uintptr_t light, uint32_t coverage)
{
	const auto* r = t.Find(light);
	return r && r->valid && r->coverage == coverage && r->source == 99 && r->mip == 0;
}
static bool Rejected(const Tracker& t, uintptr_t light)
{
	const auto* r = t.Find(light);
	return !r || !r->valid;
}
int main()
{
	Tracker t;
	Expect(!t.Active() && !t.Ready(0, 0) && !t.Find(1), "initially unpublished");
	Begin(t); const auto firstEpoch = t.Epoch();
	Expect(firstEpoch != 0 && t.Frame() == 7 && t.Active(), "begin opens a nonzero epoch");
	Half(t, 1, 0); Half(t, 2, 1); Half(t, 1, 0, true); Half(t, 2, 1, true);
	Expect(!t.Ready(7, firstEpoch) && !t.Find(1), "collection cannot be consumed before seal");
	t.Seal();
	Expect(t.Ready(7, firstEpoch) && !t.Active(), "seal publishes and closes producer");
	Expect(Valid(t, 1, 3) && Valid(t, 2, 3) && t.Find(1)->slice == 0 && t.Find(2)->slice == 1, "two dual lights use actual slices zero and one");
	Expect(!t.Ready(8, firstEpoch) && !t.Ready(7, firstEpoch + 1), "ready requires exact frame and epoch");
	Clear(t, 0, 0, 2); Half(t, 3, 0); t.Seal();
	Expect(Valid(t, 1, 3) && !t.Find(3), "seal freezes all observations");
	Begin(t);
	Expect(t.Epoch() > firstEpoch && !t.Ready(7, firstEpoch) && !t.Find(1), "same frame begin creates independent epoch");
	Clear(t, 0, 0, 2048); Half(t, 1, 0); Half(t, 1, 0, true); t.Seal();
	Expect(Valid(t, 1, 3), "startup unknown whole atlas clear does not poison future owners");
	Begin(t); Half(t, 1, 0); Half(t, 2, 1); Clear(t, 0, 0, 1); Half(t, 1, 0, true); t.Seal();
	Expect(Rejected(t, 1) && Valid(t, 2, 1), "unknown clear after write rejects only affected owner permanently");
	Begin(t); Half(t, 1, 0); Half(t, 2, 0); Half(t, 3, 1); t.Seal();
	Expect(Rejected(t, 1) && Rejected(t, 2) && Valid(t, 3, 1), "same slice conflict rejects both lights not unrelated slice");
	Begin(t); Half(t, 1, 0); t.Seal();
	Expect(Valid(t, 1, 1), "missing bottom remains visibly incomplete not full coverage");
	Begin(t); Half(t, 1, 0); Half(t, 2, 1); Half(t, 3, 2);
	t.Observe(4, 99, 0, 0, 2, 0, 0, 1024, 1024, 0, 1, false); t.Seal();
	Expect(Rejected(t, 1) && Rejected(t, 2) && Rejected(t, 4) && Valid(t, 3, 1), "multilayer draw invalidates intersecting owners without attributing new one");
	Begin(t); Clear(t, 4, 0, 2048); Half(t, 1, 0); t.Seal();
	Expect(Rejected(t, 4) && Valid(t, 1, 1), "startup known multilayer clear has no single slice ownership to poison future lights");
	Begin(t); t.Observe(0,99,0,0,2,0,0,1024,1024,0,1,false); Half(t,1,0); t.Seal();
	Expect(Valid(t,1,1), "unknown multilayer startup draw does not reserve future slices");
	Begin(t); Half(t, 1, 0); Half(t, 1, 1, true); t.Seal();
	Expect(Rejected(t, 1), "one light spanning two actual slices is rejected");
	Begin(t); Clear(t, 1, 2047, 1); t.Seal();
	Expect(Valid(t, 1, 4) && t.Find(1)->slice == 2047, "known single slice clear supplies full coverage at maximum slice");
	Begin(t); Half(t, 1, 0); Clear(t, 2, 0, 2); t.Seal();
	Expect(Rejected(t, 1) && Rejected(t, 2), "multilayer clear rejects owners without false attribution");
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float bad[][6] = {{nan,0,1024,512,0,1}, {0,0,1024,512,0,nan}, {0,0,1024,512,-1,1}, {0,0,1024,512,1,1}, {0,0,1024,512,0,2}, {1,0,1024,512,0,1}, {0,0,1023,512,0,1}, {0,0,-1,512,0,1}, {0,1024,1024,512,0,1}};
	for (const auto& v : bad) {
		Begin(t); Half(t, 1, 0);
		t.Observe(1,99,0,0,1,v[0],v[1],v[2],v[3],v[4],v[5],false); t.Seal();
		Expect(Rejected(t,1), "malformed viewport or depth rejects previous evidence");
	}
	Begin(t); Half(t,1,0); t.Observe(2,100,0,0,1,0,0,1024,1024,0,1,false); t.Seal();
	Expect(Valid(t,1,1) && !t.Find(2), "foreign source cannot pollute target atlas");
	Begin(t); Half(t,1,0); t.Observe(1,100,0,0,1,0,0,1024,1024,0,1,false); t.Seal();
	Expect(Rejected(t,1), "known light resource change is rejected");
	Begin(t); Half(t,1,0); t.Observe(1,99,1,0,1,0,0,1024,1024,0,1,false); t.Seal();
	Expect(Rejected(t,1), "known light mip change is rejected");
	Begin(t); Half(t,1,2048); t.Seal(); Expect(Rejected(t,1), "out of bounds slice is never attributed");
	Begin(t); Half(t,1,0); t.Observe(0,99,0,0,1,0,0,1024,1024,0,1,false); t.Seal();
	Expect(Rejected(t,1), "unknown single slice draw rejects prior owner");
	Begin(t); t.Observe(1,99,0,0,1,0,0,1024,1024,0.2f,0.9f,false); t.Seal();
	Expect(Valid(t,1,4), "full viewport and legal nondefault depth interval accepted");
	Begin(t); for (uintptr_t i=1;i<=1024;++i) Half(t,i,static_cast<uint32_t>(i-1)); t.Seal();
	Expect(Valid(t,1024,1) && t.Ready(7,t.Epoch()), "1024 light capacity accepted");
	Begin(t); for (uintptr_t i=1;i<=1025;++i) Half(t,i,static_cast<uint32_t>(i-1)); t.Seal();
	Expect(!t.Active() && !t.Ready(7,t.Epoch()) && !t.Find(1), "capacity overflow invalidates entire epoch");
	Begin(t); Half(t,1,0); t.Seal(); t.Invalidate();
	Expect(!t.Active() && !t.Ready(7,t.Epoch()) && !t.Find(1), "explicit invalidation discards publication");
	t.Begin(8,99,1024,1024,2,false); Half(t,1,0); t.Seal();
	Expect(!t.Active() && !t.Ready(8,t.Epoch()) && !t.Find(1), "disabled begin clears old publication and ignores writes");
	t.Begin(9,99,1024,1024,2049,true); t.Seal(); Expect(!t.Ready(9,t.Epoch()), "atlas above D3D11 capacity rejected");
	t.Begin(9,0,1024,1024,1,true); t.Seal(); Expect(!t.Ready(9,t.Epoch()), "null atlas rejected");
	t.Begin(9,99,0,1024,1,true); t.Seal(); Expect(!t.Ready(9,t.Epoch()), "zero extent rejected");
	std::printf("L3B_SHADOW_PRODUCTION checks=%d failures=%d\n", checks, failures);
	return failures ? 1 : 0;
}
