#include "skeet/misc/zeus.hpp"
#include "skeet/engine/interface_call.hpp"
#include "skeet/rage/targeting_commit.hpp"
#include <cstring>
#include <limits>
#include <xmmintrin.h>

namespace skeet::misc {
namespace {
template <class T> T field(const void* object, std::ptrdiff_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof value);
    return value;
}

// Native table 4346DCEC contains only tail forwards to the five actual engine
// methods at 43475B90. No client should-hit predicate replaces slot 0 here.
struct ZeusTraceFilter {
    void* const* vtable;
    std::array<std::uint32_t, 5> fields_04{};
    std::uint32_t mask = 0x4600400Bu;
    std::uint32_t exit_mask = 0x4600400Bu;
    float minimum_damage = 1.0f;

    BallisticFilter binding() noexcept {
        return {this, 0, mask, exit_mask, minimum_damage, BallisticFilterKind::supplied};
    }
};
#if defined(_M_IX86) || defined(__i386__)
static_assert(sizeof(ZeusTraceFilter) == 0x24);
static_assert(offsetof(ZeusTraceFilter, mask) == 0x18);
static_assert(offsetof(ZeusTraceFilter, minimum_damage) == 0x20);
#endif

// Always-on auto zeus extension. It reuses the same native direction loop and
// the same 4346DCEC filter, but searches the decoded item-definition-31 target
// instead of tracing along the current view direction.
constexpr std::uint16_t auto_zeus_definition = 31; // frame+0xD8 / 5C9F0FBB
// The live weapon data m_flRange (433EB28B query.range) is used whenever the
// taser is deployed. This constant only bounds the inventory switch, where the
// weapon data is not queryable yet: the CS:GO taser script range is about 180
// units, so 190 is the conservative sweep radius.
constexpr float auto_zeus_switch_radius = 190.0f;
// Middle of the requested chest/head band: origin + (0,0,48..64).
constexpr float auto_zeus_chest_offset = 52.0f;
constexpr float degrees_per_radian = 57.2957763671875f;
constexpr std::int32_t auto_zeus_select_interval = 8;
constexpr std::uint32_t visibility_mask = 0x0200400Bu; // script-visible shot mask
constexpr std::int32_t auto_zeus_minimum_damage = 110; // native 433A12BD gate
constexpr std::size_t auto_zeus_candidates = 3;

struct ZeusCandidate {
    BallisticEntity entity = 0;
    float distance = 0.0f;
    RageVector point{};
};

std::uint32_t identity(const void* object) noexcept {
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(object));
}
float square_root(float value) noexcept {
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(value)));
}
void* inventory_weapon(const ZeusBindings& bindings, void* player, std::uint16_t definition) {
    if (!bindings.entity_list)
        return nullptr;
    // CBaseCombatCharacter::m_hMyWeapons: the same 48 handles rebuy reads.
    for (std::ptrdiff_t offset = 0; offset != 0xC0; offset += 4) {
        const auto handle = field<std::uint32_t>(player, bindings.inventory + offset);
        if (handle == 0xffffffffu)
            continue;
        auto* weapon = engine::invoke<void*>(bindings.entity_list, 4, handle);
        if (weapon && field<std::uint16_t>(weapon, bindings.weapon_definition) == definition)
            return weapon;
    }
    return nullptr;
}
bool has_usable_weapon(const ZeusBindings& bindings, void* player, std::uint16_t definition) {
    // A spent taser stays in the inventory handle list; never re-select it.
    auto* weapon = inventory_weapon(bindings, player, definition);
    return weapon && field<std::int32_t>(weapon, bindings.weapon_ammunition) > 0;
}
void record_candidate(std::array<ZeusCandidate, auto_zeus_candidates>& candidates,
                      std::size_t& count, ZeusCandidate candidate) noexcept {
    if (count < candidates.size())
        ++count;
    auto slot = count - 1;
    while (slot > 0 && candidates[slot - 1].distance > candidate.distance) {
        candidates[slot] = candidates[slot - 1];
        --slot;
    }
    candidates[slot] = candidate;
}
void aim_command(client::Command& command, const RageVector& origin, const RageVector& point,
                 double (*arc_tangent2)(double, double)) noexcept {
    if (!arc_tangent2)
        return;
    const float x = point[0] - origin[0], y = point[1] - origin[1], z = point[2] - origin[2];
    const float horizontal = square_root((y * y + x * x));
    command.angles[0] =
        static_cast<float>(arc_tangent2(double(-z), double(horizontal))) * degrees_per_radian;
    command.angles[1] = static_cast<float>(arc_tangent2(double(y), double(x))) * degrees_per_radian;
    command.angles[2] = 0.0f;
}
void process_auto_zeus(ZeusState& state, const ZeusBindings& bindings,
                       const client::CommandFrame& frame, void* player, client::Command& command) {
    // Without the imported atan2 there is no proven aim direction; never fire.
    if (!player || !bindings.arc_tangent2 ||
        field<std::uint8_t>(player, bindings.player_life_state) != 0)
        return;
    auto* weapon = reinterpret_cast<void*>(std::uintptr_t(frame.weapon_address));
    const bool zeus_in_hands = weapon && frame.weapon_id_d8 == auto_zeus_definition;
    float range = auto_zeus_switch_radius;
    BallisticQuery query{};
    if (zeus_in_hands) {
        query = rage::prepare_target_bullet(weapon, bindings.weapon_definition, false);
        if (query.range > 0.0f)
            range = query.range;
    }

    const auto local = identity(player);
    std::array<ZeusCandidate, auto_zeus_candidates> candidates{};
    std::size_t count = 0;
    const auto maximum = bindings.ballistics.maximum_clients();
    for (std::int32_t index = 1; index <= maximum; ++index) {
        const auto entity = bindings.ballistics.entity(index);
        if (!entity || entity == local)
            continue;
        const auto info = bindings.ballistics.entity_info(entity);
        if (!info.virtual_278 || info.dormant || info.target_state)
            continue;
        // m_lifeState and m_bGunGameImmunity are player netvars, read only
        // after the engine player test above.
        const auto* target = reinterpret_cast<const void*>(std::uintptr_t(entity));
        if (field<std::uint8_t>(target, bindings.player_life_state) != 0 ||
            field<std::uint8_t>(target, bindings.target_immunity) != 0)
            continue;
        const RageVector point{info.origin[0], info.origin[1],
                               info.origin[2] + auto_zeus_chest_offset};
        const float x = point[0] - frame.origin_dc[0];
        const float y = point[1] - frame.origin_dc[1];
        const float z = point[2] - frame.origin_dc[2];
        const float distance = square_root((y * y + x * x) + z * z);
        if (!(distance <= range))
            continue;
        if (!ballistic_enemy(bindings.ballistics, local, entity))
            continue;
        record_candidate(candidates, count, {entity, distance, point});
    }
    if (!count)
        return;

    if (zeus_in_hands) {
        // Same concrete direction owner 43364CEC and base filter semantics as
        // the native body below; only the direction now points at the target.
        ZeusTraceFilter native_filter{bindings.trace_filter_vtable};
        const auto filter = native_filter.binding();
        for (std::size_t ordinal = 0; ordinal < count; ++ordinal) {
            const auto& candidate = candidates[ordinal];
            const float x = candidate.point[0] - frame.origin_dc[0];
            const float y = candidate.point[1] - frame.origin_dc[1];
            const float z = candidate.point[2] - frame.origin_dc[2];
            const float inverse = 1.0f / (square_root((y * y + x * x) + z * z) +
                                          std::numeric_limits<float>::epsilon());
            const RageVector direction{x * inverse, y * inverse, z * inverse};
            const auto result = rage::trace_target_direction(
                bindings.ballistics, local, frame.origin_dc, direction, filter, query);
            // The first bullet hit must be the candidate itself: another player
            // or a wall in front of the chest cancels the shot.
            if (result == 0 ||
                _mm_cvttss_si32(_mm_set_ss(query.damage)) < auto_zeus_minimum_damage ||
                query.trace.entity != candidate.entity)
                continue;
            aim_command(command, frame.origin_dc, candidate.point, bindings.arc_tangent2);
            // 0x400 is the native firing-ready bit; never queue attack earlier.
            if ((frame.flags & 0x400u) && !(command.movement.buttons & 1u))
                command.movement.buttons |= 1u;
            return;
        }
        return;
    }

    // Taser is not deployed. Switch only to an already-owned taser and only when
    // the chest line has no player or wall in front of it. Never hijack a
    // command whose current weapon is ready to fire: the ragebot owns those, and
    // repeated selection here cancels real shots.
    if (frame.flags & 0x400u)
        return;
    if (!has_usable_weapon(bindings, player, auto_zeus_definition))
        return;
    if (command.weapon_select != 0 ||
        (state.auto_zeus.last_select_command >= 0 &&
         command.number - state.auto_zeus.last_select_command < auto_zeus_select_interval))
        return;
    for (std::size_t ordinal = 0; ordinal < count; ++ordinal) {
        const auto& candidate = candidates[ordinal];
        const RageVector delta{candidate.point[0] - frame.origin_dc[0],
                               candidate.point[1] - frame.origin_dc[1],
                               candidate.point[2] - frame.origin_dc[2]};
        BallisticTrace trace;
        bindings.ballistics.trace_ray({BallisticRay{frame.origin_dc, delta, true}, visibility_mask,
                                       BallisticFilterKind::skip_source, nullptr, local, 0},
                                      trace);
        if (trace.entity != candidate.entity)
            continue;
        command.weapon_select = auto_zeus_definition;
        state.auto_zeus.last_select_command = command.number;
        return;
    }
}
} // namespace

