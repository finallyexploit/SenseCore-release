#include "skeet/resolver_runtime/pose_memory.hpp"

namespace skeet::resolver_runtime {

bool PoseMemory::recent(float stamp, float now) noexcept {
    // A zero stamp means "no sample". A stamp ahead of the clock means the
    // engine clock restarted (map change, demo seek) and invalidates it.
    return stamp != 0.0f && now >= stamp && float(now - stamp) <= recent_seconds;
}

bool PoseMemory::restarted(float observation, float now) noexcept {
    // The clock moved far enough backwards that the old samples cannot be
    // reconciled; ignore them until a new sample re-bases the memory.
    return observation != 0.0f && now + recent_seconds < observation;
}

void PoseMemory::credit(std::uint8_t attempt, float now) noexcept {
    if (restarted(observation_time, now)) {
        poses = {};
        observation_time = 0.0f;
    }
    if (now > observation_time)
        observation_time = now;
    auto& pose = poses[index(attempt)];
    if (!recent(pose.hit_time, now))
        pose.hits = 0;
    if (pose.hits != maximum_count)
        ++pose.hits;
    pose.hit_time = now;
    // A hit proves the pose correct, so earlier wrong-pose misses are obsolete.
    pose.misses = 0;
    pose.miss_time = 0.0f;
}

void PoseMemory::debit(std::uint8_t attempt, float now) noexcept {
    if (restarted(observation_time, now)) {
        poses = {};
        observation_time = 0.0f;
    }
    if (now > observation_time)
        observation_time = now;
    auto& pose = poses[index(attempt)];
    if (!recent(pose.miss_time, now))
        pose.misses = 0;
    if (pose.misses != maximum_count)
        ++pose.misses;
    pose.miss_time = now;
}

std::uint8_t PoseMemory::hits(std::uint8_t attempt, float now) const noexcept {
    if (restarted(observation_time, now))
        return 0;
    const auto& pose = poses[index(attempt)];
    return recent(pose.hit_time, now) ? pose.hits : 0;
}

std::uint8_t PoseMemory::misses(std::uint8_t attempt, float now) const noexcept {
    if (restarted(observation_time, now))
        return 0;
    const auto& pose = poses[index(attempt)];
    return recent(pose.miss_time, now) ? pose.misses : 0;
}

bool PoseMemory::skipped(std::uint8_t attempt, float now) const noexcept {
    return misses(attempt, now) >= skip_misses;
}

std::uint8_t PoseMemory::advance_past_skipped(std::uint8_t attempt, float now) const noexcept {
    if (restarted(observation_time, now))
        return std::uint8_t(index(attempt));
    const auto start = index(attempt);
    for (std::size_t step = 0; step != pose_count; ++step) {
        const auto candidate = std::uint8_t((start + step) % pose_count);
        if (!skipped(candidate, now))
            return candidate;
    }
    // Every pose is skipped; keep the caller's rotation instead of pinning.
    return std::uint8_t(start);
}

std::uint8_t PoseMemory::preferred_attempt(std::uint8_t attempt, float now) const noexcept {
    if (restarted(observation_time, now))
        return std::uint8_t(index(attempt));
    // Continue from the requested pose (or the next pose that is not skipped),
    // then let a recently successful pose replace it.
    auto selected = advance_past_skipped(attempt, now);
    auto selected_hits = hits(selected, now);
    for (std::size_t candidate = 0; candidate != pose_count; ++candidate) {
        const auto pose = std::uint8_t(candidate);
        if (pose == selected || skipped(pose, now))
            continue;
        const auto candidate_hits = hits(pose, now);
        if (candidate_hits > selected_hits) {
            selected = pose;
            selected_hits = candidate_hits;
        }
    }
    return selected;
}

} // namespace skeet::resolver_runtime
