#pragma once
#include <array>
#include <cstdint>

namespace skeet::client {
struct PlayerState;
}
namespace skeet::lagcomp {
struct LagRecord;
}

namespace skeet::diagnostics {
// Source-owned development probe. It records what the resolver, the lag
// compensation history and the local anti-aim actually decided, so the next
// tuning pass can be based on captured data instead of guesses.
// Output: sensecore_probe.txt next to the game executable (append, rotated at
// 64 MiB). Rows: A (local AA command), E (enemy lag record), D (resolver
// decision), M/H (shot outcome), G (damage received by the local player).
void note_aa_command(std::int32_t command_number, std::uint8_t send_packet,
                     std::int32_t choked_commands, float yaw, float pitch, float roll,
                     float feet_yaw, float animation_minimum_yaw, float animation_maximum_yaw,
                     float speed_fraction, float duck_amount, std::int32_t yaw_mode,
                     std::int32_t body_yaw_mode, std::int32_t jitter_mode,
                     std::int32_t jitter_offset, std::int32_t extended_yaw,
                     std::uint32_t phase) noexcept;
void note_enemy_record(std::int32_t index, client::PlayerState& owner) noexcept;
void note_resolver(std::int32_t index, float reference_yaw, float animation_yaw,
                   float maximum_yaw, std::uint8_t previous_mode, std::uint8_t mode,
                   std::uint8_t attempt, std::uint8_t status, std::uint32_t flags,
                   const std::array<std::uint8_t, 4>& slots, float capture_field_180,
                   float probe_time, std::int32_t probe_count) noexcept;
void note_shot(char kind, std::int32_t target, std::uint32_t tick, std::int32_t hitgroup,
               std::int32_t damage, std::uint32_t reason,
               const lagcomp::LagRecord& record) noexcept;
// Rage firing-gate trace. stage: 1 record validation, 2 missing target, 3 spread
// build, 4 final hitchance. reason is stage-specific (bit mask for stage 1,
// accepted flag for stage 4).
void note_rage_gate(std::int32_t stage, std::int32_t reason, float chance,
                    float minimum_chance, std::int32_t damage, std::int32_t minimum_damage,
                    std::int32_t hitgroup, std::uint32_t record_flags,
                    std::uint32_t frame_flags, std::int32_t weapon_id) noexcept;
void note_received_hit(std::int32_t attacker, std::int32_t hitgroup,
                       std::int32_t damage) noexcept;
void flush() noexcept;
} // namespace skeet::diagnostics