void bind_zeus_configuration(ZeusState& state, ConfigLink& descriptors) noexcept {
    const auto* descriptor = static_cast<BooleanConfig*>(find_config(descriptors, 0x23060EC5u));
    state.rage_enabled = &descriptor->value;
}

void process_zeus(ZeusState& state, const ZeusConfig& config, const ZeusBindings& bindings,
                  const client::CommandFrame& frame, void* player, client::Command& command) {
    // Always-on extensions own the command while they react; otherwise the
    // reconstructed native Zeusbot below keeps its original behavior.
    if (process_auto_smoke(state.auto_smoke, bindings, frame, player, command))
        return;
    process_auto_zeus(state, bindings, frame, player, command);

    if (!config.enabled.value || *state.rage_enabled != 0 || frame.weapon_id_d8 != 31 ||
        !(frame.flags & 0x400u) || (command.movement.buttons & 1u))
        return;

    auto* weapon = reinterpret_cast<void*>(std::uintptr_t(frame.weapon_address));
    auto query = rage::prepare_target_bullet(weapon, bindings.weapon_definition, false);
    ZeusTraceFilter native_filter{bindings.trace_filter_vtable};
    const auto filter = native_filter.binding();
    const auto direction = field<RageVector>(&frame, 0x174);
    const auto source = static_cast<BallisticEntity>(reinterpret_cast<std::uintptr_t>(player));
    const auto result = rage::trace_target_direction(bindings.ballistics, source, frame.origin_dc,
                                                     direction, filter, query);
    if (result == 0 || _mm_cvttss_si32(_mm_set_ss(query.damage)) < 110)
        return;

    // A nonzero 43364CEC return already guarantees a nonnull hit entity.
    // Native's contradictory-null arm is the overlapped null-write trap at
    // 433A13A5; it is not an alternate no-target decision.
    const auto* target = reinterpret_cast<const void*>(std::uintptr_t(query.trace.entity));
    if (field<std::uint8_t>(target, bindings.target_immunity) == 0)
        command.movement.buttons |= 1u;
}

} // namespace skeet::misc
