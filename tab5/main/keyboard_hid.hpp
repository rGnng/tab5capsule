// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace tab5tris {

struct KeyboardLayout {
    struct Field {
        uint16_t offset;
        uint16_t count;
        uint16_t firstUsage;
        uint8_t width;
        uint8_t reportId;
        bool bitmap;
    };

    std::array<Field, 16> fields{};
    size_t size = 0;
    bool reportIds = false;

    bool decode(const uint8_t* data, size_t length, uint8_t& reportId, uint16_t& held) const;
};

KeyboardLayout parseKeyboard(const uint8_t* descriptor, size_t length);
bool decodeBootKeyboard(const uint8_t* data, size_t length, uint16_t& held);

}
