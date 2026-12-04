// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>

namespace tab5tris {

enum Key : uint16_t {
    Left = 1 << 0,
    Right = 1 << 1,
    Down = 1 << 2,
    RotateClockwise = 1 << 3,
    RotateAnticlockwise = 1 << 4,
    Drop = 1 << 5,
    Hold = 1 << 6,
    Play = 1 << 7,
    Pause = 1 << 8,
    Reset = 1 << 9,
    Up = 1 << 10,
    Zone = 1 << 11,
    Rotate180 = 1 << 12,
    Select = 1 << 13,
    Other = 1 << 14,
};

struct Keys {
    uint16_t held = 0;
    uint16_t pressed = 0;
};

}
