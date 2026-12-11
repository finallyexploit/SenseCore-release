#pragma once
#include "skeet/anti_aim/jitter.hpp"
#include "skeet/anti_aim/body_freestanding.hpp"

namespace skeet::anti_aim {
struct AnimationYawInput {
    float duck_amount_a4, running_fraction_f8, ducking_fraction_fc;
    float speed_fraction_11c, minimum_yaw_334, maximum_yaw_338;
};
// Complete433EAEEB. Native writes maximum before reading/writing minimum.
void animation_yaw_limits(const AnimationYawInput&, float& minimum, float& maximum) noexcept;
struct BodyYawSettings {
    std::int32_t mode, jitter_mode, jitter_seed_98, static_offset_9c;
    float opposite_angle_134, jitter_maximum_144;
    std::array<float, 12> skitter;
};
struct BodyYawState {
    std::uint32_t phase_190;
    float cached_opposite_1a0, reference_yaw_258;
};
// Planar relation between the commanded body-yaw base and the anti-aim target
// publication. The native43365675 branch has no target input; the
// reconstruction derives this only from values the angle stage already owns,
// so no entity lookup or engine call is added.
struct BodyYawEnemy {
    bool valid = false;       // target current and off the base-yaw centre line
    bool defensive = false;   // standing still with the target near the base yaw
    float relative_yaw = 0.0f; // normalized(target bearing - base yaw)
};
// Regular branch of43365675 with freestanding_body_yaw disabled. Valid modes
// are1..3; the native caller excludes0. Special freestanding solves are separate.
// The enemy relation only replaces the native random sign flip / biases the
// base offset; the returned offset still goes through blend_body_yaw's clamp.
float regular_body_yaw(const BodyYawSettings&, BodyYawState&, std::int32_t frame_command,
                       std::int32_t last_command, float base_yaw, const JitterRandom&,
                       const BodyYawEnemy&);
struct BodyBlendSettings {
    float minimum_magnitude_134, maximum_magnitude_138, base_angle_13c, expanded_angle_144,
        scale_154;
};
struct BodyBlendInput {
    float offset, minimum_yaw, maximum_yaw, base_yaw, feet_yaw;
    std::int32_t choked_commands, choke_limit;
};
// Native numeric/packet blend4332E973..4332EE37, exitingbeforecommand-yaw
// normalization. The integer truncation gate intentionally treats(-1,1)as0.
void blend_body_yaw(const BodyBlendSettings&, const BodyBlendInput&, float& command_yaw,
                    std::uint8_t& send_packet) noexcept;
struct BodyYawRequest {
    bool freestanding_body_yaw;
    std::int32_t frame_command, last_command, shot_command;
    RageVector frame_origin_dc;
    float command_pitch, base_yaw, maximum_yaw;
    // Target origin already published by the command owner's target refresh
    // (globals.target.position / BodyFreestandingContext::target_origin). It is
    // copied here so the regular branch can pick an away side without touching
    // the entity list. enemy_valid is false when no current target exists.
    RageVector enemy_origin;
    bool enemy_valid, standing_still;
};
template <class Bones> struct BodyYawFreestandingBindingsFor {
    BodyFreestandingSettings settings;
    const BodyFreestandingContext& context;
    Bones& bones;
    const BodyFreestandingMath& math;
    const RageBoxClipper& clipper;
    BodyFreestandingWorkspace& workspace;
};
using BodyYawFreestandingBindings = BodyYawFreestandingBindingsFor<BodyFreestandingBones>;
using LiveBodyYawFreestandingBindings = BodyYawFreestandingBindingsFor<LiveBodyFreestandingSource>;
// Complete43365675 on native valid body modes1..3. Special bone/coverage
// solves execute before the regular branch; only actual engine calls are bound.
float solve_body_yaw(const BodyYawSettings&, BodyYawState&, const BodyYawRequest&,
                     const BodyYawFreestandingBindings&, const JitterRandom&);
float solve_body_yaw(const BodyYawSettings&, BodyYawState&, const BodyYawRequest&,
                     const LiveBodyYawFreestandingBindings&, const JitterRandom&);
void note_enemy_shot() noexcept;
void note_enemy_impact(float x, float y, float z, float max_distance_sq = 200.0f * 200.0f) noexcept;
std::uint32_t anti_bruteforce_phase() noexcept;
} // namespace skeet::anti_aim
