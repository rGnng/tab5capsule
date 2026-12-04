// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>

namespace tab5tris {

enum class GamepadProtocol { Hid, XInput, Switch };

constexpr GamepadProtocol gamepadProtocol(uint16_t vendor, uint16_t product)
{
    if (vendor == 0x2dc8 && product == 0x310b) return GamepadProtocol::XInput;
    if (vendor == 0x057e && product == 0x2009) return GamepadProtocol::Switch;
    return GamepadProtocol::Hid;
}

bool decodeGamepadPacket(GamepadProtocol protocol, const uint8_t* packet, size_t size,
                         uint16_t& keys, int& battery);
size_t encodeGamepadRumble(GamepadProtocol protocol, unsigned strength, uint8_t sequence,
                           uint8_t* packet, size_t capacity);

}
