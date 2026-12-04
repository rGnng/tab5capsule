// SPDX-License-Identifier: AGPL-3.0-only
#include "gamepad_protocol.hpp"

#include <algorithm>

#include "keys.hpp"

namespace tab5tris {
namespace {

uint16_t buttonBits(uint8_t value, const uint16_t (&mapping)[8])
{
    uint16_t result = 0;
    for (int bit = 0; bit < 8; ++bit)
        if (value & (1u << bit)) result |= mapping[bit];
    return result;
}

int16_t signedWord(const uint8_t* data)
{
    return static_cast<int16_t>(data[0] | (uint16_t(data[1]) << 8));
}

}

bool decodeGamepadPacket(GamepadProtocol protocol, const uint8_t* packet, size_t size,
                         uint16_t& keys, int& battery)
{
    if (!size) return false;
    battery = -1;
    if (protocol == GamepadProtocol::XInput && size >= 20 && packet[0] == 0 && packet[1] == 20) {
        constexpr uint16_t first[]{Up, Down, Left, Right, Pause, Select, Other, Other};
        constexpr uint16_t second[]{Zone, Hold, Other, 0, RotateClockwise, RotateAnticlockwise, Play, Rotate180};
        keys = buttonBits(packet[2], first) | buttonBits(packet[3], second);
        const int x = signedWord(packet + 6);
        const int y = signedWord(packet + 8);
        if (x < -16384) keys |= Left;
        if (x > 16384) keys |= Right;
        if (y < -16384) keys |= Down;
        if (y > 16384) keys |= Up;
        return true;
    }
    if (protocol == GamepadProtocol::Switch && size >= 12 && packet[0] == 0x30) {
        constexpr uint16_t right[]{Rotate180, Play, RotateAnticlockwise, RotateClockwise, 0, 0, Hold, Hold};
        constexpr uint16_t center[]{Select, Pause, Other, Other, Other, Other, 0, 0};
        constexpr uint16_t left[]{Down, Up, Right, Left, 0, 0, Zone, Zone};
        keys = buttonBits(packet[3], right) | buttonBits(packet[4], center) | buttonBits(packet[5], left);
        const int x = packet[6] | ((packet[7] & 0x0f) << 8);
        const int y = (packet[7] >> 4) | (packet[8] << 4);
        if (x < 1024) keys |= Left;
        if (x > 3072) keys |= Right;
        if (y < 1024) keys |= Down;
        if (y > 3072) keys |= Up;
        const int level = packet[2] >> 5;
        if (level <= 4) battery = level * 25;
        return true;
    }
    if (protocol == GamepadProtocol::Switch && size >= 12 && packet[0] == 0x3f) {
        constexpr uint16_t first[]{RotateAnticlockwise, RotateClockwise, Rotate180, Play, Zone, Hold, Zone, Hold};
        constexpr uint16_t second[]{Select, Pause, Other, Other, Other, Other, 0, 0};
        constexpr uint16_t hat[]{Up, Up | Right, Right, Down | Right, Down, Down | Left, Left, Up | Left};
        keys = buttonBits(packet[1], first) | buttonBits(packet[2], second);
        if (packet[3] < 8) keys |= hat[packet[3]];
        return true;
    }
    return false;
}

size_t encodeGamepadRumble(GamepadProtocol protocol, unsigned strength, uint8_t sequence,
                           uint8_t* packet, size_t capacity)
{
    strength = std::min(strength, 8u);
    if (protocol == GamepadProtocol::XInput && capacity >= 8) {
        const auto magnitude = uint8_t(strength * 255 / 8);
        const uint8_t command[]{0, 8, 0, magnitude, magnitude, 0, 0, 0};
        std::copy_n(command, sizeof(command), packet);
        return sizeof(command);
    }
    if (protocol == GamepadProtocol::Switch && capacity >= 64) {
        // Approximate eighths of the usable amplitude at 160 and 320 Hz.
        constexpr uint8_t amplitudes[]{0, 0x22, 0x48, 0x6e, 0x88, 0x9c, 0xae, 0xbc, 0xc8};
        const auto amplitude = amplitudes[strength];
        const uint8_t motor[]{0, uint8_t(amplitude | 1), uint8_t(0x40 | ((amplitude & 2) << 6)),
                              uint8_t(0x40 + amplitude / 4)};
        std::fill_n(packet, 64, 0);
        packet[0] = 0x10;
        packet[1] = sequence & 0x0f;
        std::copy_n(motor, sizeof(motor), packet + 2);
        std::copy_n(motor, sizeof(motor), packet + 6);
        return 64;
    }
    return 0;
}

}
