#pragma once
#include "skeet/client/command_frame.hpp"
#include <array>
#include <cstdint>

namespace skeet::misc {
struct ZeusBindings;

// Always-on source extension, with no menu item: when an enemy C_Inferno is
// burning on the local player, put a smoke grenade over the nearest active fire
// cell. The native grenade command owner is not modified; this state lives next
// to the existing Zeus phase4 command slot and is driven from there.
struct AutoSmokeState {
    std::int32_t last_select_command = -1000; // last command that requested smoke
    std::int32_t last_throw_command = -1000; // last command that released a throw
    std::int32_t windup_command = -1; // command currently holding attack
    std::int32_t last_scan_command = -1000; // last command that scanned the world
    std::uint32_t suppressed_inferno = 0; // last handled C_Inferno identity
    std::int32_t suppressed_until_command = -1000; // per-inferno refire gate
    std::uint32_t pending_inferno = 0; // threat the current windup belongs to
    std::array<float, 3> pending_point{}; // active fire cell aimed at in windup
};

// Returns true when this command's smoke response owns the command, so the
// always-on auto zeus does not compete for the same weapon selection/buttons.
// Registered through the existing misc Zeus phase4 command entry (zeus.cpp).
bool process_auto_smoke(AutoSmokeState&, const ZeusBindings&, const client::CommandFrame&,
                        void* player, client::Command&);
} // namespace skeet::misc
