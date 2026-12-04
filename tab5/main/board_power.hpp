// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "esp_err.h"

namespace tab5tris {

esp_err_t setUsbAPower(bool enabled);
esp_err_t setBatteryCharging(bool enabled);
esp_err_t setBatteryProbeActive(bool active);

}
