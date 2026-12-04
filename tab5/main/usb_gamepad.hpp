// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "usb_input.hpp"

namespace tab5tris {

esp_err_t startProtocolGamepads();
GamepadReading readProtocolGamepad();
bool protocolGamepadConnected();
void setProtocolGamepadRumble(unsigned strength);

}
