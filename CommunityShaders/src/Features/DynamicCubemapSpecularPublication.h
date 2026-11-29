#pragma once
#include <array>
#include <cstdint>

/** CPU ordered-submission evidence only; never a GPU fence or completion query. */
namespace DynamicCubemapSpecular
{
    struct Identity
    {
        uintptr_t filtered = 0, target = 0, inferred = 0, scratch = 0;
        uint32_t generation = 0, filterMips = 0, encodedMips = 0;
        bool resourcesValid = false;
        bool operator==(const Identity&) const = default;
        bool Valid() const noexcept
        {
            return resourcesValid && filtered && target && inferred && scratch &&
                filterMips > 1 && filterMips <= 31 && encodedMips > 0 && encodedMips <= filterMips;
        }
    };

    /** Independent base/reflection cycles; the last complete BC6H survives the next capture. */
    class Publication
    {
    public:
        struct Lane
        {
            Identity pending{}, completed{};
            uint32_t filtered = 0, encoded = 0;
            bool started = false, captured = false, inferred = false, setup = false;
            bool healthy = false, complete = false;
        };
        void Invalidate() noexcept { lanes_ = {}; epochValid_ = false; }
        void BeginCapture(bool reflection, uint32_t generation) noexcept
        {
            Synchronize(generation);
            auto& lane = lanes_[reflection];
            const auto complete = lane.completed;
            const bool ready = lane.complete;
            lane = {};
            lane.completed = complete; lane.complete = ready;
            lane.started = lane.healthy = true;
        }
        void CaptureSubmitted(bool reflection, uint32_t generation, bool valid) noexcept
        {
            Synchronize(generation);
            auto& lane = lanes_[reflection];
            lane.captured = lane.started && lane.healthy && valid;
            lane.healthy = lane.healthy && lane.captured;
        }
        void InferenceSubmitted(bool reflection, uint32_t generation, bool valid) noexcept
        {
            Synchronize(generation);
            auto& lane = lanes_[reflection];
            lane.inferred = lane.captured && lane.healthy && valid;
            lane.healthy = lane.healthy && lane.inferred;
        }
        void BeginSetup(bool reflection, Identity identity) noexcept
        {
            Synchronize(identity.generation);
            auto& lane = lanes_[reflection];
            lane.pending = identity;
            lane.filtered = lane.encoded = 0; lane.setup = false;
            lane.healthy = lane.healthy && lane.started && lane.captured && lane.inferred && identity.Valid();
        }
        void SetupSubmitted(bool reflection, Identity identity, bool valid) noexcept
        {
            auto& lane = lanes_[reflection];
            lane.setup = Current(lane, identity) && valid;
            lane.healthy = lane.healthy && lane.setup;
            if (lane.setup) lane.filtered = 1; // Six copied base faces + GenerateMips submitted.
        }
        void FilterSubmitted(bool reflection, Identity identity, uint32_t mip, bool valid) noexcept
        {
            auto& lane = lanes_[reflection];
            if (!Current(lane, identity) || !lane.setup || !valid || mip == 0 || mip >= identity.filterMips) { Fail(reflection); return; }
            lane.filtered |= 1u << mip;
        }
        void BeginEncode(bool reflection, Identity identity) noexcept
        {
            auto& lane = lanes_[reflection];
            lane.encoded = 0;
            if (!Current(lane, identity) || lane.filtered != Mask(identity.filterMips)) Fail(reflection);
        }
        void EncodeSubmitted(bool reflection, Identity identity, uint32_t mip, bool valid) noexcept
        {
            auto& lane = lanes_[reflection];
            if (!Current(lane, identity) || !valid || mip >= identity.encodedMips) { Fail(reflection); return; }
            lane.encoded |= 1u << mip;
        }
        /** Called BEFORE the existing CopyResource: even invalid source data can overwrite old BC6H. */
        void BeginTargetWrite(bool reflection) noexcept { lanes_[reflection].complete = false; }
        void CopySubmitted(bool reflection, Identity identity, bool valid) noexcept
        {
            auto& lane = lanes_[reflection];
            if (!Current(lane, identity) || !lane.setup || !valid || lane.filtered != Mask(identity.filterMips) || lane.encoded != Mask(identity.encodedMips)) { Fail(reflection); return; }
            lane.completed = identity; lane.complete = true;
        }
        void Fail(bool reflection) noexcept { lanes_[reflection].healthy = false; }
        bool Ready(bool reflection, Identity identity) const noexcept
        {
            const auto& lane = lanes_[reflection];
            return epochValid_ && generation_ == identity.generation && identity.Valid() && lane.complete && lane.completed == identity;
        }
        bool PairReady(Identity base, Identity reflection, bool active) const noexcept
        {
            return Ready(false, base) && (!active || (base.generation == reflection.generation && Ready(true, reflection)));
        }
        const Lane& Inspect(bool reflection) const noexcept { return lanes_[reflection]; }
    private:
        static uint32_t Mask(uint32_t count) noexcept { return count > 0 && count <= 31 ? (1u << count) - 1 : 0; }
        bool Current(const Lane& lane, Identity identity) const noexcept
        {
            return epochValid_ && generation_ == identity.generation && identity.Valid() && lane.healthy && lane.pending == identity;
        }
        void Synchronize(uint32_t generation) noexcept
        {
            if (!epochValid_ || generation_ != generation) { Invalidate(); generation_ = generation; epochValid_ = true; }
        }
        std::array<Lane, 2> lanes_{};
        uint32_t generation_ = 0;
        bool epochValid_ = false;
    };
    /** Any exception/early return poisons this in-progress cycle, never fabricates submission success. */
    class Observation
    {
    public:
        Observation(Publication& publication, bool reflection) noexcept : publication_(publication), reflection_(reflection) {}
        ~Observation() { if (!finished_) publication_.Fail(reflection_); }
        void Finish() noexcept { finished_ = true; }
        Observation(const Observation&) = delete;
        Observation& operator=(const Observation&) = delete;
    private:
        Publication& publication_;
        bool reflection_, finished_ = false;
    };
}
