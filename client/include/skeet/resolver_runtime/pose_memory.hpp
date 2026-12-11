#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace skeet::resolver_runtime {

// Per-enemy hit/miss memory for the five resolver poses (attempt 0..4 from
// attempts.hpp). The resolver update and the shot-feedback reconciler are both
// entity-observer callbacks on the client game thread, so the counts follow the
// existing unsynchronized per-player ownership of client::PlayerState. The
// storage is a source-owned trailing member of that cache; the recovered native
// PlayerState layout and its asserted offsets stay unchanged.
//
// Counts are recent-window counts: a sample only contributes while its
// timestamp is within recent_seconds of the current engine clock. Misses older
// than that window expire, which is also the periodic re-check that lets the
// resolver re-learn a pose after an enemy changes its anti-aim. A new player
// reusing an entity-index cache slot therefore cannot keep stale counts beyond
// the decay window, and an observed death resets the entry immediately.
struct PoseMemorySample {
    std::uint8_t hits = 0;
    std::uint8_t misses = 0;
    float hit_time = 0.0f;
    float miss_time = 0.0f;
};
static_assert(sizeof(PoseMemorySample) == 12);

struct PoseMemory {
    static constexpr std::size_t pose_count = 5;
    static constexpr float recent_seconds = 4.0f;
    // At this many recent wrong-pose misses the pose is skipped by the
    // resolver rotation until the evidence decays.
    static constexpr std::uint8_t skip_misses = 2;
    static constexpr std::uint8_t maximum_count = 0xFF;

    std::array<PoseMemorySample, pose_count> poses{};
    // Latest observation on the current engine clock. A clock restart (map
    // change, demo seek) invalidates every sample instead of letting old
    // timestamps become "recent" again once the new clock catches up.
    float observation_time = 0.0f;

    void reset() noexcept {
        poses = {};
        observation_time = 0.0f;
    }
    // A hit is the strongest evidence: it credits the posed attempt and
    // supersedes any earlier wrong-pose misses recorded for that pose.
    void credit(std::uint8_t attempt, float now) noexcept;
    // A resolver-relevant miss debits the posed attempt. Callers filter out
    // misses that are not pose evidence (death, target-state change).
    void debit(std::uint8_t attempt, float now) noexcept;
    std::uint8_t hits(std::uint8_t attempt, float now) const noexcept;
    std::uint8_t misses(std::uint8_t attempt, float now) const noexcept;
    // True while the pose has at least skip_misses recent wrong-pose misses.
    bool skipped(std::uint8_t attempt, float now) const noexcept;
    // Pose the resolver should try: the requested pose advanced past skipped
    // poses, then replaced by a recently successful pose when one exists. This
    // only biases the rotation; callers do not apply it over hard evidence.
    std::uint8_t preferred_attempt(std::uint8_t attempt, float now) const noexcept;
    // Rotation helper for the choose_next_attempt callers.
    std::uint8_t advance_past_skipped(std::uint8_t attempt, float now) const noexcept;

private:
    static bool recent(float stamp, float now) noexcept;
    static bool restarted(float observation, float now) noexcept;
    static std::size_t index(std::uint8_t attempt) noexcept {
        return std::size_t(attempt) % pose_count;
    }
};
static_assert(sizeof(PoseMemory) == 0x40);

} // namespace skeet::resolver_runtime
