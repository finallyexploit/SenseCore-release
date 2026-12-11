#pragma once
#include "skeet/client/command_frame.hpp"
#include "skeet/misc/auto_smoke.hpp"
#include "skeet/misc/config.hpp"
#include "skeet/rage/ballistics.hpp"
#include <cstddef>

namespace skeet::esp {
class EngineGrenades;
}
namespace skeet::misc {

// Always-on source extension, with no menu item: aim the taser at the nearest
// reachable enemy chest and hold attack only on a command where the weapon is
// ready. It runs in the same phase4 body as the reconstructed native Zeusbot.
struct AutoZeusState {
    std::int32_t last_select_command = -1000; // last command that requested the taser
};

struct ZeusState {
    // Complete owner +20, filled by primary initialization 434824A7.
    // The actual shared RAGE Enabled descriptor is hash 23060EC5.
    const std::uint8_t* rage_enabled = nullptr;
    AutoZeusState auto_zeus{}; // source extension, not a native slot
    AutoSmokeState auto_smoke{}; // source extension, not a native slot
};

struct ZeusBindings {
    BallisticEngine& ballistics;
    void* const* trace_filter_vtable; // Genuine external table 43475B90, slots 0..4.
    std::ptrdiff_t weapon_definition; // 4346908C / 5C9F0FBB, uint16.
    std::ptrdiff_t target_immunity; // 43467DD0 / AF649DAC, byte.
    // Live operands for the always-on auto zeus/auto smoke extensions. Every
    // field is the canonical cell or the decoded netvar operand, never a copy.
    void* const& entity_list; // 4346A890, entity-list slot3/slot4
    std::ptrdiff_t inventory; // FC3297F7, 48 handles
    std::ptrdiff_t weapon_ammunition; // CA5EC698, weapon int32
    std::ptrdiff_t player_flags; // E2FBE695, m_fFlags
    std::ptrdiff_t player_life_state; // 9D920E35, m_lifeState
    std::ptrdiff_t grenade_redraw; // 4013FC03, m_bRedraw
    std::ptrdiff_t grenade_pin_pulled; // E865A877, m_bIsHeldByPlayer
    std::ptrdiff_t grenade_throw_time; // 3B93667B, m_fThrowTime
    double (*arc_tangent2)(double, double); // imported msvcrt __libm_sse2_atan2
    esp::EngineGrenades* grenades; // scene engine used for C_Inferno/smoke reads
};

inline constexpr std::uint32_t zeus_constructor = 0x43485D4Cu;
inline constexpr std::uint32_t zeus_command_body = 0x433A12BDu;
inline constexpr std::uint32_t zeus_command_vtable = 0x434701A0u;
inline constexpr std::uint32_t zeus_command_phase = 4;

// Complete 434824A7. The shared boolean descriptor must already be registered.
void bind_zeus_configuration(ZeusState&, ConfigLink& descriptors) noexcept;

// Complete phase4 body 433A12BD; its receiver is the owner +8 interface.
// Direction is the three live floats at frame +174, not command Euler angles.
// Uses the concrete 433EB28B weapon query and 43364CEC direction bullet loop,
// with penetration disabled and the genuine base filter 4346DCEC semantics.
// The reconstructed native path is preserved; the always-on auto systems run
// before it and are the one extension of this body.
void process_zeus(ZeusState&, const ZeusConfig&, const ZeusBindings&, const client::CommandFrame&,
                  void* player, client::Command&);

} // namespace skeet::misc
