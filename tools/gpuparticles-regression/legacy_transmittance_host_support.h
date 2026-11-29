#pragma once

#include "GPUParticlesNativeInputsCore.h"

// The lifecycle and Volume-only L4 hosts have no native actor/contact owner.
// Keep ordinary Emit/Simulate real, and record unsupported calls even if caught.
namespace LegacyTransmittanceHost {
inline unsigned forbiddenOperations = 0;
[[noreturn]] inline void RejectNative() {
    ++forbiddenOperations;
    throw std::runtime_error("Native scene/contact is outside the legacy fixture scope");
}

// Only the L4 panel and shader-cache reset can mention this absent owner.
struct AbsentSunShadow {
    AbsentSunShadow() = delete;
#ifdef TRANSMITTANCE_PRODUCTION_PROBE
#include "mesh_sun_receipt.h"
    Receipt receipt;
#endif
};
}
namespace RE { struct ObjectRefHandle {}; }
namespace REX::W32 { using ::GetCurrentThreadId; }
namespace GPUParticlesContact {
struct Scene {
    uint64_t epoch = 0;
    uint32_t cell = 0, worldspace = 0;
    explicit operator bool() const { return epoch != 0; }
    bool operator==(const Scene&) const = default;
};
inline Scene CurrentScene() { LegacyTransmittanceHost::RejectNative(); }
}
namespace GPUParticlesNativeInputs {
struct Inputs {
    static Inputs& Get() { static Inputs inputs; return inputs; }
    void Invalidate() noexcept { ++invalidations; }
    uint32_t GameThreadID() const { LegacyTransmittanceHost::RejectNative(); }
    struct Update {
        uint32_t ManualBursts(TriggerEvent event, const RE::ObjectRefHandle&) const {
            if (event != TriggerEvent::None) LegacyTransmittanceHost::RejectNative();
            return 0;
        }
        Velocity InheritedVelocity(const RE::ObjectRefHandle&, float scale) const {
            if (scale != 0) LegacyTransmittanceHost::RejectNative();
            return {};
        }
        SourceTicket TicketFor(const RE::ObjectRefHandle&) const { LegacyTransmittanceHost::RejectNative(); }
    };
    Update BeginUpdate(Identity id, bool, bool events) {
        if (id.scene || events) LegacyTransmittanceHost::RejectNative();
        return {};
    }
    unsigned invalidations = 0;
};
}
namespace LegacyTransmittanceHost {
struct EmitterBoundary {
    bool ribbonSourceRebound = false;
    float sourceVelocityScale = 0;
    GPUParticlesNativeInputs::TriggerEvent triggerEvent = GPUParticlesNativeInputs::TriggerEvent::None;
    uint32_t contactBase = UINT32_MAX, contactInput = 0;
    struct { void Observe(GPUParticlesNativeInputs::SourceTicket, uint32_t) { RejectNative(); } } nativeContactBursts;
};
struct NativeBoundary {
    uint32_t nativeContactSlots = 0, nativeContactEmitters = 0;
    bool nativeContactSuspended = false, nativeBirthVelocityAttempted = false, sourceOverride = true;
    std::unique_ptr<ConstantBuffer> nativeBirthVelocityBuffer;
    struct NoContact {
        bool resetRanges = false, published = false, attempted = false;
        GPUParticlesContact::Scene scene;
        uint64_t pool = 0;
        struct {} publishShaders;
        struct Ready { bool HasInput(uint32_t, uint32_t, uint32_t) const { RejectNative(); } } *ready = nullptr;
    } *nativeContact = nullptr;
    void RetireNativeContact() { RejectNative(); }
    void InvalidateNativeContact(bool) {
        if (nativeContact || nativeContactSlots || nativeContactEmitters) RejectNative();
    }
    void ObserveNativeContactPause(bool) { RejectNative(); }
    bool PrepareNativeContactFrame(float, bool) { RejectNative(); }
    void FinishNativeContactFrame() { RejectNative(); }
    template<class E>
    void AdvanceNativeContactEmitter(E&, uint32_t, uint32_t, float, GPUParticlesNativeInputs::Velocity, GPUParticlesNativeInputs::SourceTicket) { RejectNative(); }
};
}
