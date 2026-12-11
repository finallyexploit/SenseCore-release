#include "skeet/misc/auto_smoke.hpp"
#include "skeet/engine/interface_call.hpp"
#include "skeet/esp/grenade_engine.hpp"
#include "skeet/esp/grenade_warning_owner.hpp"
#include "skeet/misc/zeus.hpp"
#include <cstring>
#include <xmmintrin.h>

namespace skeet::misc {
namespace {
template <class T> T field(const void* object, std::ptrdiff_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof value);
    return value;
}
std::uint32_t identity(const void* object) noexcept {
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(object));
}
// CBaseCSGrenade netvar definition of the smoke grenade.
constexpr std::uint16_t smoke_definition = static_cast<std::uint16_t>(esp::GrenadeKind::smoke);
// GrenadeWarningOwner fire policy 4331E7F5: an active fire cell within150
// units of the local origin burns the local player, so that is the rescue
// radius sampled below. 22500.0f is the native squared comparison.
constexpr float burn_radius_squared = 22500.0f;
// Same smoke-clearance query the existing warning owner uses for type1 fires:
// spatial-partition radius166 and mask0x80, then the native overlap predicate.
constexpr float smoke_clear_radius = 166.0f;
constexpr std::uint32_t smoke_search_mask = 0x80u;
// One request per ten commands is enough for the server to finish the switch.
constexpr std::int32_t select_interval = 10;
// At most one throw per thirty commands per C_Inferno (0.5s at 60Hz).
constexpr std::int32_t throw_interval = 30;
constexpr float degrees_per_radian = 57.2957763671875f;
// Index 65 is the first non-player ordinals the native inferno collector
// starts from (4336DC18..DD78); the high-water mark is entity-list +0x24.
constexpr std::int32_t first_world_entity = 65;

float squared_length(float x, float y, float z) noexcept {
    return (y * y + x * x) + z * z;
}
float square_root(float value) noexcept {
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(value)));
}
bool has_inventory_item(const ZeusBindings& bindings, void* player, std::uint16_t definition) {
    if (!bindings.entity_list)
        return false;
    // CBaseCombatCharacter::m_hMyWeapons: the same 48 handles rebuy/anti-aim read.
    for (std::ptrdiff_t offset = 0; offset != 0xC0; offset += 4) {
        const auto handle = field<std::uint32_t>(player, bindings.inventory + offset);
        if (handle == 0xffffffffu)
            continue;
        auto* weapon = engine::invoke<void*>(bindings.entity_list, 4, handle);
        if (weapon && field<std::uint16_t>(weapon, bindings.weapon_definition) == definition)
            return true;
    }
    return false;
}
bool throw_ready(const ZeusBindings& bindings, void* weapon) noexcept {
    // CBaseCSGrenade netvars: no redraw, no held/pulled pin, no throw in flight.
    return weapon && field<std::uint8_t>(weapon, bindings.grenade_redraw) == 0 &&
           field<std::uint8_t>(weapon, bindings.grenade_pin_pulled) == 0 &&
           field<float>(weapon, bindings.grenade_throw_time) == 0.0f;
}
void aim_at(client::Command& command, const std::array<float, 3>& origin,
            const std::array<float, 3>& point, double (*arc_tangent2)(double, double)) noexcept {
    if (!arc_tangent2)
        return;
    const float x = point[0] - origin[0], y = point[1] - origin[1], z = point[2] - origin[2];
    const float horizontal = square_root((y * y + x * x));
    command.angles[0] =
        static_cast<float>(arc_tangent2(double(-z), double(horizontal))) * degrees_per_radian;
    command.angles[1] = static_cast<float>(arc_tangent2(double(y), double(x))) * degrees_per_radian;
    command.angles[2] = 0.0f;
}
bool enemy_fire(const ZeusBindings& bindings, BallisticEntity local, std::uint32_t owner_handle) {
    // An unresolvable owner cannot be proven friendly, so protect the player.
    if (owner_handle == 0xffffffffu)
        return true;
    const auto thrower = bindings.grenades->entity_for_handle(owner_handle);
    if (!thrower)
        return true;
    if (!bindings.ballistics.entity_info(thrower).virtual_278)
        return true;
    return ballistic_enemy(bindings.ballistics, local, thrower);
}
bool find_burn_point(const ZeusBindings& bindings, void* player, std::array<float, 3>& point,
                     std::uint32_t& inferno) {
    if (!bindings.grenades)
        return false;
    auto& grenades = *bindings.grenades;
    const auto& engine_bindings = grenades.bindings();
    if (!engine_bindings.entity_list || !engine_bindings.inferno_class)
        return false;
    const auto local = identity(player);
    const auto local_info = bindings.ballistics.entity_info(local);
    if (!local_info.virtual_278)
        return false;
    const auto local_origin = local_info.origin;
    const auto last = field<std::int32_t>(engine_bindings.entity_list, 0x24);
    if (last < first_world_entity)
        return false;
    float nearest = burn_radius_squared;
    bool found = false;
    for (std::int32_t index = first_world_entity; index <= last; ++index) {
        auto* entity = grenades.by_index(index);
        if (!entity || grenades.client_class(entity) != engine_bindings.inferno_class)
            continue;
        esp::GrenadeWarningSnapshot snapshot;
        if (!grenades.snapshot_for_index(std::uint32_t(index), snapshot))
            continue;
        if (!enemy_fire(bindings, local, snapshot.owner_handle))
            continue;
        // Native type2 policy keeps the nearest active cell of the fire.
        for (const auto& cell : snapshot.fire_cells) {
            const auto distance = squared_length(cell.x - local_origin[0], cell.y - local_origin[1],
                                                 cell.z - local_origin[2]);
            if (!(distance < nearest))
                continue;
            nearest = distance;
            point = {cell.x, cell.y, cell.z};
            inferno = snapshot.identity;
            found = true;
        }
    }
    return found;
}
bool smoke_suppresses(const ZeusBindings& bindings, const std::array<float, 3>& point) {
    if (!bindings.grenades || !bindings.grenades->bindings().spatial_partition)
        return false;
    // Same native smoke clearance test used for warning type1 at4333B6DC.
    for (const auto& smoke : bindings.grenades->partition_entities(
             {point[0], point[1], point[2]}, smoke_clear_radius, smoke_search_mask, false)) {
        if (!smoke.resolved || !smoke.base_entity_present || !smoke.smoke_active)
            continue;
        if (esp::grenade_warning_smoke_overlap({point[0], point[1], point[2]}, smoke.origin))
            return true;
    }
    return false;
}
} // namespace

