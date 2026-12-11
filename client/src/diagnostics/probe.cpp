#include "skeet/diagnostics/probe.hpp"
#include "skeet/client/player_state.hpp"
#include <windows.h>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace skeet::diagnostics {
namespace {
constexpr std::size_t maximum_file_size = 64u * 1024u * 1024u;
constexpr int flush_interval = 16;

std::FILE* file = nullptr;
bool attempted = false;
char path[MAX_PATH]{};
int pending = 0;

struct LastCommand {
    std::int32_t number = 0;
    std::uint8_t send = 0;
    std::int32_t choke = 0;
    float yaw = 0.0f;
    float pitch = 0.0f;
    float feet = 0.0f;
} last_command;

std::int32_t sample_counter = 0;

void open_file() {
    if (file || attempted)
        return;
    attempted = true;
    char module[MAX_PATH]{};
    if (!GetModuleFileNameA(nullptr, module, MAX_PATH))
        return;
    std::strncpy(path, module, MAX_PATH - 1);
    auto* const slash = std::strrchr(path, '\\');
    if (!slash)
        return;
    slash[1] = '\0';
    std::strncat(path, "sensecore_probe.txt", MAX_PATH - std::strlen(path) - 1);

    file = std::fopen(path, "ab");
    if (!file)
        return;
    std::fseek(file, 0, SEEK_END);
    const auto size = std::ftell(file);
    if (size > static_cast<long>(maximum_file_size)) {
        std::fclose(file);
        char backup[MAX_PATH]{};
        std::strncpy(backup, path, MAX_PATH - 1);
        std::strncat(backup, ".old", MAX_PATH - std::strlen(backup) - 1);
        DeleteFileA(backup);
        MoveFileA(path, backup);
        file = std::fopen(path, "ab");
        if (!file)
            return;
    }
    std::fseek(file, 0, SEEK_END);
    if (std::ftell(file) == 0)
        std::fputs("# SenseCore probe v1 | A=aa-command E=enemy-record D=resolver-decision "
                   "M=miss H=hit G=received-hit\n",
                   file);
    std::setvbuf(file, nullptr, _IOFBF, 1u << 16);
}

void close_file() {
    if (file) {
        std::fflush(file);
        std::fclose(file);
        file = nullptr;
    }
}

void emit(const char* line) {
    open_file();
    if (!file)
        return;
    std::fputs(line, file);
    if (++pending >= flush_interval) {
        pending = 0;
        std::fflush(file);
    }
}

void emit_line(const char* pattern, ...) {
    char line[768]{};
    va_list arguments;
    va_start(arguments, pattern);
    std::vsnprintf(line, sizeof(line), pattern, arguments);
    va_end(arguments);
    emit(line);
}

float bits_to_float(std::uint32_t value) noexcept {
    return std::bit_cast<float>(value);
}
} // namespace

void note_aa_command(std::int32_t command_number, std::uint8_t send_packet,
                     std::int32_t choked_commands, float yaw, float pitch, float roll,
                     float feet_yaw, float animation_minimum_yaw, float animation_maximum_yaw,
                     float speed_fraction, float duck_amount, std::int32_t yaw_mode,
                     std::int32_t body_yaw_mode, std::int32_t jitter_mode,
                     std::int32_t jitter_offset, std::int32_t extended_yaw,
                     std::uint32_t phase) noexcept {
    last_command = {command_number, send_packet, choked_commands, yaw, pitch, feet_yaw};
    // Every second command is enough for the offline anti-aim analysis and
    // keeps the probe file small.
    if ((++sample_counter & 1) != 0)
        return;
    emit_line("A;%d;%d;%d;%.2f;%.2f;%.2f;%.2f;%.2f;%.2f;%.2f;%.2f;%d;%d;%d;%d;%d;%u\n",
              command_number, static_cast<int>(send_packet), choked_commands, yaw, pitch, roll,
              feet_yaw, animation_minimum_yaw, animation_maximum_yaw, speed_fraction,
              duck_amount, yaw_mode, body_yaw_mode, jitter_mode, jitter_offset, extended_yaw,
              phase);
}

