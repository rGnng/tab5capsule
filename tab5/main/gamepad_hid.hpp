// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace tab5tris {
struct GamepadLayout {
    struct Field {
        uint16_t offset;
        uint8_t width;
        uint8_t report;
        uint32_t usage;
        int32_t minimum;
        int32_t maximum;
    };
    std::array<Field, 48> fields{};
    size_t size = 0;
    bool extendedButtons = false;
    bool reportIds = false;

    bool decode(const uint8_t* data, size_t length, uint8_t& id, uint16_t& keys, int& battery) const;
};

GamepadLayout parseGamepad(const uint8_t* descriptor, size_t size);
}
