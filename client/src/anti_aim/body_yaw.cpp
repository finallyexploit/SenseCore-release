#include "skeet/anti_aim/body_yaw.hpp"
#include "skeet/movement/steering_math.hpp"
#include <atomic>
#include <bit>
#include <cmath>
#include <immintrin.h>

namespace skeet::anti_aim {
namespace {
std::atomic<std::uint32_t> g_anti_bruteforce_shots{0};
std::atomic<bool> g_has_local_origin{false};
std::atomic<float> g_local_origin_x{0.0f};
std::atomic<float> g_local_origin_y{0.0f};
std::atomic<float> g_local_origin_z{0.0f};
float phase_unit(std::uint32_t phase) noexcept {
    std::uint32_t x = phase * 0x9E3779B9u + 0x85EBCA6Bu;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    x ^= (x >> 16);
    return static_cast<float>(x & 0x00FFFFFFu) * (1.0f / 16777215.0f);
}
float negate(float value) noexcept {
    return std::bit_cast<float>(std::bit_cast<std::uint32_t>(value) ^ 0x80000000u);
}
float clamp_unit(float value) noexcept {
    return _mm_cvtss_f32(
        _mm_min_ss(_mm_max_ss(_mm_set_ss(value), _mm_setzero_ps()), _mm_set_ss(1.0f)));
}
float clamp(float value, float lower, float upper) noexcept {
    return _mm_cvtss_f32(
        _mm_min_ss(_mm_max_ss(_mm_set_ss(value), _mm_set_ss(lower)), _mm_set_ss(upper)));
}
float absolute(float value) noexcept {
    return std::bit_cast<float>(std::bit_cast<std::uint32_t>(value) & 0x7FFFFFFFu);
}
float normalized(float value) noexcept {
    if (std::isnan(value))
        return 0.0f;
    if (absolute(value) > 180.0f) {
        const auto correction = round_movement_step(absolute(value / 360.0f)) * 360.0f;
        if (value < 0.0f)
            value += correction;
        else
            value -= correction;
    }
    return value;
}
float angle_difference(float destination, float source) noexcept {
    auto delta = static_cast<float>(std::fmod(static_cast<double>(destination - source), 360.0));
    if (destination > source) {
        if (delta >= 180.0f)
            delta -= 360.0f;
    } else if (delta <= -180.0f)
        delta += 360.0f;
    return delta;
}
}
void animation_yaw_limits(const AnimationYawInput& input, float& minimum, float& maximum) noexcept {
    auto modifier = (input.speed_fraction_11c * std::bit_cast<float>(0xBE99999Au) -
                     std::bit_cast<float>(0x3E4CCCCDu)) *
                        clamp_unit(input.running_fraction_f8) +
                    1.0f;
    if (input.duck_amount_a4 > 0.0f) {
        const auto blend = input.duck_amount_a4 * clamp_unit(input.ducking_fraction_fc);
        modifier += blend * (0.5f - modifier);
    }
    maximum = input.maximum_yaw_338 * modifier;
    minimum = input.minimum_yaw_334 * modifier;
}
float regular_body_yaw(const BodyYawSettings& settings, BodyYawState& state,
                       std::int32_t frame_command, std::int32_t last_command, float base_yaw,
                       const JitterRandom& random, const BodyYawEnemy& enemy) {
    const bool opposite =
        (last_command == frame_command && (settings.mode != 3 || settings.static_offset_9c != 0)) ||
        settings.mode == 1;
    if (opposite) {
        auto delta = static_cast<float>(
            std::fmod(static_cast<double>(base_yaw - state.reference_yaw_258), 360.0));
        if (base_yaw > state.reference_yaw_258) {
            if (delta >= 180.0f)
                delta -= 360.0f;
        } else if (delta <= -180.0f)
            delta += 360.0f;
        const auto absolute_delta =
            std::bit_cast<float>(std::bit_cast<std::uint32_t>(delta) & 0x7FFFFFFFu);
        if (absolute_delta > 5.0f) {
            float opposite = settings.opposite_angle_134;
            if (random.seed && random.range) {
                // Randomise the desync magnitude as well as the sign so an
                // enemy resolver cannot lock onto a fixed 58 degree offset.
                random.seed(random.context, static_cast<std::int32_t>(state.phase_190));
                opposite *= random.range(random.context, 0.88f, 1.0f);
            }
            state.cached_opposite_1a0 = delta > 0.0f ? negate(opposite) : opposite;
            // Defensive anti-aim: while standing still with a target inside the
            // view cone, replace the native turn-direction sign with the side
            // that moves the chest away from the enemy's eye line. The native
            // sign otherwise stays intact so the animstate clamp does not
            // regress on genuine turning ticks.
            if (enemy.defensive)
                state.cached_opposite_1a0 = enemy.relative_yaw > 0.0f
                                                ? absolute(state.cached_opposite_1a0)
                                                : negate(absolute(state.cached_opposite_1a0));
        } else {
            // Anti-resolver: a cached opposite sign is a constant body offset
            // that enemy resolvers learn. With a current target, keep the chest
            // on the far side of the enemy instead; otherwise fall back to the
            // native flip on part of the stable ticks. blend_body_yaw targets
            // feet yaw = base - offset, so a positive cached value turns the
            // chest right: an enemy left of the base yaw (positive relative
            // yaw) must get a positive offset to be hidden from.
            if (enemy.valid) {
                const auto magnitude = absolute(state.cached_opposite_1a0);
                state.cached_opposite_1a0 =
                    enemy.relative_yaw > 0.0f ? magnitude : negate(magnitude);
            } else if (random.seed && random.range) {
                random.seed(random.context, static_cast<std::int32_t>(state.phase_190));
                if (random.range(random.context, 0.0f, 1.0f) < 0.4f)
                    state.cached_opposite_1a0 = negate(state.cached_opposite_1a0);
            }
        }
        // Random body-yaw base: the cached opposite only randomises sign and a
        // 0.88..1.0 magnitude, so the base pose repeats between flips. Resample
        // the magnitude per command around the configured body-yaw target.
        // blend_body_yaw feeds the amplitude through a linear interpolation of
        // its expanded angle, whose lower end is exactly this opposite angle:
        // values below it collapse to the fixed base angle, values above it
        // push the commanded yaw (and therefore the server-side body yaw)
        // further, exactly like the native jitter modes do with their much
        // larger offsets. The outward bound stays small and passes through the
        // existing blend clamp/normalization, so the pipeline is unchanged.
        const auto limit = absolute(settings.opposite_angle_134);
        auto result = state.cached_opposite_1a0;
        if (random.seed && random.range && limit > 0.0f && absolute(result) > 0.0f) {
            const auto span = limit * (enemy.defensive ? 0.1f : 0.2f);
            random.seed(random.context, frame_command);
            const auto magnitude =
                clamp(absolute(result) + random.range(random.context, 0.0f, span),
                      limit, limit * 1.25f);
            result = result > 0.0f ? magnitude : negate(magnitude);
        }
        return result;
    }
    if (settings.mode == 3)
        return _mm_cvtss_f32(_mm_cvtsi32_ss(_mm_setzero_ps(), settings.static_offset_9c));
    if (settings.jitter_mode == 4)
        return settings.skitter[state.phase_190 % 12u] * settings.opposite_angle_134;
    if (settings.jitter_mode == 5) {
        // "Random skitter" yaw jitter: match it on the body counter-rotation,
        // otherwise the fixed twelve-step pattern is still observable through
        // the body yaw even though the commanded yaw is randomised. Sign and
        // magnitude are resampled per command; the step shape stays native.
        const auto shape = settings.skitter[state.phase_190 % 12u] * settings.opposite_angle_134;
        if (!random.seed || !random.range)
            return shape;
        random.seed(random.context, frame_command);
        return random.range(random.context, 0.0f, 1.0f) < 0.5f ? negate(shape) : shape;
    }
    float first, second;
    const float max_yaw = absolute(settings.jitter_maximum_144);
    const float scale = 0.75f + 0.25f * phase_unit(state.phase_190);
    const bool use_second = ((state.phase_190 ^ (state.phase_190 >> 2)) & 1u) != 0u;
    if (settings.jitter_seed_98 == -180) {
        first = negate(max_yaw * scale);
        second = negate(max_yaw * (0.75f + 0.25f * phase_unit(state.phase_190 ^ 0x55555555u)));
    } else if (settings.jitter_seed_98 == 0) {
        first = negate(max_yaw * scale);
        second = max_yaw * scale;
    } else if (settings.jitter_seed_98 == 180) {
        first = max_yaw * (0.75f + 0.25f * phase_unit(state.phase_190 ^ 0x55555555u));
        second = max_yaw * scale;
    } else {
        random.seed(random.context, settings.jitter_seed_98);
        first = random.range(random.context, negate(settings.jitter_maximum_144), -1.0f);
        second = random.range(random.context, 1.0f, settings.jitter_maximum_144);
    }
    return use_second ? second : first;
}
void blend_body_yaw(const BodyBlendSettings& settings, const BodyBlendInput& input,
                    float& command_yaw, std::uint8_t& send_packet) noexcept {
    const auto desired = clamp(input.offset, input.minimum_yaw, input.maximum_yaw);
    const auto goal = input.base_yaw - desired;
    auto delta = angle_difference(goal, input.feet_yaw);
    if (_mm_cvttss_si32(_mm_set_ss(input.offset)) != 0) {
        const auto direction = normalized(input.base_yaw - input.feet_yaw);
        if (!send_packet && input.choked_commands < input.choke_limit) {
            const auto amplitude = clamp(absolute(input.offset), settings.minimum_magnitude_134,
                                         settings.maximum_magnitude_138);
            auto expanded = settings.scale_154 * input.maximum_yaw + settings.expanded_angle_144;
            if (settings.minimum_magnitude_134 == settings.maximum_magnitude_138) {
                if (amplitude < settings.maximum_magnitude_138)
                    expanded = settings.base_angle_13c;
            } else
                expanded = ((expanded - settings.base_angle_13c) *
                            (amplitude - settings.minimum_magnitude_134)) /
                               (settings.maximum_magnitude_138 - settings.minimum_magnitude_134) +
                           settings.base_angle_13c;
            if (input.offset > 0.0f) {
                command_yaw = input.base_yaw - settings.base_angle_13c;
                if (direction > 0.0f)
                    command_yaw = input.base_yaw - expanded;
            } else {
                command_yaw = input.base_yaw + settings.base_angle_13c;
                if (direction < 0.0f)
                    command_yaw = expanded + input.base_yaw;
            }
        } else if (input.offset > 0.0f) {
            if (direction < 0.0f && input.choked_commands < input.choke_limit) {
                command_yaw = input.base_yaw - settings.base_angle_13c;
                send_packet = 0;
            }
        } else if (direction > 0.0f && input.choked_commands < input.choke_limit) {
            command_yaw = settings.base_angle_13c + input.base_yaw;
            send_packet = 0;
        }
        return;
    }
    if (!(absolute(delta) >= 5.0f) || input.choked_commands >= input.choke_limit) {
        if (!send_packet)
            command_yaw = goal;
        return;
    }
    send_packet = 0;
    if (delta > 0.0f)
        delta += input.maximum_yaw;
    else
        delta -= input.maximum_yaw;
    if (absolute(delta) <= settings.maximum_magnitude_138)
        command_yaw = input.feet_yaw + delta;
    else {
        const auto width = settings.expanded_angle_144 - input.maximum_yaw;
        const auto plus = width + input.feet_yaw;
        const auto minus = input.feet_yaw - width;
        const auto positive =
            clamp(angle_difference(input.base_yaw, plus), input.minimum_yaw, input.maximum_yaw);
        const auto negative =
            clamp(angle_difference(input.base_yaw, minus), input.minimum_yaw, input.maximum_yaw);
        if (absolute(positive - desired) > absolute(negative - desired))
            command_yaw = input.feet_yaw - settings.expanded_angle_144;
        else
            command_yaw = input.feet_yaw + settings.expanded_angle_144;
    }
}
template <class Special>
float solve_body(const BodyYawSettings& settings, BodyYawState& state,
                 const BodyYawRequest& request, const Special& special,
                 const JitterRandom& random) {
    float result = 0.0f;
    if (request.freestanding_body_yaw && request.last_command != request.frame_command &&
        solve_covered_body_freestanding(special.settings, request.frame_origin_dc, special.context,
                                        special.bones, request.command_pitch, request.base_yaw,
                                        request.maximum_yaw, result, special.math, special.clipper,
                                        special.workspace))
        return result;
    if (request.freestanding_body_yaw && request.last_command == request.frame_command &&
        request.shot_command == request.frame_command &&
        solve_animation_body_freestanding(request.frame_origin_dc, special.context, special.bones,
                                          request.maximum_yaw, result, special.math,
                                          special.workspace))
        return result;
    // Planar relation to the already-published target: the bearing from the
    // local firing origin to the target origin, reduced against the commanded
    // body-yaw base. No entity lookup or engine call is added; a centred target
    // (or no target) leaves the native sign logic in place.
    g_local_origin_x.store(request.frame_origin_dc[0], std::memory_order_relaxed);
    g_local_origin_y.store(request.frame_origin_dc[1], std::memory_order_relaxed);
    g_local_origin_z.store(request.frame_origin_dc[2], std::memory_order_relaxed);
    g_has_local_origin.store(true, std::memory_order_relaxed);
    BodyYawEnemy enemy{};
    if (request.enemy_valid) {
        const auto dx = request.enemy_origin[0] - request.frame_origin_dc[0];
        const auto dy = request.enemy_origin[1] - request.frame_origin_dc[1];
        if (dx * dx + dy * dy > 1.0f) {
            const auto bearing =
                static_cast<float>(std::atan2(static_cast<double>(dy), static_cast<double>(dx))) *
                57.2957763671875f;
            const auto relative = angle_difference(bearing, request.base_yaw);
            const auto magnitude = absolute(relative);
            enemy.relative_yaw = relative;
            enemy.valid = magnitude > 2.0f && absolute(180.0f - magnitude) > 10.0f;
            enemy.defensive = enemy.valid && request.standing_still && magnitude < 30.0f;
        }
    }
    float yaw_offset = regular_body_yaw(settings, state, request.frame_command, request.last_command,
                                        request.base_yaw, random, enemy);
    if (anti_bruteforce_phase() & 1u)
        yaw_offset = negate(yaw_offset);
    return yaw_offset;
}
void note_enemy_shot() noexcept {
    g_anti_bruteforce_shots.fetch_add(1u, std::memory_order_relaxed);
}
void note_enemy_impact(float x, float y, float z, float max_distance_sq) noexcept {
    if (!g_has_local_origin.load(std::memory_order_relaxed))
        return;
    const float dx = x - g_local_origin_x.load(std::memory_order_relaxed);
    const float dy = y - g_local_origin_y.load(std::memory_order_relaxed);
    const float dz = z - g_local_origin_z.load(std::memory_order_relaxed);
    if ((dx * dx + dy * dy + dz * dz) <= max_distance_sq)
        note_enemy_shot();
}
std::uint32_t anti_bruteforce_phase() noexcept {
    return g_anti_bruteforce_shots.load(std::memory_order_relaxed);
}
float solve_body_yaw(const BodyYawSettings& settings, BodyYawState& state,
                     const BodyYawRequest& request, const BodyYawFreestandingBindings& special,
                     const JitterRandom& random) {
    return solve_body(settings, state, request, special, random);
}
float solve_body_yaw(const BodyYawSettings& settings, BodyYawState& state,
                     const BodyYawRequest& request, const LiveBodyYawFreestandingBindings& special,
                     const JitterRandom& random) {
    return solve_body(settings, state, request, special, random);
}
} // namespace skeet::anti_aim