void note_enemy_record(std::int32_t index, client::PlayerState& owner) noexcept {
    if (!owner.history.count)
        return;
    const auto& record = owner.history.at(0);
    const auto& header = record.header;
    const auto pose7 = record.animation.pose_parameters[7];
    const auto pose11 = record.animation.pose_parameters[11];
    std::array<float, 5> alternatives{};
    for (std::size_t i = 0; i != alternatives.size(); ++i)
        alternatives[i] = bits_to_float(record.alternatives[i].state[1]);
    emit_line("E;%d;%d;%d;%.2f;%.2f;%.2f;%.3f;%.3f;%u;%u;%u;%u;%.3f;%.3f;%.3f;%.3f;%.3f;"
              "%.1f;%.1f;%.1f;%.1f;%.1f;%.3f\n",
              index, header.simulation_tick, header.receive_tick, header.animation_yaw,
              bits_to_float(header.player_history_1ac), header.eye_pitch, pose7, pose11,
              header.flags, header.resolver_index, header.resolver_mode, header.resolver_state,
              alternatives[0], alternatives[1], alternatives[2], alternatives[3],
              alternatives[4], header.origin[0], header.origin[1], header.origin[2],
              header.velocity[0], header.velocity[1], header.duck_amount);
}

void note_resolver(std::int32_t index, float reference_yaw, float animation_yaw,
                   float maximum_yaw, std::uint8_t previous_mode, std::uint8_t mode,
                   std::uint8_t attempt, std::uint8_t status, std::uint32_t flags,
                   const std::array<std::uint8_t, 4>& slots, float capture_field_180,
                   float probe_time, std::int32_t probe_count) noexcept {
    emit_line("D;%d;%.2f;%.2f;%.2f;%d;%d;%d;%d;%u;%d;%d;%d;%d;%.2f;%.2f;%d\n", index,
              reference_yaw, animation_yaw, maximum_yaw, static_cast<int>(previous_mode),
              static_cast<int>(mode), static_cast<int>(attempt), static_cast<int>(status), flags,
              static_cast<int>(slots[0]), static_cast<int>(slots[1]), static_cast<int>(slots[2]),
              static_cast<int>(slots[3]), capture_field_180, probe_time, probe_count);
}

void note_shot(char kind, std::int32_t target, std::uint32_t tick, std::int32_t hitgroup,
               std::int32_t damage, std::uint32_t reason,
               const lagcomp::LagRecord& record) noexcept {
    const auto& header = record.header;
    const auto pose11 = record.animation.pose_parameters[11];
    // Outcome rows are rare and the most valuable, so make them durable now.
    pending = flush_interval - 1;
    if (kind == 'M')
        emit_line("M;%d;%u;%u;%u;%u;%.2f;%.3f;%u\n", target, tick, reason,
                  static_cast<unsigned>(header.resolver_index),
                  static_cast<unsigned>(header.resolver_mode), header.animation_yaw, pose11,
                  header.flags);
    else
        emit_line("H;%d;%u;%d;%d;%u;%u;%.2f;%.3f;%u\n", target, tick, hitgroup, damage,
                  static_cast<unsigned>(header.resolver_index),
                  static_cast<unsigned>(header.resolver_mode), header.animation_yaw, pose11,
                  header.flags);
}

void note_rage_gate(std::int32_t stage, std::int32_t reason, float chance,
                    float minimum_chance, std::int32_t damage, std::int32_t minimum_damage,
                    std::int32_t hitgroup, std::uint32_t record_flags,
                    std::uint32_t frame_flags, std::int32_t weapon_id) noexcept {
    // Firing decisions are the expensive part to reproduce; keep them durable.
    pending = flush_interval - 1;
    emit_line("N;%d;%d;%.3f;%.3f;%d;%d;%d;%u;%u;%d\n", stage, reason, chance, minimum_chance,
              damage, minimum_damage, hitgroup, record_flags, frame_flags, weapon_id);
}

void note_received_hit(std::int32_t attacker, std::int32_t hitgroup,
                       std::int32_t damage) noexcept {
    pending = flush_interval - 1;
    emit_line("G;%d;%d;%d;%d;%d;%d;%.2f;%.2f;%.2f\n", attacker, hitgroup, damage,
              last_command.number, static_cast<int>(last_command.send),
              last_command.choke, last_command.yaw, last_command.pitch, last_command.feet);
}

void flush() noexcept {
    close_file();
}
} // namespace skeet::diagnostics
