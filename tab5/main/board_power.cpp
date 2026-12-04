#include "board_power.hpp"
#include <M5Unified.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace tab5tris {
namespace {
constexpr auto tag = "tab5_power";
// PI4IOE5V6408 #1 (I2C 0x44) pin map on M5Stack Tab5:
//   bit 7 = CHG_EN, bit 6 = CHG_STAT (in), bit 5 = nCHG_QC_EN (1=500mA), bit 3 = USB5V_EN
constexpr uint8_t PIN_USB5V_EN = 3;
constexpr uint8_t PIN_CHG_500  = 5;
constexpr uint8_t PIN_CHG_STAT = 6;
constexpr uint8_t PIN_CHG_EN   = 7;

bool g_charge_requested = true;
bool g_probe_active     = false;

SemaphoreHandle_t powerLock() {
    static StaticSemaphore_t storage;
    static const auto lock = xSemaphoreCreateMutexStatic(&storage);
    return lock;
}

void drivePin(uint8_t pin, bool high) {
    auto& ioe = M5.getIOExpander(1);
    ioe.setHighImpedance(pin, false);
    ioe.setDirection(pin, true);
    ioe.digitalWrite(pin, high);
}
} // namespace

esp_err_t setUsbAPower(bool enabled) {
    const auto lock = powerLock();
    xSemaphoreTake(lock, portMAX_DELAY);
    drivePin(PIN_USB5V_EN, enabled);
    xSemaphoreGive(lock);
    ESP_LOGI(tag, "Tab5 USB-A 5V VBUS %s", enabled ? "enabled" : "disabled");
    return ESP_OK;
}

esp_err_t setBatteryCharging(bool enabled) {
    const auto lock = powerLock();
    xSemaphoreTake(lock, portMAX_DELAY);
    auto& ioe = M5.getIOExpander(1);
    // Configure 500 mA mode with charger off first, then enable charger if requested
    drivePin(PIN_CHG_EN, false);
    ioe.setDirection(PIN_CHG_STAT, false);
    drivePin(PIN_CHG_500, true);
    if (enabled && !g_probe_active) {
        drivePin(PIN_CHG_EN, true);
    }
    g_charge_requested = enabled;
    xSemaphoreGive(lock);
    ESP_LOGI(tag, "Tab5 battery charger %s (500 mA mode)", enabled ? "enabled" : "disabled");
    return ESP_OK;
}

esp_err_t setBatteryProbeActive(bool active) {
    const auto lock = powerLock();
    xSemaphoreTake(lock, portMAX_DELAY);
    drivePin(PIN_CHG_EN, g_charge_requested && !active);
    g_probe_active = active;
    xSemaphoreGive(lock);
    return ESP_OK;
}

} // namespace tab5tris