bool process_auto_smoke(AutoSmokeState& state, const ZeusBindings& bindings,
                        const client::CommandFrame& frame, void* player, client::Command& command) {
    if (!player || !bindings.grenades || !bindings.arc_tangent2)
        return false;
    if (field<std::uint8_t>(player, bindings.player_life_state) != 0)
        return false;
    // The frame's active weapon is the same entity the grenade owner fires.
    auto* weapon = reinterpret_cast<void*>(std::uintptr_t(frame.weapon_address));
    const bool smoke_in_hands = weapon && frame.weapon_id_d8 == smoke_definition;

    if (state.windup_command >= 0) {
        if (command.number <= state.windup_command) {
            if (smoke_in_hands)
                command.movement.buttons |= 1u;
            return true;
        }
        // Release on the next generated command. The aim is repeated so the
        // throw direction still matches the fire cell at the release command.
        if (smoke_in_hands) {
            aim_at(command, frame.origin_dc, state.pending_point, bindings.arc_tangent2);
            command.movement.buttons &= ~1u;
            state.last_throw_command = command.number;
            state.suppressed_inferno = state.pending_inferno;
            state.suppressed_until_command = command.number + throw_interval;
        }
        state.windup_command = -1;
        state.pending_inferno = 0;
        return smoke_in_hands;
    }

    const bool has_smoke = smoke_in_hands || has_inventory_item(bindings, player, smoke_definition);
    if (!has_smoke)
        return false;
    // The world scan below walks every non-player entity and reads its fire
    // cells, which is too heavy for every command once double tap generates
    // several commands per tick. Four commands still react within a few frames.
    if (state.last_scan_command >= 0 && command.number - state.last_scan_command < 4)
        return false;
    state.last_scan_command = command.number;
    std::array<float, 3> burn{};
    std::uint32_t inferno = 0;
    if (!find_burn_point(bindings, player, burn, inferno))
        return false;
    if (inferno && inferno == state.suppressed_inferno &&
        command.number < state.suppressed_until_command)
        return false;
    if (state.last_throw_command >= 0 && command.number - state.last_throw_command < throw_interval)
        return false;
    if (smoke_suppresses(bindings, burn))
        return false;

    if (!smoke_in_hands) {
        if (command.weapon_select == 0 &&
            (state.last_select_command < 0 ||
             command.number - state.last_select_command >= select_interval)) {
            command.weapon_select = static_cast<std::int32_t>(smoke_definition);
            state.last_select_command = command.number;
        }
        return true;
    }
    // Never fight a manually held attack; the player already owns this throw.
    if (command.movement.buttons & 1u)
        return true;
    if (!(field<std::uint32_t>(player, bindings.player_flags) & on_ground) ||
        !throw_ready(bindings, weapon))
        return false;

    aim_at(command, frame.origin_dc, burn, bindings.arc_tangent2);
    command.movement.buttons |= 1u; // one-command wind-up, released next command
    state.windup_command = command.number;
    state.pending_inferno = inferno;
    state.pending_point = burn;
    return true;
}

} // namespace skeet::misc
