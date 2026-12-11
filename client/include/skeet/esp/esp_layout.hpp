#pragma once
#include <cstdint>

namespace skeet::esp {

enum class EspSide : std::uint8_t {
    left = 0,
    right = 1,
    top = 2,
    bottom = 3,
};

struct EspPreviewLayout {
    EspSide health = EspSide::left;
    EspSide name = EspSide::top;
    EspSide ammo = EspSide::bottom;
    EspSide flags = EspSide::right;
    EspSide weapon = EspSide::bottom;
    EspSide distance = EspSide::bottom;
};

inline EspPreviewLayout& esp_preview_layout() noexcept {
    static EspPreviewLayout layout;
    return layout;
}

} // namespace skeet::esp
