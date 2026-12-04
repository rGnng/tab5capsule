// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include "esp_err.h"
#include "keys.hpp"

namespace tab5tris {

struct GamepadReading {
    Keys keys;
    uint16_t vendor = 0;
    uint16_t product = 0;
    uint32_t reports = 0;
    int battery = -1;
    int8_t charging = -1;
    bool connected = false;
};

struct KeyboardReading {
    uint32_t reports = 0;
    Keys keys;
    bool connected = false;
};

struct UsbInputPresence {
    bool keyboard = false;
    bool gamepad = false;
};

esp_err_t startUsbInput(bool fullLowSpeed);
GamepadReading readGamepad();
KeyboardReading takeKeyboard();
UsbInputPresence usbInputPresence();

}
