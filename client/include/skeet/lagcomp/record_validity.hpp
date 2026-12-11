#pragma once
#include "skeet/lagcomp/history.hpp"
#include "skeet/resolver_runtime/build_validation.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace skeet::lagcomp {
// Output-flag bits published by the lag-compensation selection helpers through
// the caller-owned uint32_t output_flags. 10h/20h/40h keep their recovered
// native meanings (interpolated, extrapolated, alternative poses). 100h is our
// own marker: lag compensation is broken across this record, so the pose was
// held at the pre-gap side instead of being interpolated across the hole.
inline constexpr std::uint32_t history_output_interpolated = 0x10U;
inline constexpr std::uint32_t history_output_extrapolated = 0x20U;
inline constexpr std::uint32_t history_output_alternatives = 0x40U;
inline constexpr std::uint32_t history_output_break_lc = 0x100U;

// Strict tick order used by every history scan. Duplicate, rewound and
// non-monotonic records must never be selected, interpolated or scanned.
inline bool record_tick_newer(const LagRecord& newer, const LagRecord& older) noexcept {
    return newer.header.simulation_tick > older.header.simulation_tick;
}
inline std::int32_t record_tick_gap(const LagRecord& newer, const LagRecord& older) noexcept {
    return newer.header.simulation_tick - older.header.simulation_tick;
}
// The server unlag limit: native global 43468230 (sv_maxunlag, milliseconds).
inline double maximum_unlag_seconds(const HistoryTickTiming& input) noexcept {
    return double(resolve_history_tick_timing(input).maximum_unlag_ms) * 0.001;
}
// True when the record's simulation time is newer than the local server clock
// plus one update. Such a record can lead the clock right after a packet burst;
// it is merely skipped by the scan, it does not invalidate older samples.
inline bool record_ahead_of_unlag_window(const LagRecord& record,
                                         const HistoryTickTiming& input) noexcept {
    const auto timing = resolve_history_tick_timing(input);
    if (!(timing.interval > 0.0f) || !std::isfinite(timing.interval) ||
        !std::isfinite(timing.current_time) || timing.maximum_unlag_ms < 0)
        return false;
    const auto clock_tick = std::int64_t(timing.tick_d4) + timing.tick_18c;
    const double clock = double(clock_tick) * timing.interval;
    const double sample = double(record.header.simulation_tick) * timing.interval;
    return sample > clock + timing.interval;
}
// Records outside [server clock - max unlag, server clock + one update] are too
// old (or too far ahead) to be selected, interpolated or scanned by the
// lag-compensation history. This is the sv_maxunlag window used by the native
// timestamp validation, without its geometry requirement.
inline bool record_inside_unlag_window(const LagRecord& record,
                                       const HistoryTickTiming& input) noexcept {
    const auto timing = resolve_history_tick_timing(input);
    if (!(timing.interval > 0.0f) || !std::isfinite(timing.interval) ||
        !std::isfinite(timing.current_time) || timing.maximum_unlag_ms < 0)
        return false;
    const double maximum = double(timing.maximum_unlag_ms) * 0.001;
    const auto clock_tick = std::int64_t(timing.tick_d4) + timing.tick_18c;
    const double clock = double(clock_tick) * timing.interval;
    const double sample = double(record.header.simulation_tick) * timing.interval;
    return sample >= clock - maximum && sample <= clock + timing.interval;
}
// Per-age validity for history scans: the record must be strictly older than
// its newer neighbour (duplicates and rewound simulation ticks are never
// valid), keep a finite origin/velocity and stay inside the server unlag
// window. Geometry is validated separately so a record whose deferred matrices
// are still being built is not rejected by the timestamp filter.
bool history_record_valid(const RecordRing&, std::uint32_t age,
                          const HistoryTickTiming&) noexcept;
// Number of leading (newest first) ages that satisfy history_record_valid.
// A scan stops here: an invalid sample also invalidates everything older.
std::uint32_t history_valid_prefix(const RecordRing&, const HistoryTickTiming&) noexcept;
// Newest record usable by a scan, or nullptr when the newest sample is invalid.
const LagRecord* history_newest_valid_record(const RecordRing&,
                                             const HistoryTickTiming&) noexcept;
struct HistoryBreakLagCompensation {
    bool broken = false;
    std::int32_t gap_ticks = 0;
    float gap_seconds = 0;
    // Ages of the two valid records that straddle the gap (newer first).
    std::uint32_t newer_age = 0, older_age = 0;
};
// Break-LC probe for the newest valid pair. A simulation-tick gap larger than
// one update (choke, double-tap, flick, teleport) means the server never sent
// the poses in between; anything derived there must be extrapolated, never
// interpolated.
HistoryBreakLagCompensation detect_broken_lag_compensation(const RecordRing&,
                                                           const HistoryTickTiming&) noexcept;

inline bool record_geometry_valid(const LagRecord& record) noexcept {
    if (!(record.header.flags & 4u) || !std::isfinite(record.header.animation_yaw) ||
        !std::isfinite(record.header.duck_amount) ||
        !resolver_runtime::complete_hitbox_matrices(19, record.matrices))
        return false;
    if (record.header.flags & 0x80u)
        for (const auto& alternative : record.alternatives)
            if (!resolver_runtime::complete_hitbox_matrices(19, alternative.matrices))
                return false;
    return true;
}
inline bool record_time_valid(const LagRecord& record, const HistoryTickTiming& input) noexcept {
    const auto timing = resolve_history_tick_timing(input);
    if (!(record.header.flags & 4u) || !(timing.interval > 0.0f) ||
        !std::isfinite(timing.interval) || !std::isfinite(timing.current_time) ||
        !std::isfinite(timing.latency_198) || !std::isfinite(timing.interpolation) ||
        timing.maximum_unlag_ms < 0)
        return false;
    for (float value : record.header.origin)
        if (!std::isfinite(value))
            return false;
    for (float value : record.header.velocity)
        if (!std::isfinite(value))
            return false;
    const double maximum = double(timing.maximum_unlag_ms) * 0.001;
    const double correction =
        std::clamp(double(timing.latency_198) + timing.interpolation, 0.0, maximum);
    const double sample = double(record.header.simulation_tick) * timing.interval;
    if (std::fabs((double(timing.current_time) - sample) - correction) > 0.2)
        return false;
    const auto clock_tick = std::int64_t(timing.tick_d4) + timing.tick_18c;
    const double clock = double(clock_tick) * timing.interval;
    // Keep fractional seconds. Truncating this clock to whole seconds admits
    // up to almost one extra second of history near a second boundary.
    return sample >= clock - maximum && sample <= clock + timing.interval;
}
inline bool record_precedes_discontinuity(const RecordRing& history, std::int32_t tick) noexcept {
    if (history.count > history.records.size())
        return true;
    for (std::uint32_t age = 1; age < history.count; ++age) {
        const auto& newer = history.at(age - 1).header;
        const auto& older = history.at(age).header;
        if (newer.simulation_tick <= older.simulation_tick)
            return true;
        if (tick >= newer.simulation_tick)
            break;
        if (newer.flags & 0x200u)
            return true;
        float squared = 0.0f;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const auto delta = newer.origin[axis] - older.origin[axis];
            squared += delta * delta;
        }
        if (!std::isfinite(squared) || squared > 4096.0f)
            return true;
    }
    return false;
}
} // namespace skeet::lagcomp
